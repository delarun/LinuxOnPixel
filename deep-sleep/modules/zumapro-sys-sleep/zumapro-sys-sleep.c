// SPDX-License-Identifier: GPL-2.0-only
/*
 * zumapro-sys-sleep.c - Table-driven SYS_SLEEP (deep) syscore + PMUCAL engine
 * for Google Pixel 10a (stallion / Tensor G4 / zumapro).
 *
 * Purpose (Stage 3 of deep-sleep/REPORT.md):
 *   Implements the AP-side SYS_SLEEP entry/exit sequence required around
 *   mainline PSCI SYSTEM_SUSPEND (SMC 0xC400000E):
 *     1. Wakeup mask programming (WAKEUP_INT_EN 0x3944, WAKEUP2_INT_EN 0x3964,
 *        optional EINT_WAKEUP_MASK 0x3a80..0x3a84 override; 0x3a88 is not
 *        writable on zumapro — EL3 rejects it with -EINVAL).
 *     2. CPU_INFORM(cpu) = CPU_INFORM_SLEEP (4) via mainline exynos-pmu SMC regmap.
 *     3. Save/restore of 336 CMU/DIV/MUX/QCH/SHORTSTOP/CLKDIVSTEP registers
 *        from Google's flexpmu_cal_system_zuma.h (skipping 223 diagnostic reads).
 *     4. enter_sleep (3 ops), exit_sleep (28 ops), early_sleep (9 ops).
 *     5. FLEXPMU_DBG counter readout from APM SRAM (0x15700000 + 0xa000) to
 *        distinguish real AP SoC power-down from early wakeup and log wake reason.
 *     6. Mainline-safe pad retention release (TOP_OUT 0x3920 bits 7,9,11-14)
 *        deferred to resume_early AFTER samsung_pinctrl_resume() restores GPIO
 *        registers (in Google's 6.1 tree pinctrl was syscore; in mainline 7.3
 *        pinctrl is resume_early).
 *
 * Safety defaults (mandatory):
 *   - enable=0 (default): blocks PM_SUSPEND_MEM (returns -EPERM) so accidental
 *     deep sleep is impossible; completely inert during s2idle.
 *   - dry_run=1 (default): when enable=1, runs the read-only save_sleep pass
 *     and counter snapshot, logs diagnostics, and aborts with -ECANCELED before
 *     touching PMU enter registers or calling PSCI SYSTEM_SUSPEND.
 *   - Real SYS_SLEEP requires BOTH enable=1 AND dry_run=0 AND Patch 0001
 *     (zuma PMU regmap allow-list) installed.
 *
 * Derived from Google's GPL-2.0-only kernel sources (android-gs-tegu-6.1-android16):
 *   - drivers/soc/google/exynos-pm.c
 *   - drivers/soc/google/cal-if/pmucal_system.c
 *   - drivers/soc/google/cal-if/pmucal_rae.c
 *   - drivers/soc/google/cal-if/pmucal_powermode.c
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_define_zuma.h
 *   - drivers/soc/google/acpm/acpm_flexpmu_dbg.c
 *   - drivers/soc/google/acpm/fw_header/{framework.h,common.h}
 *
 * Verification status:
 *   Compile-checked against out-stallion (7.3.0-rc6-omamobile-push1-pocket)
 *   with LLVM=1 W=1. Not yet run on phone hardware.
 */

#define pr_fmt(fmt) "zumapro-sys-sleep: " fmt

#include <linux/bitops.h>
#include <linux/debugfs.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/smp.h>
#include <linux/soc/samsung/exynos-pmu.h>
#include <linux/string.h>
#include <linux/suspend.h>
#include <linux/syscore_ops.h>

#include "zumapro-sys-sleep-tables.h"

#define ZUMA_PMU_BASE_PA	0x15460000U
#define ZUMA_PMU_CPU_INFORM(c)	(0x0860U + ((c) * 4U))
#define ZUMA_PMU_CL0_CPU0_INTEN	0x1044U
#define ZUMA_PMU_TOP_OUT	0x3920U
#define ZUMA_PMU_WAKEUP_INT_EN	0x3944U
#define ZUMA_PMU_WAKEUP_STAT	0x3950U
#define ZUMA_PMU_WAKEUP2_INT_EN	0x3964U
#define ZUMA_PMU_WAKEUP2_STAT	0x3970U
#define ZUMA_PMU_SYSTEM_CTRL	0x3a10U
#define ZUMA_PMU_EINT_MASK0	0x3a80U
#define ZUMA_PMU_EINT_MASK1	0x3a84U
#define ZUMA_PMU_EINT_MASK2	0x3a88U

