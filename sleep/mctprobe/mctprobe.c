// SPDX-License-Identifier: GPL-2.0-only
/*
 * mctprobe: read-only look at the two MCT blocks of zumapro (Tensor G4).
 *
 * Reads a list of 32-bit registers of one block from a kthread bound to
 * one CPU, while the CPU that runs insmod waits with a timeout. Nothing is
 * ever written. Every read is announced in the kernel log before it is
 * issued, so a bus stall or an SError leaves the exact register as the
 * last line of a `dmesg -w` streamed to the PC (and in pstore after a
 * forced restart).
 *
 *   insmod mctprobe.ko which=v3     MCT v3 @ 0x100d0000 (what stock drives)
 *   insmod mctprobe.ko which=v1     MCT    @ 0x10050000 (our failed node)
 *   insmod mctprobe.ko base=0x... offs=0x0,0x4 [rate_off=0x110]
 *
 * Optional: cpu=N (default 3, a little core; never the insmod CPU),
 * timeout_ms=500.
 *
 * The module always loads (returns 0) so that, if the probing CPU is stuck
 * inside a load, the module text it executes is not freed. rmmod is safe
 * only after "done" was printed. One block per insmod.
 */
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/completion.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/smp.h>
#include <linux/string.h>

static char *which = "v3";
module_param(which, charp, 0444);
MODULE_PARM_DESC(which, "v3 (0x100d0000), v1 (0x10050000) or custom (base=/offs=)");

static unsigned long base;
module_param(base, ulong, 0444);

static unsigned int offs[48];
static int noffs;
module_param_array(offs, uint, &noffs, 0444);

static int rate_off = -1;
module_param(rate_off, int, 0444);
MODULE_PARM_DESC(rate_off, "counter register to sample twice 10 ms apart (-1: preset, -2: none)");

static int cpu = 3;
module_param(cpu, int, 0444);

static int timeout_ms = 500;
module_param(timeout_ms, int, 0444);

/* MCT v3 (google-modules/soc/gs drivers/clocksource/exynos_mct_v3.h) */
static const unsigned int v3_offs[] = {
	0x128,	/* VER */
	0x000,	/* MCT_CFG: bit 8 DIV_REQ, [7:0] div-1 */
	0x004,	/* MCT_INCR_RTCCLK */
	0x124,	/* COMPENSATE_VALUE */
	0x120,	/* CLKMUX_SEL */
	0x12c,	/* DIVCHG_ACK */
	0x100,	/* MCT_FRC_ENABLE */
	0x110,	/* CNT_L */
	0x114,	/* CNT_U */
	/*
	 * Comparators 0..8: MODE, ENABLE, INT_ENB, INT_CSTAT. Stock drives 0..7
	 * (one per CPU, up to +0x918 although its DT says reg size 0x800) and
	 * maps an interrupt for 8 (SPI 766); 9..11 have no interrupt in the
	 * stock map and are not read (they may be a hole).
	 */
	0x208, 0x210, 0x214, 0x218,
	0x308, 0x310, 0x314, 0x318,
	0x408, 0x410, 0x414, 0x418,
	0x508, 0x510, 0x514, 0x518,
	0x608, 0x610, 0x614, 0x618,
	0x708, 0x710, 0x714, 0x718,
	0x808, 0x810, 0x814, 0x818,
	0x908, 0x910, 0x914, 0x918,
	0xa08, 0xa10, 0xa14, 0xa18,
};

/* MCT v1 (mainline drivers/clocksource/exynos_mct.c), what our overlay used */
static const unsigned int v1_offs[] = {
	0x100,	/* G_CNT_L */
	0x104,	/* G_CNT_U */
	0x110,	/* G_CNT_WSTAT */
	0x240,	/* G_TCON */
	0x244,	/* G_INT_CSTAT */
	0x248,	/* G_INT_ENB */
	0x24c,	/* G_WSTAT */
	0x300,	/* L0 TCNTB: first register the mainline driver writes */
	0x320,	/* L0 TCON */
	0x330,	/* L0 INT_CSTAT */
	0x340,	/* L0 WSTAT: polled for bit 0 after that write */
};

