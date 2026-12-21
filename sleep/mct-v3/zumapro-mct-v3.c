// SPDX-License-Identifier: GPL-2.0-only
/*
 * zumapro (Tensor G4) MCT v3: one comparator as the tick broadcast device.
 *
 * Stock zumapro does not drive the classic MCT at 0x10050000; its first-stage
 * ramdisk loads exynos_mct_v3.ko for "samsung,exynos-mct-v3" @ 0x100d0000
 * (google-modules/soc/gs, drivers/clocksource/exynos_mct_v3.c). That block
 * has a different register map: a free-running counter enabled by
 * MCT_FRC_ENABLE, and twelve equal comparators at 0x200 + 0x100 * i, each
 * with its own PERIOD / MODE / ENABLE / INT_ENB / INT_CSTAT. A write to
 * COMP_ENABLE is acknowledged by reading the same value back; there are no
 * WSTAT registers. Stock uses comparators 0..7 as per-CPU timers.
 *
 * Here: only comparator `comp` (default 8, mapped by stock to SPI 766 and
 * unused by stock) is registered, as a non-per-CPU clockevent with
 * rating 250 and no C3STOP, so the tick core installs it as the broadcast
 * device in place of bc_hrtimer (rating 0). No clocksource, no sched_clock,
 * no per-CPU timers: the arch timer keeps the tick and timekeeping.
 *
 * Module build (runtime test, no reflash): every resource comes from
 * parameters; the interrupt is mapped on the GICv3 node directly.
 *   insmod zumapro-mct-v3.ko [comp=8] [spi=766] [selftest_only=1]
 * Once the broadcast device is installed the tick core holds a reference:
 * the module cannot be removed until reboot.
 *
 * Built-in (patch 0003): TIMER_OF_DECLARE on "google,zumapro-mct-v3-bc"
 * with reg = the block, one interrupt = the comparator's SPI and
 * google,comparator = <8>.
 */
#include <linux/clockchips.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/clk.h>

#define MCT_CFG			0x000
#define MCT_INCR_RTCCLK		0x004
#define MCT_FRC_ENABLE		0x100
#define MCT_CNT_L		0x110
#define MCT_COMPENSATE_VALUE	0x124
#define MCT_VER			0x128
#define MCT_COMP_MODE(i)	(0x208 + (i) * 0x100)
#define MCT_COMP_PERIOD(i)	(0x20c + (i) * 0x100)
#define MCT_COMP_ENABLE(i)	(0x210 + (i) * 0x100)
#define MCT_INT_ENB(i)		(0x214 + (i) * 0x100)
#define MCT_INT_CSTAT(i)	(0x218 + (i) * 0x100)

#define MCT_DIV_REQ		BIT(8)
#define MCT_CIRCULAR		1
#define MCT_RTC_HZ		32768
#define MCT_ACK_TIMEOUT_US	1000

static void __iomem *mct_base;
static unsigned int mct_comp = 8;
static unsigned long mct_rate;		/* counter rate after the divider */
static unsigned int mct_div = 1;
static atomic_t selftest_irqs = ATOMIC_INIT(0);
static bool registered;
static bool mct_force;		/* take a comparator someone already enabled */

static u32 mct_rd(unsigned int off)
{
	return readl_relaxed(mct_base + off);
}

static void mct_wr(u32 v, unsigned int off)
{
	writel_relaxed(v, mct_base + off);
}

/* Wait until COMP_ENABLE reads back @want. Returns 0 or -ETIMEDOUT. */
static int mct_comp_ack(u32 want)
{
	u32 v;

	return readl_poll_timeout_atomic(mct_base + MCT_COMP_ENABLE(mct_comp), v,
					 v == want, 1, MCT_ACK_TIMEOUT_US);
}

static void mct_comp_stop(void)
{
	mct_wr(0, MCT_COMP_ENABLE(mct_comp));
	if (mct_comp_ack(0))
		pr_warn_ratelimited("zumapro-mct-v3: comp%u disable not acknowledged\n",
				    mct_comp);
	mct_wr(0, MCT_COMP_MODE(mct_comp));
	mct_wr(0, MCT_INT_ENB(mct_comp));
	mct_wr(1, MCT_INT_CSTAT(mct_comp));
}

static void mct_comp_start(bool periodic, unsigned long cycles)
{
	if (mct_rd(MCT_COMP_ENABLE(mct_comp)))
		mct_comp_stop();
	if (periodic)
		mct_wr(MCT_CIRCULAR, MCT_COMP_MODE(mct_comp));
	mct_wr(cycles, MCT_COMP_PERIOD(mct_comp));
	mct_wr(1, MCT_INT_ENB(mct_comp));
	mct_wr(1, MCT_COMP_ENABLE(mct_comp));
	if (mct_comp_ack(1))
		pr_warn_ratelimited("zumapro-mct-v3: comp%u enable not acknowledged\n",
				    mct_comp);
}