#define ZUMA_CPU_INFORM_CLEAR	0U
#define ZUMA_CPU_INFORM_SLEEP	4U

#define ZUMA_APM_SRAM_BASE	0x15700000UL
#define ZUMA_APM_SRAM_SIZE	0x58000UL
#define ZUMA_ACPM_INITDATA_OFF	0xa000U

#define FLEXPMU_DATA_LINE	16U
#define FLEXPMU_DATA_IDX	8U
#define FLEXPMU_DID_SW_FLAG	10U
#define FLEXPMU_DID_AP_SLEEP	22U
#define FLEXPMU_DID_MIF_SLEEP	23U

/* Runtime safety knobs - SYS_SLEEP is strictly OFF by default */
static bool enable;
module_param(enable, bool, 0644);
MODULE_PARM_DESC(enable, "Allow SYS_SLEEP syscore path on mem/deep (default: false; refuses deep)");

static bool dry_run = true;
module_param(dry_run, bool, 0644);
MODULE_PARM_DESC(dry_run, "Run save_sleep read-only & abort before PSCI SYSTEM_SUSPEND (default: true)");

static bool apply_lpm_init;
module_param(apply_lpm_init, bool, 0444);
MODULE_PARM_DESC(apply_lpm_init, "Apply guarded pmucal_lpm_init[] table once at module load (default: false)");

static bool defer_pad_release = true;
module_param(defer_pad_release, bool, 0644);
MODULE_PARM_DESC(defer_pad_release, "Release TOP_OUT pad retention in resume_early after pinctrl (default: true)");

static bool skip_save_restore;
module_param(skip_save_restore, bool, 0644);
MODULE_PARM_DESC(skip_save_restore, "Diagnostic only: skip CMU save/restore (default: false)");

static unsigned int wakeup_int_en0 = 0x0001d0bfU;
module_param(wakeup_int_en0, uint, 0644);
MODULE_PARM_DESC(wakeup_int_en0, "PMU WAKEUP_INT_EN (0x3944) value (stock zumapro: 0x1d0bf)");

static unsigned int wakeup_int_en1 = 0x000001f0U;
module_param(wakeup_int_en1, uint, 0644);
MODULE_PARM_DESC(wakeup_int_en1, "PMU WAKEUP2_INT_EN (0x3964) value (stock zumapro: 0x1f0)");

static bool eint_mask_override;
module_param(eint_mask_override, bool, 0644);
MODULE_PARM_DESC(eint_mask_override, "Override EINT_WAKEUP_MASK(0..1) instead of using pinctrl values (default: false)");

static unsigned int eint_mask0 = 0xffffffffU;
module_param(eint_mask0, uint, 0644);
MODULE_PARM_DESC(eint_mask0, "Override value for PMU EINT_WAKEUP_MASK 0x3a80 (0=enabled, 1=masked)");

static unsigned int eint_mask1 = 0xffffffffU;
module_param(eint_mask1, uint, 0644);
MODULE_PARM_DESC(eint_mask1, "Override value for PMU EINT_WAKEUP_MASK2 0x3a84 (0=enabled, 1=masked)");

struct acpm_fw_hdr {
	u32 plugins;
	u32 num_plugins;
	u32 ipc_channels;
	u32 num_ipc_channels;
};

struct acpm_plugin_sram {
	u32 id;
	u32 base_addr;
	u32 acpm_ops;
	u32 plugin_ops;
	u32 secure_func_mask;
	u32 extern_func_mask;
	u32 timer_period;
	u32 timer_multiplier;
	u8 is_attached;
	u8 pad0[3];
	u32 size;
	u8 stay_attached;
	u8 pad1[3];
	u32 fw_name;
};

struct acpm_plugin_ops_sram {
	u32 ipc_handler;
	u32 irq_handler;
	u32 timer_event_handler;
	u32 extern_func;
	char build_version[48];
	u8 major;
	u8 minor;
	u8 pad[2];
	u32 buffers;
};

