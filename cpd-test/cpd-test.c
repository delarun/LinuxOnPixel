// SPDX-License-Identifier: GPL-2.0
/*
 * cpd-test: mark CPUs going offline the way Google's exynos-cpupm does on
 * Tensor G4 (zumapro), so that the power-management firmware (APM) powers a
 * cluster's shared logic down when its last core goes offline.
 *
 * Google's cpuhp_cpupm_offline() (drivers/soc/google/exynos-cpupm.c) writes
 * CPU_INFORM(cpu) = C2 (1) for a core going offline, and CPD (2) for the last
 * online core of a cluster (cal_cluster_disable -> pmucal_powermode_hint);
 * cpuhp online writes C1 (0). Mainline never writes 2, and the reverse
 * engineering of BL31/APM (private/firmware-re/REPORT.md) shows APM refuses
 * system sleep ("ErrClOn") while clusters 1 and 2 are still powered.
 *
 * Clusters on zumapro: 0-3, 4-6, 7 (CL0 holds the boot core and is never
 * marked CPD here). CPU_INFORM is at PMU_ALIVE + 0x860 + 4 * cpu, written
 * through the exynos-pmu regmap (needs kernel patch 0003 for the allow-list).
 *
 *   insmod cpd-test.ko            # marks from now on
 *   insmod cpd-test.ko use_cpd=0  # only C2, never CPD (control run)
 */
#include <linux/cpuhotplug.h>
#include <linux/cpumask.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/soc/samsung/exynos-pmu.h>

#define CPD_CPU_INFORM(c)	(0x860 + 4 * (c))
#define CPD_INFORM_C1		0
#define CPD_INFORM_C2		1
#define CPD_INFORM_CPD		2

static bool use_cpd = true;
module_param(use_cpd, bool, 0644);
MODULE_PARM_DESC(use_cpd, "Write CPD (2) on the last core of clusters 1 and 2 (default: true)");

static const int cpd_cluster_of[8] = { 0, 0, 0, 0, 1, 1, 1, 2 };
static struct regmap *cpd_pmu;
static int cpd_state;

static bool cpd_last_in_cluster(unsigned int cpu)
{
	unsigned int c, n = 0;

	for_each_online_cpu(c)
		if (c < ARRAY_SIZE(cpd_cluster_of) &&
		    cpd_cluster_of[c] == cpd_cluster_of[cpu])
			n++;
	return n == 1;	/* the dying core is still online here */
}

static int cpd_offline(unsigned int cpu)
{
	u32 v = CPD_INFORM_C2;
	int ret;

	if (cpu >= ARRAY_SIZE(cpd_cluster_of))
		return 0;
	if (READ_ONCE(use_cpd) && cpd_cluster_of[cpu] && cpd_last_in_cluster(cpu))
		v = CPD_INFORM_CPD;
	ret = regmap_write(cpd_pmu, CPD_CPU_INFORM(cpu), v);
	pr_info("cpd-test: cpu%u offline, CPU_INFORM=%u (%d)\n", cpu, v, ret);
	return 0;
}

static int cpd_online(unsigned int cpu)
{
	if (cpu < ARRAY_SIZE(cpd_cluster_of))
		regmap_write(cpd_pmu, CPD_CPU_INFORM(cpu), CPD_INFORM_C1);
	return 0;
}

static int __init cpd_init(void)
{
	cpd_pmu = exynos_get_pmu_regmap();
	if (IS_ERR(cpd_pmu))
		return PTR_ERR(cpd_pmu);
	cpd_state = cpuhp_setup_state_nocalls(CPUHP_AP_ONLINE_DYN, "cpd-test:online",
					      cpd_online, cpd_offline);
	if (cpd_state < 0)
		return cpd_state;
	pr_info("cpd-test: loaded, use_cpd=%d\n", use_cpd);
	return 0;
}

static void __exit cpd_exit(void)
{
	cpuhp_remove_state_nocalls(cpd_state);
}

module_init(cpd_init);
module_exit(cpd_exit);
MODULE_DESCRIPTION("Tensor G4: CPU_INFORM C2/CPD on CPU offline, as Google's exynos-cpupm");
MODULE_LICENSE("GPL");