static void __iomem *regs;
static unsigned int list[48];
static u32 vals[48];
static int nlist;
static int roff = -2;
static DECLARE_COMPLETION(probe_done);
static int cur = -1;		/* index being read, for the timeout report */
static u64 rate_hz;

static int probe_fn(void *unused)
{
	int i;

	for (i = 0; i < nlist; i++) {
		WRITE_ONCE(cur, i);
		pr_info("mctprobe: cpu%d reading %#lx+%#05x\n",
			smp_processor_id(), base, list[i]);
		vals[i] = readl(regs + list[i]);
		pr_info("mctprobe:   %#lx+%#05x = %#010x\n", base, list[i], vals[i]);
	}

	if (roff >= 0) {
		u64 t0, t1;
		u32 c0, c1;

		pr_info("mctprobe: sampling %#lx+%#05x twice\n", base, roff);
		t0 = ktime_get_ns();
		c0 = readl(regs + roff);
		mdelay(10);
		c1 = readl(regs + roff);
		t1 = ktime_get_ns();
		rate_hz = div64_u64((u64)(u32)(c1 - c0) * NSEC_PER_SEC, t1 - t0);
		pr_info("mctprobe:   %#x -> %#x in %llu ns: %llu Hz%s\n", c0, c1,
			t1 - t0, rate_hz, c0 == c1 ? " (NOT COUNTING)" : "");
	}

	WRITE_ONCE(cur, -1);
	complete(&probe_done);
	return 0;
}

static int __init mctprobe_init(void)
{
	struct task_struct *t;
	int i;

	if (!strcmp(which, "v3")) {
		if (!base)
			base = 0x100d0000;
		memcpy(list, v3_offs, sizeof(v3_offs));
		nlist = ARRAY_SIZE(v3_offs);
		roff = 0x110;
	} else if (!strcmp(which, "v1")) {
		if (!base)
			base = 0x10050000;
		memcpy(list, v1_offs, sizeof(v1_offs));
		nlist = ARRAY_SIZE(v1_offs);
		roff = 0x100;
	}
	if (noffs) {
		memcpy(list, offs, noffs * sizeof(offs[0]));
		nlist = noffs;
		roff = -2;
	}
	if (rate_off != -1)
		roff = rate_off;
	if (!base || !nlist) {
		pr_err("mctprobe: nothing to read (which=v3|v1 or base=+offs=)\n");
		return -EINVAL;
	}
	for (i = 0; i < nlist; i++)
		if (list[i] > 0xffc || (list[i] & 3))
			return -EINVAL;
	if (roff > 0xffc)
		return -EINVAL;
	if (cpu < 0 || cpu >= nr_cpu_ids || !cpu_online(cpu))
		return -EINVAL;

	regs = ioremap(base, 0x1000);
	if (!regs)
		return -ENOMEM;

	t = kthread_create_on_cpu(probe_fn, NULL, cpu, "mctprobe/%u");
	if (IS_ERR(t)) {
		iounmap(regs);
		return PTR_ERR(t);
	}
	pr_info("mctprobe: %s block at %#lx, %d registers, on cpu%d, timeout %d ms\n",
		which, base, nlist, cpu, timeout_ms);
	wake_up_process(t);

	if (!wait_for_completion_timeout(&probe_done, msecs_to_jiffies(timeout_ms))) {
		i = READ_ONCE(cur);
		pr_emerg("mctprobe: NO ANSWER after %d ms: cpu%d is stuck reading %#lx+%#05x "
			 "(bus stall: block absent, unclocked or powered down). "
			 "Do not rmmod; expect RCU stalls; force a restart.\n",
			 timeout_ms, cpu, base, i >= 0 ? list[i] : roff);
		return 0;	/* keep our text alive under the stuck CPU */
	}
	pr_info("mctprobe: done, %d registers read%s\n", nlist,
		roff >= 0 ? ", counter sampled" : "");
	return 0;
}

static void __exit mctprobe_exit(void)
{
	if (completion_done(&probe_done))
		iounmap(regs);
}

module_init(mctprobe_init);
module_exit(mctprobe_exit);
MODULE_DESCRIPTION("Read-only MCT register probe for zumapro");
MODULE_LICENSE("GPL");