struct acpm_plugin_buf_sram {
	u32 size;
	u32 address;
	u32 next;
	char name[12];
};

struct zss_ctx {
	struct regmap *pmureg;
	bool pmureg_ready;
	void __iomem *mmio_va[ARRAY_SIZE(zumapro_mmio_regions)];
	void __iomem *sram_va;
	void __iomem *flexpmu_va;
	u32 flexpmu_off;
	u32 save_vals[ARRAY_SIZE(zumapro_save_sleep_seq)];
	bool save_valid[ARRAY_SIZE(zumapro_save_sleep_seq)];

	/* Per-sleep state */
	bool entered_sys_sleep;
	bool need_pad_release;
	u32 apdn_prev;
	u32 mifdn_prev;
	u32 early_prev;
	u32 mif_req_prev;

	/* Cumulative telemetry */
	u32 count_deep_blocked;
	u32 count_dry_run;
	u32 count_real_sleep;
	u32 count_early_wake;
	u32 last_wakeup_stat0;
	u32 last_wakeup_stat1;
	u32 last_apdn_delta;
	u32 last_mifdn_delta;

	struct platform_device *pdev;
	struct dentry *dbg_dir;
};

static struct zss_ctx g_zss;

static void __iomem *zss_find_va(struct zss_ctx *ctx, u32 base_pa)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(zumapro_mmio_regions); i++) {
		if (zumapro_mmio_regions[i].base_pa == base_pa)
			return ctx->mmio_va[i];
	}
	return NULL;
}

static int zss_reg_read(struct zss_ctx *ctx, u32 base_pa, u32 off, u32 *val)
{
	void __iomem *va;

	if (base_pa == ZUMA_PMU_BASE_PA) {
		unsigned int tmp = 0;
		int ret = regmap_read(ctx->pmureg, off, &tmp);

		if (ret)
			return ret;
		*val = tmp;
		return 0;
	}

	va = zss_find_va(ctx, base_pa);
	if (!va)
		return -ENOENT;
	*val = readl(va + off);
	return 0;
}

static int zss_reg_write(struct zss_ctx *ctx, u32 base_pa, u32 off,
			 u32 mask, u32 val)
{
	void __iomem *va;
	u32 cur;
	int ret;

	if (base_pa == ZUMA_PMU_BASE_PA) {
		if (mask == U32_MAX)
			return regmap_write(ctx->pmureg, off, val);
		ret = zss_reg_read(ctx, base_pa, off, &cur);
		if (ret)
			return ret;
		cur = (cur & ~mask) | (val & mask);
		return regmap_write(ctx->pmureg, off, cur);
	}

	va = zss_find_va(ctx, base_pa);
	if (!va)
		return -ENOENT;

	if (mask == U32_MAX) {
		writel(val, va + off);
	} else {
		cur = readl(va + off);
		cur = (cur & ~mask) | (val & mask);
		writel(cur, va + off);
	}
	return 0;
}

static bool zss_cond_match(struct zss_ctx *ctx, const struct zss_reg_step *s)
{
	u32 reg = 0;

	if (!s->cond_base_pa)
		return true;
	if (zss_reg_read(ctx, s->cond_base_pa, s->cond_offset, &reg))
		return false;
	return (reg & s->cond_mask) == s->cond_value;
}

static int zss_run_seq(struct zss_ctx *ctx, const struct zss_reg_step *seq,
		       unsigned int count)
{
	unsigned int i;
	int ret = 0;

	for (i = 0; i < count; i++) {
		const struct zss_reg_step *s = &seq[i];
		u32 pend = 0;

		switch (s->op) {
		case ZSS_OP_WRITE:
			ret = zss_reg_write(ctx, s->base_pa, s->offset,
					    s->mask, s->value);
			break;
		case ZSS_OP_COND_WRITE:
			if (zss_cond_match(ctx, s))
				ret = zss_reg_write(ctx, s->base_pa, s->offset,
						    s->mask, s->value);
			break;
		case ZSS_OP_CLEAR_PEND:
			ret = zss_reg_read(ctx, s->cond_base_pa, s->cond_offset, &pend);
			if (!ret) {
				pend &= s->cond_mask;
				ret = zss_reg_write(ctx, s->base_pa, s->offset,
						    U32_MAX, pend & s->mask);
			}
			break;
		case ZSS_OP_SET_BIT_ATOMIC:
			if (s->base_pa == ZUMA_PMU_BASE_PA && s->value < 32)
				ret = regmap_update_bits(ctx->pmureg, s->offset,
							 BIT(s->value), BIT(s->value));
			else
				ret = -EINVAL;
			break;
		default:
			ret = -EINVAL;
			break;
		}
		if (ret) {
			pr_err("seq step %u (base 0x%08x+0x%04x op %u) failed: %d\n",
			       i, s->base_pa, s->offset, s->op, ret);
			return ret;
		}
	}
	return 0;
}