static int mct_set_next_event(unsigned long cycles, struct clock_event_device *evt)
{
	mct_comp_start(false, cycles);
	return 0;
}

static int mct_set_state_shutdown(struct clock_event_device *evt)
{
	mct_comp_stop();
	return 0;
}

static int mct_set_state_periodic(struct clock_event_device *evt)
{
	unsigned long cycles = ((u64)NSEC_PER_SEC / HZ * evt->mult) >> evt->shift;

	mct_comp_stop();
	mct_comp_start(true, cycles);
	return 0;
}

static struct clock_event_device mct_bc = {
	.name			= "mct-v3-bc",
	.features		= CLOCK_EVT_FEAT_PERIODIC | CLOCK_EVT_FEAT_ONESHOT,
	.rating			= 250,
	.set_next_event		= mct_set_next_event,
	.set_state_periodic	= mct_set_state_periodic,
	.set_state_shutdown	= mct_set_state_shutdown,
	.set_state_oneshot	= mct_set_state_shutdown,
	.set_state_oneshot_stopped = mct_set_state_shutdown,
	.tick_resume		= mct_set_state_shutdown,
	.owner			= THIS_MODULE,
};

static irqreturn_t mct_isr(int irq, void *dev_id)
{
	struct clock_event_device *evt = dev_id;

	mct_wr(1, MCT_INT_CSTAT(mct_comp));
	if (READ_ONCE(registered))
		evt->event_handler(evt);
	else
		atomic_inc(&selftest_irqs);
	return IRQ_HANDLED;
}

/* Counter: start it the way stock does unless it already runs with our div. */
static int mct_frc_setup(void)
{
	u32 cfg = mct_rd(MCT_CFG), frc = mct_rd(MCT_FRC_ENABLE);
	u32 c0, c1;

	pr_info("zumapro-mct-v3: ver %#x cfg %#x frc_enable %#x incr_rtcclk %#x compensate %#x\n",
		mct_rd(MCT_VER), cfg, frc, mct_rd(MCT_INCR_RTCCLK),
		mct_rd(MCT_COMPENSATE_VALUE));

	if (!(frc & 1) || (cfg & 0xff) != mct_div - 1) {
		unsigned long osc = mct_rate;
		unsigned int osc_rtc = osc * 1000 / MCT_RTC_HZ;
		unsigned int incr = osc / MCT_RTC_HZ + ((osc % MCT_RTC_HZ) ? 1 : 0);
		unsigned int comp = ((osc_rtc + 5) / 10) % 100;

		if (comp)
			comp = 100 - comp;
		pr_info("zumapro-mct-v3: starting the counter: incr_rtcclk %#x compensate %#x div %u\n",
			incr, comp, mct_div);
		mct_wr(incr, MCT_INCR_RTCCLK);
		mct_wr(comp, MCT_COMPENSATE_VALUE);
		mct_wr(MCT_DIV_REQ | ((mct_div - 1) & 0xff), MCT_CFG);
		mct_wr(1, MCT_FRC_ENABLE);
	}

	c0 = mct_rd(MCT_CNT_L);
	udelay(100);
	c1 = mct_rd(MCT_CNT_L);
	if (c0 == c1) {
		pr_err("zumapro-mct-v3: counter does not count (%#x)\n", c0);
		return -ENODEV;
	}
	pr_info("zumapro-mct-v3: counter %#x -> %#x over 100 us\n", c0, c1);
	return 0;
}

/* One 1 ms one-shot before registering: proves the comparator and its SPI. */
static int mct_selftest(void)
{
	ktime_t t0;
	unsigned long period = mct_rate / 1000, loops = 0;
	bool irqs_off = irqs_disabled();	/* built-in: time_init() */
	u32 start, cstat;
	s64 ack_ns;
	bool ok;
	int n;

	mct_comp_stop();
	t0 = ktime_get();
	mct_comp_start(false, period);
	ack_ns = ktime_to_ns(ktime_sub(ktime_get(), t0));
	/*
	 * Wait three periods on the MCT counter itself: udelay() is not yet
	 * calibrated in time_init(), and interrupts are still off there.
	 */
	start = mct_rd(MCT_CNT_L);
	while ((u32)(mct_rd(MCT_CNT_L) - start) < 3 * period && ++loops < 50000000)
		cpu_relax();
	cstat = mct_rd(MCT_INT_CSTAT(mct_comp));
	n = atomic_read(&selftest_irqs);
	/* Interrupts on: the ISR ran once and cleared CSTAT. Off: CSTAT latched. */
	ok = irqs_off ? (cstat & 1) : n == 1;
	pr_info("zumapro-mct-v3: selftest comp%u: start+ack %lld ns, cstat %#x, %d interrupt(s)%s: %s\n",
		mct_comp, ack_ns, cstat, n, irqs_off ? " (irqs off)" : "",
		ok ? "ok" : "FAILED");
	mct_comp_stop();
	return ok ? 0 : -EIO;
}

