// SPDX-License-Identifier: GPL-2.0-only
/*
 * zumapro-mif-sleep: lower the Tensor G4 (zumapro) MIF clock during s2idle.
 *
 * Step 2 of sleep-modem/REPORT.md. On Pixel 9a (same zumapro SoC), lowering
 * MIF from 2028 MHz to 421 MHz during s2idle saved ~57 mA on cable
 * (upstream omamobile device/tegu/SLEEP-PLAN.md:346-352).
 *
 * Uses the existing mainline clk-acpm clock provider on google,zumapro-acpm-ipc
 * (clock index 0 = ZUMAPRO_CLK_ACPM_DVFS_MIF, drivers/clk/samsung/clk-acpm.c).
 *
 * Safety:
 *   - dry_run=1 by default: on first insmod only reads and logs the current
 *     MIF frequency and PM events without calling clk_set_rate().
 *   - Switch dry_run=0 only after verifying the read-only probe succeeded.
 *   - Enforces a minimum floor (min_khz=421000, stock's lowest MIF OPP
 *     0x66c88 = 421000 kHz in stock-0.dts:13129).
 *   - Restores the saved MIF rate on PM_POST_SUSPEND and on module unload.
 *   - Note: on Pixel 9a an out-of-tree MIF-sleep notifier was once suspected
 *     in 1 of 8 no-wake sleeps (before fixes #247 and C2-hook); test attended.
 */

#include <linux/clk.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/suspend.h>
#include <linux/units.h>

#define ZUMAPRO_ACPM_CLK_MIF		0
#define ZUMAPRO_MIF_FLOOR_KHZ		421000U
#define ZUMAPRO_MIF_CEIL_KHZ		3744000U

static unsigned int sleep_khz = ZUMAPRO_MIF_FLOOR_KHZ;
module_param(sleep_khz, uint, 0644);
MODULE_PARM_DESC(sleep_khz,
		 "Target MIF rate during s2idle in kHz (default 421000)");

static bool dry_run = true;
module_param(dry_run, bool, 0644);
MODULE_PARM_DESC(dry_run,
		 "1 = log only, do not change MIF rate (default 1); 0 = active");

static DEFINE_MUTEX(mif_lock);
static struct clk *mif_clk;
static unsigned long saved_rate_hz;
static bool lowered;

static int zumapro_mif_pm_notify(struct notifier_block *nb,
				 unsigned long event, void *unused)
{
	unsigned long cur_hz, target_hz;
	unsigned int req_khz;
	int ret;

	switch (event) {
	case PM_SUSPEND_PREPARE:
		mutex_lock(&mif_lock);
		cur_hz = clk_get_rate(mif_clk);
		req_khz = clamp(sleep_khz, ZUMAPRO_MIF_FLOOR_KHZ,
				ZUMAPRO_MIF_CEIL_KHZ);
		target_hz = (unsigned long)req_khz * HZ_PER_KHZ;

		if (dry_run) {
			pr_info("zumapro-mif-sleep: [dry_run] suspend prepare: MIF=%lu kHz (would set %u kHz)\n",
				cur_hz / HZ_PER_KHZ, req_khz);
			mutex_unlock(&mif_lock);
			return NOTIFY_DONE;
		}

		if (!cur_hz) {
			pr_warn("zumapro-mif-sleep: MIF rate reads 0, skipping\n");
			mutex_unlock(&mif_lock);
			return NOTIFY_DONE;
		}

		saved_rate_hz = cur_hz;
		if (target_hz < cur_hz) {
			ret = clk_set_rate(mif_clk, target_hz);
			if (ret) {
				pr_warn("zumapro-mif-sleep: set MIF %u kHz failed (%d)\n",
					req_khz, ret);
			} else {
				lowered = true;
				pr_info("zumapro-mif-sleep: MIF %lu -> %lu kHz for sleep\n",
					cur_hz / HZ_PER_KHZ,
					clk_get_rate(mif_clk) / HZ_PER_KHZ);
			}
		}
		mutex_unlock(&mif_lock);
		break;

	case PM_POST_SUSPEND:
		mutex_lock(&mif_lock);
		if (lowered && saved_rate_hz) {
			ret = clk_set_rate(mif_clk, saved_rate_hz);
			if (ret)
				pr_warn("zumapro-mif-sleep: restore MIF %lu kHz failed (%d)\n",
					saved_rate_hz / HZ_PER_KHZ, ret);
			else
				pr_info("zumapro-mif-sleep: MIF restored to %lu kHz\n",
					clk_get_rate(mif_clk) / HZ_PER_KHZ);
			lowered = false;
			saved_rate_hz = 0;
		} else if (dry_run) {
			pr_info("zumapro-mif-sleep: [dry_run] post suspend: MIF=%lu kHz\n",
				clk_get_rate(mif_clk) / HZ_PER_KHZ);
		}
		mutex_unlock(&mif_lock);
		break;

	default:
		break;
	}

	return NOTIFY_DONE;
}

static struct notifier_block zumapro_mif_pm_nb = {
	.notifier_call = zumapro_mif_pm_notify,
	/* Run after link-up early refusal (-EBUSY) so refused sleeps stay fast. */
	.priority = -10,
};

static int __init zumapro_mif_sleep_init(void)
{
	struct device_node *np;
	unsigned long cur_hz;
	int ret;

	np = of_find_compatible_node(NULL, NULL, "google,zumapro-acpm-ipc");
	if (!np) {
		pr_err("zumapro-mif-sleep: google,zumapro-acpm-ipc node not found\n");
		return -ENODEV;
	}

	mif_clk = of_clk_get(np, ZUMAPRO_ACPM_CLK_MIF);
	of_node_put(np);
	if (IS_ERR(mif_clk)) {
		ret = PTR_ERR(mif_clk);
		mif_clk = NULL;
		pr_err("zumapro-mif-sleep: failed to get ACPM MIF clk (%d); is clk_acpm loaded?\n",
		       ret);
		return ret;
	}

	cur_hz = clk_get_rate(mif_clk);
	ret = register_pm_notifier(&zumapro_mif_pm_nb);
	if (ret) {
		clk_put(mif_clk);
		mif_clk = NULL;
		return ret;
	}

	pr_info("zumapro-mif-sleep: ready (current MIF=%lu kHz, sleep_khz=%u, dry_run=%d)\n",
		cur_hz / HZ_PER_KHZ, sleep_khz, dry_run);
	return 0;
}

static void __exit zumapro_mif_sleep_exit(void)
{
	unregister_pm_notifier(&zumapro_mif_pm_nb);
	mutex_lock(&mif_lock);
	if (lowered && saved_rate_hz) {
		clk_set_rate(mif_clk, saved_rate_hz);
		lowered = false;
	}
	mutex_unlock(&mif_lock);
	clk_put(mif_clk);
	mif_clk = NULL;
	pr_info("zumapro-mif-sleep: unloaded\n");
}

module_init(zumapro_mif_sleep_init);
module_exit(zumapro_mif_sleep_exit);

MODULE_DESCRIPTION("Lower Tensor G4 (zumapro) MIF frequency via ACPM during s2idle");
MODULE_LICENSE("GPL");