static int zss_save_sleep_regs(struct zss_ctx *ctx, unsigned int *saved_cnt)
{
	unsigned int i, cnt = 0;
	int ret;

	for (i = 0; i < ARRAY_SIZE(zumapro_save_sleep_seq); i++) {
		const struct zss_reg_step *s = &zumapro_save_sleep_seq[i];
		u32 val = 0;

		ctx->save_valid[i] = false;
		if (s->op == ZSS_OP_COND_SAVE_RESTORE && !zss_cond_match(ctx, s))
			continue;

		ret = zss_reg_read(ctx, s->base_pa, s->offset, &val);
		if (ret) {
			pr_err("save_sleep[%u] read 0x%08x+0x%04x failed: %d\n",
			       i, s->base_pa, s->offset, ret);
			return ret;
		}
		ctx->save_vals[i] = val & s->mask;
		ctx->save_valid[i] = true;
		cnt++;
	}
	if (saved_cnt)
		*saved_cnt = cnt;
	return 0;
}

static int zss_restore_sleep_regs(struct zss_ctx *ctx)
{
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(zumapro_save_sleep_seq); i++) {
		const struct zss_reg_step *s = &zumapro_save_sleep_seq[i];

		if (!ctx->save_valid[i])
			continue;
		ctx->save_valid[i] = false;

		if (s->op == ZSS_OP_COND_SAVE_RESTORE && !zss_cond_match(ctx, s))
			continue;

		ret = zss_reg_write(ctx, s->base_pa, s->offset,
				    s->mask, ctx->save_vals[i]);
		if (ret) {
			pr_err("restore_sleep[%u] write 0x%08x+0x%04x failed: %d\n",
			       i, s->base_pa, s->offset, ret);
			return ret;
		}
	}
	return 0;
}

static void zss_release_pad_retention(struct zss_ctx *ctx)
{
	u32 mask = 0;
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(zumapro_pad_release_bits); i++)
		mask |= BIT(zumapro_pad_release_bits[i]);

	/*
	 * gs101-pmu.c tensor_sec_update_bits() uses TENSOR_SET_BITS
	 * (offset | 0xc000, bit_idx) for each bit in mask, matching
	 * Google's PMUCAL_SET_BIT_ATOMIC on TOP_OUT (0x3920).
	 */
	ret = regmap_update_bits(ctx->pmureg, ZUMA_PMU_TOP_OUT, mask, mask);
	if (ret)
		pr_err("TOP_OUT pad-retention release failed: %d\n", ret);
}

static bool sram_range_ok(u32 off, u32 len)
{
	if (off >= ZUMA_APM_SRAM_SIZE)
		return false;
	return len <= (ZUMA_APM_SRAM_SIZE - off);
}

