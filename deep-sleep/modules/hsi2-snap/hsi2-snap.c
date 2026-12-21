// SPDX-License-Identifier: GPL-2.0
/*
 * hsi2-snap: read-only snapshot of the zumapro HSI2 power domain state,
 * printed at module load and in syscore suspend (the last step before the
 * kernel hands the SoC to the firmware for system sleep).
 *
 * The same source builds for the stock Android 6.1 kernel and for our
 * mainline kernel, so the two snapshots can be compared line by line.
 *
 * Only registers known from Google's tables are read, one by one: reading
 * an unimplemented offset on this SoC raises an SError.
 */
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/syscore_ops.h>
#include <linux/version.h>

/* syscore callbacks take a data pointer since 6.18 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
#define SNAP_ARG void *data
#else
#define SNAP_ARG void
#endif

#define PMU_BASE	0x15460000UL	/* PMU, offsets below are from its base */
#define PMU_SIZE	0x4000
#define CMU_BASE	0x13000000UL	/* CMU_HSI2 */
#define CMU_SIZE	0x4000
#define SYSREG_BASE	0x13020000UL	/* SYSREG_HSI2 */
#define SYSREG_SIZE	0x1000

#define HSI2_STATUS	0x2b84

static const u16 pmu_regs[] = {
	0x2b84, 0x2b88, 0x2ba0, 0x2ba4,		/* HSI2 STATUS/STATES/OUT/IN */
	0x2988, 0x29a0, 0x29a4,			/* NOCL2AA STATES/OUT/IN */
	0x3ec0, 0x3ec4, 0x3ec8,			/* PHY isolation: UFS, PCIe0, PCIe1 */
};

static const u16 cmu_misc[] = {
	0x0600, 0x0610, 0x0620, 0x0630,		/* PLL_CON0 mux user */
	0x0800,					/* OPTION */
};

static const u16 cmu_gates[] = {
	0x2008, 0x2060, 0x20cc, 0x20d0, 0x20e8, 0x210c, 0x2110, 0x2114,
	0x2094, 0x2088, 0x2090, 0x208c, 0x2098, 0x209c, 0x201c, 0x2000,
	0x2020, 0x20a4, 0x2038, 0x203c, 0x204c, 0x2050,
};

static const u16 cmu_qch[] = {
	0x3000, 0x3004, 0x3024, 0x3028, 0x302c, 0x3030, 0x3034, 0x3038, 0x303c, 0x3040,
	0x3044, 0x3048, 0x304c, 0x3050, 0x3054, 0x3058, 0x305c, 0x3060, 0x3064, 0x3068,
	0x306c, 0x3070, 0x3074, 0x3078, 0x307c, 0x3080, 0x3084, 0x3088, 0x308c, 0x3090,
	0x3094, 0x3098, 0x309c, 0x30a0, 0x30a4, 0x30a8, 0x30ac, 0x30b0, 0x30b4, 0x30b8,
	0x30bc, 0x30c0, 0x30c4, 0x30c8, 0x30cc, 0x30d0,
};

static const u16 sysreg_regs[] = { 0x0104, 0x0710 };

static void __iomem *pmu, *cmu, *sysreg;

static void dump(const char *tag, void __iomem *base, const u16 *offs,
		 unsigned int n, const char *when)
{
	char buf[16 * 14 + 8];
	unsigned int i, j, len;

	for (i = 0; i < n; i += 16) {
		len = 0;
		for (j = i; j < n && j < i + 16; j++)
			len += scnprintf(buf + len, sizeof(buf) - len, " %04x:%08x",
					 offs[j], readl(base + offs[j]));
		pr_info("hsi2-snap %s %s:%s\n", when, tag, buf);
	}
}

static void snap(const char *when)
{
	dump("pmu", pmu, pmu_regs, ARRAY_SIZE(pmu_regs), when);
	if (!(readl(pmu + HSI2_STATUS) & 1)) {
		pr_info("hsi2-snap %s: HSI2 is off, CMU/SYSREG not read\n", when);
		return;
	}
	dump("cmu", cmu, cmu_misc, ARRAY_SIZE(cmu_misc), when);
	dump("gate", cmu, cmu_gates, ARRAY_SIZE(cmu_gates), when);
	dump("qch", cmu, cmu_qch, ARRAY_SIZE(cmu_qch), when);
	dump("sysreg", sysreg, sysreg_regs, ARRAY_SIZE(sysreg_regs), when);
}

static int snap_suspend(SNAP_ARG)
{
	snap("suspend");
	return 0;
}

static void snap_resume(SNAP_ARG)
{
	snap("resume");
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
static const struct syscore_ops snap_sops = {
	.suspend = snap_suspend,
	.resume = snap_resume,
};

static struct syscore snap_ops = {
	.ops = &snap_sops,
};
#define snap_register(x)	register_syscore(x)
#define snap_unregister(x)	unregister_syscore(x)
#else
static struct syscore_ops snap_ops = {
	.suspend = snap_suspend,
	.resume = snap_resume,
};
#define snap_register(x)	register_syscore_ops(x)
#define snap_unregister(x)	unregister_syscore_ops(x)
#endif

static int __init snap_init(void)
{
	pmu = ioremap(PMU_BASE, PMU_SIZE);
	cmu = ioremap(CMU_BASE, CMU_SIZE);
	sysreg = ioremap(SYSREG_BASE, SYSREG_SIZE);
	if (!pmu || !cmu || !sysreg) {
		if (pmu)
			iounmap(pmu);
		if (cmu)
			iounmap(cmu);
		if (sysreg)
			iounmap(sysreg);
		return -ENOMEM;
	}
	snap("load");
	snap_register(&snap_ops);
	return 0;
}

static void __exit snap_exit(void)
{
	snap_unregister(&snap_ops);
	iounmap(sysreg);
	iounmap(cmu);
	iounmap(pmu);
}

module_init(snap_init);
module_exit(snap_exit);
MODULE_DESCRIPTION("zumapro HSI2 state snapshot before system sleep");
MODULE_LICENSE("GPL");