static int mct_setup(void __iomem *base, int irq, unsigned long rate, bool test_only)
{
	int ret;

	mct_base = base;
	mct_rate = rate;

	/* A comparator already armed belongs to someone else (firmware?). */
	if ((mct_rd(MCT_COMP_ENABLE(mct_comp)) || mct_rd(MCT_INT_ENB(mct_comp))) && !mct_force) {
		pr_err("zumapro-mct-v3: comp%u already enabled (%#x/%#x): not taking it\n",
		       mct_comp, mct_rd(MCT_COMP_ENABLE(mct_comp)), mct_rd(MCT_INT_ENB(mct_comp)));
		return -EBUSY;
	}

	ret = mct_frc_setup();
	if (ret)
		return ret;

	irq_set_status_flags(irq, IRQ_NOAUTOEN);
	ret = request_irq(irq, mct_isr, IRQF_TIMER | IRQF_NOBALANCING,
			  "mct-v3-bc", &mct_bc);
	if (ret) {
		pr_err("zumapro-mct-v3: request_irq(%d) failed: %d\n", irq, ret);
		return ret;
	}
	irq_set_affinity(irq, cpumask_of(0));
	enable_irq(irq);

	ret = mct_selftest();
	if (ret || test_only) {
		disable_irq(irq);
		free_irq(irq, &mct_bc);
		return ret;
	}

	mct_bc.irq = irq;
	mct_bc.cpumask = cpumask_of(0);
	WRITE_ONCE(registered, true);
	clockevents_config_and_register(&mct_bc, mct_rate, 0xf, 0x7fffffff);
	pr_info("zumapro-mct-v3: comp%u (irq %d) registered as %s, %lu Hz\n",
		mct_comp, irq, mct_bc.name, mct_rate);
	return 0;
}

#ifdef MODULE
static unsigned long base = 0x100d0000;
module_param(base, ulong, 0444);
static unsigned int comp = 8;
module_param(comp, uint, 0444);
MODULE_PARM_DESC(comp, "comparator 0..8 (stock: 0..7 per CPU); default 8");
static unsigned int spi;
module_param(spi, uint, 0444);
MODULE_PARM_DESC(spi, "GIC SPI of the comparator; default 758 + comp (stock mct-v3-map)");
static unsigned long rate = 24576000;
module_param(rate, ulong, 0444);
static bool selftest_only;
module_param(selftest_only, bool, 0444);
static bool force;
module_param(force, bool, 0444);
MODULE_PARM_DESC(force, "use the comparator even if it is already enabled");

static int __init mct_v3_mod_init(void)
{
	struct of_phandle_args args = {};
	void __iomem *regs;
	int irq, ret;

	if (comp > 8)
		return -EINVAL;
	mct_comp = comp;
	mct_force = force;
	if (!spi)
		spi = 758 + comp;

	args.np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	if (!args.np)
		return -ENODEV;
	args.args_count = 3;
	args.args[0] = 0;		/* GIC_SPI */
	args.args[1] = spi;
	args.args[2] = IRQ_TYPE_LEVEL_HIGH;
	irq = irq_create_of_mapping(&args);
	of_node_put(args.np);
	if (!irq)
		return -EINVAL;

	regs = ioremap(base, 0x1000);
	if (!regs) {
		irq_dispose_mapping(irq);
		return -ENOMEM;
	}
	ret = mct_setup(regs, irq, rate, selftest_only);
	if (ret || selftest_only) {
		iounmap(regs);
		irq_dispose_mapping(irq);
		return ret ? ret : -EAGAIN;	/* -EAGAIN: selftest passed, not kept */
	}
	return 0;
}
module_init(mct_v3_mod_init);
/* No module_exit: once installed as the broadcast device it cannot go. */
#else
static int __init mct_v3_of_init(struct device_node *np)
{
	void __iomem *regs;
	struct clk *clk;
	u32 c = 8;
	int irq;

	of_property_read_u32(np, "google,comparator", &c);
	if (c > 11)
		return -EINVAL;
	mct_comp = c;
	clk = of_clk_get(np, 0);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	irq = irq_of_parse_and_map(np, 0);
	if (!irq)
		return -EINVAL;
	regs = of_iomap(np, 0);
	if (!regs)
		return -ENOMEM;
	return mct_setup(regs, irq, clk_get_rate(clk), false);
}
TIMER_OF_DECLARE(zumapro_mct_v3_bc, "google,zumapro-mct-v3-bc", mct_v3_of_init);
#endif

MODULE_DESCRIPTION("zumapro MCT v3 comparator as tick broadcast device");
MODULE_LICENSE("GPL");