static void zss_find_flexpmu_dbg(struct zss_ctx *ctx)
{
	struct acpm_fw_hdr hdr;
	u32 i;

	if (!ctx->sram_va)
		return;

	memcpy_fromio(&hdr, ctx->sram_va + ZUMA_ACPM_INITDATA_OFF, sizeof(hdr));
	if (hdr.num_plugins == 0 || hdr.num_plugins > 64)
		return;
	if (!sram_range_ok(hdr.plugins, hdr.num_plugins * sizeof(struct acpm_plugin_sram)))
		return;

	for (i = 0; i < hdr.num_plugins; i++) {
		struct acpm_plugin_sram pl;
		struct acpm_plugin_ops_sram pops;
		u32 next, guard_cnt = 0;

		memcpy_fromio(&pl, ctx->sram_va + hdr.plugins + i * sizeof(pl), sizeof(pl));
		if (!pl.plugin_ops || !sram_range_ok(pl.plugin_ops, sizeof(pops)))
			continue;

		memcpy_fromio(&pops, ctx->sram_va + pl.plugin_ops, sizeof(pops));
		if (pops.build_version[47] != '\0' || pops.major < 1)
			continue;

		next = pops.buffers;
		while (next && guard_cnt++ < 32) {
			struct acpm_plugin_buf_sram buf;
			char bname[13];

			if (!sram_range_ok(next, sizeof(buf)))
				break;
			memcpy_fromio(&buf, ctx->sram_va + next, sizeof(buf));
			memcpy(bname, buf.name, 12);
			bname[12] = '\0';

			if (!strcmp(bname, "FLEXPMU_DBG") &&
			    sram_range_ok(buf.address, buf.size) &&
			    buf.size >= (FLEXPMU_DID_MIF_SLEEP + 1) * FLEXPMU_DATA_LINE) {
				ctx->flexpmu_va = ctx->sram_va + buf.address;
				ctx->flexpmu_off = buf.address;
				return;
			}
			next = buf.next;
		}
	}
}

static u32 zss_flexpmu_read(struct zss_ctx *ctx, u32 did, u32 word_off)
{
	if (!ctx->flexpmu_va)
		return 0;
	return readl(ctx->flexpmu_va + did * FLEXPMU_DATA_LINE + FLEXPMU_DATA_IDX + word_off);
}

static void zss_log_wakeup_stat(u32 stat0, u32 stat1)
{
	unsigned long l0 = stat0;
	unsigned long l1 = stat1;
	int bit;

	pr_info("wakeup_stat=0x%08x wakeup2_stat=0x%08x\n", stat0, stat1);
	for_each_set_bit(bit, &l0, 32)
		pr_info("  wake0[%d]: %s\n", bit, zumapro_wakeup_stat0_names[bit]);
	for_each_set_bit(bit, &l1, 32)
		pr_info("  wake1[%d]: %s\n", bit, zumapro_wakeup_stat1_names[bit]);
}

static int zss_syscore_suspend(void *data)
{
	struct zss_ctx *ctx = data;
	unsigned int cpu = smp_processor_id();
	unsigned int saved_cnt = 0;
	int ret;

	/* Never interfere with s2idle (freeze) */
	if (pm_suspend_target_state == PM_SUSPEND_TO_IDLE)
		return 0;

	ctx->entered_sys_sleep = false;
	ctx->need_pad_release = false;

	if (!enable) {
		ctx->count_deep_blocked++;
		pr_warn("blocking mem/deep suspend because enable=0 (use s2idle or set enable=1)\n");
		return -EPERM;
	}

	if (!ctx->pmureg_ready) {
		pr_err("PMU regmap missing required SYS_SLEEP registers (install Patch 0001 first)\n");
		return -EIO;
	}

	/* Snapshot FLEXPMU_DBG counters before sleep */
	ctx->early_prev = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 0);
	ctx->apdn_prev = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 4);
	ctx->mifdn_prev = zss_flexpmu_read(ctx, FLEXPMU_DID_MIF_SLEEP, 4);
	ctx->mif_req_prev = (zss_flexpmu_read(ctx, FLEXPMU_DID_SW_FLAG, 4) >> 16) & 0xff;

	if (!skip_save_restore) {
		ret = zss_save_sleep_regs(ctx, &saved_cnt);
		if (ret)
			return ret;
	}

	if (dry_run) {
		ctx->count_dry_run++;
		pr_info("dry_run: cpu%u saved %u/%zu CMU regs, pre apdn=%u mifdn=%u early=%u mif_req=0x%02x; aborting before PSCI SYSTEM_SUSPEND\n",
			cpu, saved_cnt, ARRAY_SIZE(zumapro_save_sleep_seq),
			ctx->apdn_prev, ctx->mifdn_prev, ctx->early_prev,
			ctx->mif_req_prev);
		return -ECANCELED;
	}

	/* Program wakeup masks (EINT mask comes from pinctrl unless overridden).
	 * Note: zumapro has 58 wakeup EINTs (0..57) in 0x3a80..0x3a84; 0x3a88
	 * is rejected by EL3 SMC with -EINVAL and must not be written.
	 */
	if (eint_mask_override) {
		ret = regmap_write(ctx->pmureg, ZUMA_PMU_EINT_MASK0, eint_mask0);
		if (!ret)
			ret = regmap_write(ctx->pmureg, ZUMA_PMU_EINT_MASK1, eint_mask1);
		if (ret) {
			pr_err("failed to write EINT_WAKEUP_MASK(0..1): %d\n", ret);
			goto err_abort;
		}
	}
	ret = regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP_STAT, 0);
	if (!ret)
		ret = regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP2_STAT, 0);
	if (!ret)
		ret = regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP_INT_EN, wakeup_int_en0);
	if (!ret)
		ret = regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP2_INT_EN, wakeup_int_en1);
	if (ret) {
		pr_err("failed to program WAKEUP_INT_EN/STAT: %d\n", ret);
		goto err_abort;
	}

	/* Hint TF-A / APM that we are entering SYS_SLEEP */
	ret = regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu),
			   ZUMA_CPU_INFORM_SLEEP);
	if (ret) {
		pr_err("failed to write CPU_INFORM(%u)=SLEEP: %d\n", cpu, ret);
		goto err_abort;
	}

	/* Run 3-step enter_sleep sequence */
	ret = zss_run_seq(ctx, zumapro_enter_sleep_seq,
			  ARRAY_SIZE(zumapro_enter_sleep_seq));
	if (ret)
		goto err_abort;

	{
		unsigned int em0 = 0, em1 = 0;

		regmap_read(ctx->pmureg, ZUMA_PMU_EINT_MASK0, &em0);
		regmap_read(ctx->pmureg, ZUMA_PMU_EINT_MASK1, &em1);
		ctx->entered_sys_sleep = true;
		pr_info("entering SYS_SLEEP on cpu%u: saved=%u wake_en=0x%08x/0x%08x eint=0x%08x/0x%08x pre apdn=%u mifdn=%u\n",
			cpu, saved_cnt, wakeup_int_en0, wakeup_int_en1,
			em0, em1, ctx->apdn_prev, ctx->mifdn_prev);
	}
	return 0;

err_abort:
	regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP_INT_EN, 0);
	regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP2_INT_EN, 0);
	regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu), ZUMA_CPU_INFORM_CLEAR);
	return ret;
}

static void zss_syscore_resume(void *data)
{
	struct zss_ctx *ctx = data;
	unsigned int cpu = smp_processor_id();
	u32 apdn_post, mifdn_post, early_post;
	unsigned int stat0 = 0, stat1 = 0;
	bool is_early_wakeup;

	if (!ctx->entered_sys_sleep)
		return;
	ctx->entered_sys_sleep = false;

	early_post = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 0);
	apdn_post = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 4);
	mifdn_post = zss_flexpmu_read(ctx, FLEXPMU_DID_MIF_SLEEP, 4);

	if (ctx->flexpmu_va)
		is_early_wakeup = (apdn_post == ctx->apdn_prev);
	else
		is_early_wakeup = false;

	ctx->last_apdn_delta = apdn_post - ctx->apdn_prev;
	ctx->last_mifdn_delta = mifdn_post - ctx->mifdn_prev;

	if (is_early_wakeup) {
		ctx->count_early_wake++;
		pr_info("SYS_SLEEP early wakeup! apdn=%u mifdn=%u early=%u->%u mif_req=0x%02x\n",
			apdn_post, mifdn_post, ctx->early_prev, early_post,
			ctx->mif_req_prev);
		zss_run_seq(ctx, zumapro_early_sleep_seq,
			    ARRAY_SIZE(zumapro_early_sleep_seq));
		if (!skip_save_restore)
			zss_restore_sleep_regs(ctx);
		regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu),
			     ZUMA_CPU_INFORM_CLEAR);
	} else {
		ctx->count_real_sleep++;
		pr_info("SYS_SLEEP wake! apdn=%u(+%u) mifdn=%u(+%u) early=%u\n",
			apdn_post, ctx->last_apdn_delta,
			mifdn_post, ctx->last_mifdn_delta, early_post);
		zss_run_seq(ctx, zumapro_exit_sleep_seq,
			    ARRAY_SIZE(zumapro_exit_sleep_seq));
		if (!skip_save_restore)
			zss_restore_sleep_regs(ctx);
		regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu),
			     ZUMA_CPU_INFORM_CLEAR);

		if (defer_pad_release)
			ctx->need_pad_release = true;
		else
			zss_release_pad_retention(ctx);
	}

	regmap_read(ctx->pmureg, ZUMA_PMU_WAKEUP_STAT, &stat0);
	regmap_read(ctx->pmureg, ZUMA_PMU_WAKEUP2_STAT, &stat1);
	ctx->last_wakeup_stat0 = stat0;
	ctx->last_wakeup_stat1 = stat1;
	zss_log_wakeup_stat(stat0, stat1);
}

static const struct syscore_ops zss_syscore_ops = {
	.suspend = zss_syscore_suspend,
	.resume = zss_syscore_resume,
};

static struct syscore zss_syscore = {
	.ops = &zss_syscore_ops,
	.data = &g_zss,
};

static int zss_pm_resume_early(struct device *dev)
{
	struct zss_ctx *ctx = &g_zss;

	if (ctx->need_pad_release) {
		ctx->need_pad_release = false;
		zss_release_pad_retention(ctx);
		pr_info("released TOP_OUT pad retention in resume_early (after pinctrl)\n");
	}
	return 0;
}

static const struct dev_pm_ops zss_pm_ops = {
	SET_LATE_SYSTEM_SLEEP_PM_OPS(NULL, zss_pm_resume_early)
};

static struct platform_driver zss_pm_driver = {
	.driver = {
		.name = "zumapro-sys-sleep-pm",
		.pm = &zss_pm_ops,
	},
};

static int zss_status_show(struct seq_file *m, void *v)
{
	struct zss_ctx *ctx = &g_zss;

	seq_printf(m, "enable=%u dry_run=%u pmureg_ready=%u defer_pad_release=%u\n",
		   enable, dry_run, ctx->pmureg_ready, defer_pad_release);
	seq_printf(m, "wakeup_int_en=0x%08x/0x%08x eint_override=%u\n",
		   wakeup_int_en0, wakeup_int_en1, eint_mask_override);
	seq_printf(m, "flexpmu_dbg=%s (SRAM+0x%05x)\n",
		   ctx->flexpmu_va ? "FOUND" : "NOT_FOUND", ctx->flexpmu_off);
	if (ctx->flexpmu_va) {
		seq_printf(m, "live_counters: early=%u apsocdn=%u mifdn=%u mif_req=0x%02x\n",
			   zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 0),
			   zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 4),
			   zss_flexpmu_read(ctx, FLEXPMU_DID_MIF_SLEEP, 4),
			   (zss_flexpmu_read(ctx, FLEXPMU_DID_SW_FLAG, 4) >> 16) & 0xff);
	}
	seq_printf(m, "stats: deep_blocked=%u dry_run=%u real_sleep=%u early_wake=%u\n",
		   ctx->count_deep_blocked, ctx->count_dry_run,
		   ctx->count_real_sleep, ctx->count_early_wake);
	seq_printf(m, "last_wake: stat0=0x%08x stat1=0x%08x apdn_delta=%u mifdn_delta=%u\n",
		   ctx->last_wakeup_stat0, ctx->last_wakeup_stat1,
		   ctx->last_apdn_delta, ctx->last_mifdn_delta);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(zss_status);

static bool zss_verify_pmureg(struct regmap *pmureg)
{
	static const u32 required_offs[] = {
		ZUMA_PMU_CPU_INFORM(0),
		ZUMA_PMU_CL0_CPU0_INTEN,
		0x1504U,
		0x1704U,
		ZUMA_PMU_TOP_OUT,
		ZUMA_PMU_WAKEUP_INT_EN,
		ZUMA_PMU_WAKEUP_STAT,
		ZUMA_PMU_WAKEUP2_INT_EN,
		ZUMA_PMU_WAKEUP2_STAT,
		ZUMA_PMU_SYSTEM_CTRL,
		ZUMA_PMU_EINT_MASK0,
		ZUMA_PMU_EINT_MASK1,
	};
	unsigned int i, val = 0;

	for (i = 0; i < ARRAY_SIZE(required_offs); i++) {
		int ret = regmap_read(pmureg, required_offs[i], &val);

		if (ret) {
			pr_warn("PMU regmap missing offset 0x%04x (%d); Patch 0001 required before real SYS_SLEEP\n",
				required_offs[i], ret);
			return false;
		}
	}
	return true;
}

static void zss_unmap_all(struct zss_ctx *ctx)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(zumapro_mmio_regions); i++) {
		if (ctx->mmio_va[i]) {
			iounmap(ctx->mmio_va[i]);
			ctx->mmio_va[i] = NULL;
		}
	}
	if (ctx->sram_va) {
		iounmap(ctx->sram_va);
		ctx->sram_va = NULL;
		ctx->flexpmu_va = NULL;
	}
}

static int __init zumapro_sys_sleep_init(void)
{
	struct zss_ctx *ctx = &g_zss;
	unsigned int i;
	int ret;

	ctx->pmureg = exynos_get_pmu_regmap();
	if (IS_ERR(ctx->pmureg)) {
		ret = PTR_ERR(ctx->pmureg);
		pr_err("exynos_get_pmu_regmap() failed: %d\n", ret);
		return ret;
	}
	ctx->pmureg_ready = zss_verify_pmureg(ctx->pmureg);

	for (i = 0; i < ARRAY_SIZE(zumapro_mmio_regions); i++) {
		const struct zss_mmio_region *r = &zumapro_mmio_regions[i];

		if (!r->sleep_path && !apply_lpm_init)
			continue;
		ctx->mmio_va[i] = ioremap(r->base_pa, r->size);
		if (!ctx->mmio_va[i]) {
			pr_err("ioremap(0x%08x, 0x%x) failed\n", r->base_pa, r->size);
			ret = -ENOMEM;
			goto err_unmap;
		}
	}

	ctx->sram_va = ioremap(ZUMA_APM_SRAM_BASE, ZUMA_APM_SRAM_SIZE);
	if (ctx->sram_va)
		zss_find_flexpmu_dbg(ctx);

	if (apply_lpm_init) {
		if (!ctx->pmureg_ready) {
			pr_warn("skipping apply_lpm_init: PMU regmap not ready\n");
		} else {
			ret = zss_run_seq(ctx, zumapro_lpm_init_seq,
					  ARRAY_SIZE(zumapro_lpm_init_seq));
			pr_info("apply_lpm_init done (ret=%d)\n", ret);
		}
	}

	ret = platform_driver_register(&zss_pm_driver);
	if (ret)
		goto err_unmap;

	ctx->pdev = platform_device_register_simple("zumapro-sys-sleep-pm",
						    PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(ctx->pdev)) {
		ret = PTR_ERR(ctx->pdev);
		platform_driver_unregister(&zss_pm_driver);
		goto err_unmap;
	}

	register_syscore(&zss_syscore);

	ctx->dbg_dir = debugfs_create_dir("zumapro-sys-sleep", NULL);
	if (!IS_ERR_OR_NULL(ctx->dbg_dir))
		debugfs_create_file("status", 0444, ctx->dbg_dir, NULL, &zss_status_fops);

	pr_info("loaded: enable=%u dry_run=%u pmureg_ready=%u flexpmu_dbg=%s defer_pad_release=%u\n",
		enable, dry_run, ctx->pmureg_ready,
		ctx->flexpmu_va ? "FOUND" : "NOT_FOUND", defer_pad_release);
	return 0;

err_unmap:
	zss_unmap_all(ctx);
	return ret;
}

static void __exit zumapro_sys_sleep_exit(void)
{
	struct zss_ctx *ctx = &g_zss;

	debugfs_remove_recursive(ctx->dbg_dir);
	unregister_syscore(&zss_syscore);
	platform_device_unregister(ctx->pdev);
	platform_driver_unregister(&zss_pm_driver);
	zss_unmap_all(ctx);
	pr_info("unloaded\n");
}

module_init(zumapro_sys_sleep_init);
module_exit(zumapro_sys_sleep_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Table-driven SYS_SLEEP (deep) syscore driver for Pixel 10a (zumapro)");
MODULE_AUTHOR("LinuxOnPixel deep-sleep project");
