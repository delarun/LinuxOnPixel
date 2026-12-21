// SPDX-License-Identifier: GPL-2.0-only
/*
 * zumapro-sys-sleep-probe.c - Read-only SYS_SLEEP hardware state probe for
 * Google Pixel 10a (stallion / Tensor G4 / zumapro).
 *
 * Purpose (Stage 0 of deep-sleep/REPORT.md):
 *   Performs ZERO writes to any hardware register. Reads PMU_ALIVE
 *   (0x15460000), PMU_INTR_GEN (0x15470000), ACPM SRAM FLEXPMU_DBG buffer
 *   (0x15700000 + 0xa000), and optionally always-on/powered-on CMU/MIF/SYSREG
 *   registers, comparing current hardware values against what Google's
 *   SYS_SLEEP sequence expects (pmucal_lpm_init, enter_sleep, exit_sleep).
 *   Also checks whether mainline exynos_get_pmu_regmap() exposes the SYS_SLEEP
 *   PMU offsets (i.e. whether Patch 0001 is installed).
 *
 * Derived from Google's GPL-2.0-only kernel sources (android-gs-tegu-6.1-android16):
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_cpu_zuma.h
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_local_zuma.h
 *   - drivers/soc/google/acpm/acpm_flexpmu_dbg.c
 *   - drivers/soc/google/acpm/fw_header/{framework.h,common.h}
 *   - drivers/pinctrl/gs/pinctrl-gs.c (zumapro hardware EINT wake bit map)
 *   - stock-0.dts (exynos-pm / cpupm / acpm_ipc nodes)
 *
 * Verification status:
 *   Compile-checked against out-stallion (7.3.0-rc6-omamobile-push1-pocket)
 *   with LLVM=1 W=1. Not yet run on phone hardware.
 */

#define pr_fmt(fmt) "zumapro-sleep-probe: " fmt

#include <linux/debugfs.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/soc/samsung/exynos-pmu.h>
#include <linux/string.h>

#define ZUMA_PMU_BASE		0x15460000UL
#define ZUMA_PMU_SIZE		0x4000UL
#define ZUMA_PMU_INTR_GEN_BASE	0x15470000UL
#define ZUMA_PMU_INTR_GEN_SIZE	0x2000UL
#define ZUMA_APM_SRAM_BASE	0x15700000UL
#define ZUMA_APM_SRAM_SIZE	0x58000UL
#define ZUMA_ACPM_INITDATA_OFF	0xa000U

#define FLEXPMU_DATA_LINE	16U
#define FLEXPMU_DATA_IDX	8U
#define FLEXPMU_DID_CPU_STATUS	0U
#define FLEXPMU_DID_SEQ_STATUS	1U
#define FLEXPMU_DID_SW_FLAG	10U
#define FLEXPMU_DID_SOC_COUNT	16U
#define FLEXPMU_DID_MIF_COUNT	17U
#define FLEXPMU_DID_MIF_ALW_ON	21U
#define FLEXPMU_DID_AP_SLEEP	22U
#define FLEXPMU_DID_MIF_SLEEP	23U
#define FLEXPMU_DID_AP_SICD	24U
#define FLEXPMU_DID_MIF_SICD	25U

static bool probe_intr_gen = true;
module_param(probe_intr_gen, bool, 0444);
MODULE_PARM_DESC(probe_intr_gen, "Read PMU_INTR_GEN 0x15470000 (default: true)");

static bool probe_acpm = true;
module_param(probe_acpm, bool, 0444);
MODULE_PARM_DESC(probe_acpm, "Read APM SRAM 0x15700000 to locate FLEXPMU_DBG (default: true)");

static bool probe_cmu;
module_param(probe_cmu, bool, 0444);
MODULE_PARM_DESC(probe_cmu, "Also read always-on/ON CMU & MIF lpm_init registers (default: false)");

/* Subset of Google's acpm_framework/plugin/plugin_ops/plugin_buffer in APM SRAM */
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

struct named_reg {
	const char *name;
	u32 off;
	bool check_expected;
	u32 mask;
	u32 expected;
};

static const struct named_reg pmu_core_regs[] = {
	{ "IDLE_IP0",		0x03e0, false, 0, 0 },
	{ "IDLE_IP1",		0x03e4, false, 0, 0 },
	{ "IDLE_IP2",		0x03e8, false, 0, 0 },
	{ "IDLE_IP3",		0x03ec, false, 0, 0 },
	{ "PMU_INFORM0",	0x0800, true,  0xffffffffU, 0x00000001U },
	{ "CPU_INFORM0",	0x0860, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM1",	0x0864, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM2",	0x0868, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM3",	0x086c, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM4",	0x0870, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM5",	0x0874, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM6",	0x0878, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM7",	0x087c, true,  0xffffffffU, 0x00000000U },
	{ "CPU_INFORM8",	0x0880, false, 0, 0 },
	{ "CL0_CPU0_STATUS",	0x1004, false, 0, 0 },
	{ "CL0_CPU0_INT_EN",	0x1044, true,  BIT(3), 0 },
	{ "CL0_CPU1_STATUS",	0x1084, false, 0, 0 },
	{ "CL0_CPU2_STATUS",	0x1104, false, 0, 0 },
	{ "CL0_CPU3_STATUS",	0x1184, false, 0, 0 },
	{ "CL1_CPU0_STATUS",	0x1304, false, 0, 0 },
	{ "CL1_CPU1_STATUS",	0x1384, false, 0, 0 },
	{ "CL1_CPU2_STATUS",	0x1404, false, 0, 0 },
	{ "CL1_CPU3_STATUS",	0x1484, false, 0, 0 },
	{ "CL1_NONCPU_STATUS",	0x1504, false, 0, 0 },
	{ "CL2_CPU0_STATUS",	0x1604, false, 0, 0 },
	{ "CL2_NONCPU_STATUS",	0x1704, false, 0, 0 },
	{ "TOP_OUT",		0x3920, false, 0, 0 },
	{ "WAKEUP_INT_EN",	0x3944, true,  0xffffffffU, 0x00000000U },
	{ "WAKEUP_STAT",	0x3950, false, 0, 0 },
	{ "WAKEUP2_INT_EN",	0x3964, true,  0xffffffffU, 0x00000000U },
	{ "WAKEUP2_STAT",	0x3970, false, 0, 0 },
	{ "SYSTEM_CTRL",	0x3a10, false, 0, 0 },
	{ "EINT_WAKEUP_MASK",	0x3a80, false, 0, 0 },
	{ "EINT_WAKEUP_MASK2",	0x3a84, false, 0, 0 },
	{ "EINT_WAKEUP_MASK3",	0x3a88, false, 0, 0 },
	{ "EXT_REG_MIF_DUR",	0x3cb0, true,  0xffffffffU, 0x00000244U },
	{ "EXT_REG_TOP_DUR",	0x3cb4, true,  0xffffffffU, 0x000000a0U },
	{ "EXT_REG_CPUCL2_DUR",	0x3cb8, true,  0xffffffffU, 0x000000a0U },
	{ "EXT_REG_CPUCL1_DUR",	0x3cbc, true,  0xffffffffU, 0x000000a0U },
	{ "EXT_REG_G3D_DUR",	0x3cc0, true,  0xffffffffU, 0x000000beU },
	{ "EXT_REG_TPU_DUR",	0x3cc4, true,  0xffffffffU, 0x000000a0U },
	{ "TCXO_DURATION",	0x3cc8, true,  0x000fffffU, 0x0000066cU },
	{ "PHY_CTRL_USB20",	0x3eb0, false, 0, 0 },
	{ "PHY_CTRL_CSIS",	0x3ebc, false, 0, 0 },
	{ "PHY_CTRL_UFS",	0x3ec0, false, 0, 0 },
	{ "PHY_CTRL_PCIE0",	0x3ec4, false, 0, 0 },
	{ "PHY_CTRL_PCIE1",	0x3ec8, false, 0, 0 },
};

static const struct named_reg pmu_pd_status_regs[] = {
	{ "G3D",		0x1a84, false, 0, 0 },
	{ "EMBEDDED_G3D",	0x1c84, false, 0, 0 },
	{ "DPUB",		0x1d04, false, 0, 0 },
	{ "DPUF0",		0x1d84, false, 0, 0 },
	{ "DPUF1",		0x1e04, false, 0, 0 },
	{ "G2D",		0x1e84, false, 0, 0 },
	{ "GDC",		0x1f04, false, 0, 0 },
	{ "GSE",		0x1f84, false, 0, 0 },
	{ "MCSC",		0x2004, false, 0, 0 },
	{ "MFC",		0x2084, false, 0, 0 },
	{ "RGBP",		0x2104, false, 0, 0 },
	{ "TNR",		0x2184, false, 0, 0 },
	{ "YUVP",		0x2204, false, 0, 0 },
	{ "AOC",		0x2284, false, 0, 0 },
	{ "AUR",		0x2304, false, 0, 0 },
	{ "BW",			0x2384, false, 0, 0 },
	{ "EH",			0x2404, false, 0, 0 },
	{ "ISPFE",		0x2484, false, 0, 0 },
	{ "TPU",		0x2504, false, 0, 0 },
	{ "NOCL0",		0x2804, false, 0, 0 },
	{ "NOCL1A",		0x2884, false, 0, 0 },
	{ "NOCL1B",		0x2904, false, 0, 0 },
	{ "NOCL2AA",		0x2984, false, 0, 0 },
	{ "NOCL2AB",		0x2a04, false, 0, 0 },
	{ "HSI0",		0x2a84, false, 0, 0 },
	{ "HSI1",		0x2b04, false, 0, 0 },
};

static const struct named_reg pmu_intr_gen_regs[] = {
	{ "GRP1_INTR_BID_UPEND",	0x0108, false, 0, 0 },
	{ "GRP2_INTR_BID_ENABLE",	0x0200, true,  BIT(0), 0 },
	{ "GRP2_INTR_BID_UPEND",	0x0208, false, 0, 0 },
	{ "GRP4_INTR_BID_UPEND",	0x0408, false, 0, 0 },
	{ "GRP27_INTR_BID_UPEND",	0x1b08, false, 0, 0 },
	{ "GRP31_INTR_BID_UPEND",	0x1f08, false, 0, 0 },
};

struct cmu_check_reg {
	const char *name;
	u32 base_pa;
	u32 off;
	u32 mask;
	u32 expected;
	u32 pmu_status_off; /* 0 = always-on */
};

static const struct cmu_check_reg cmu_lpm_checks[] = {
	{ "CMU_HCHGEN_CLKMUX",		0x26040000, 0x0850, 0x1, 0x1, 0 },
	{ "CPUCL0_SHORTSTOP",		0x29c00000, 0x0820, 0x1, 0x1, 0 },
	{ "CPUCL0_CLKDIVSTEP",		0x29c00000, 0x0830, 0xffffffffU, 0x00210047U, 0 },
	{ "CPUCL0_HCHGEN_CLKMUX_CPU",	0x29c00000, 0x085c, 0x7f, 0x21, 0 },
	{ "CPUCL1_SHORTSTOP",		0x29d00000, 0x0820, 0x1, 0x1, 0x1504 },
	{ "CPUCL2_SHORTSTOP",		0x29d80000, 0x0820, 0x1, 0x1, 0x1704 },
	{ "MIF0_SHORTSTOP",		0x27c00000, 0x0820, 0x1, 0x1, 0 },
	{ "MIF0_PwrMgmtMode2",		0x27c40000, 0xf240, BIT(31), 0, 0 },
	{ "MIF1_PwrMgmtMode2",		0x27d40000, 0xf240, BIT(31), 0, 0 },
	{ "MIF2_PwrMgmtMode2",		0x27e40000, 0xf240, BIT(31), 0, 0 },
	{ "MIF3_PwrMgmtMode2",		0x27f40000, 0xf240, BIT(31), 0, 0 },
	{ "SYSREG_APM_DRCG_EN",		0x15420000, 0x0104, 0xffffffffU, 0xffffffffU, 0 },
	{ "SYSREG_MISC_DRCG_EN",	0x10030000, 0x0104, 0xffffffffU, 0xffffffffU, 0 },
	{ "SYSREG_PERIC0_DRCG_EN",	0x10820000, 0x0104, 0xffffffffU, 0xffffffffU, 0 },
	{ "SYSREG_PERIC1_DRCG_EN",	0x10c20000, 0x0104, 0xffffffffU, 0xffffffffU, 0 },
	{ "SYSREG_HSI2_DRCG_EN",	0x13020000, 0x0104, 0xffffffffU, 0xffffffffU, 0 },
	{ "SYSREG_CPUCL0_DRCG_EN",	0x29c20000, 0x0104, 0xffffffffU, 0xffffffffU, 0 },
	{ "SYSREG_NOCL0_DRCG_EN",	0x26020000, 0x0104, 0xffffffffU, 0xffffffffU, 0x2804 },
	{ "SYSREG_G3D_DRCG_EN",		0x1ee20000, 0x0104, 0xffffffffU, 0xffffffffU, 0x1a84 },
};

/* Verified zumapro EINT wake bit map from Google's GPL pinctrl-gs.c:415-456 */
struct eint_bank_map {
	const char *name;
	u8 start_bit;
	u8 nr_pins;
};

static const struct eint_bank_map zumapro_eint_map[] = {
	{ "gpa0",  0,  4 },
	{ "gpa1",  4,  6 },
	{ "gpa2",  10, 4 },
	{ "gpa3",  14, 4 },
	{ "gpa4",  18, 2 }, /* gpa4-0 Power, gpa4-1 VolDown */
	{ "gpa6",  20, 6 }, /* gpa6-2 VolUp */
	{ "gpa7",  26, 8 }, /* gpa7-5 NFC, gpa7-6 FP */
	{ "gpa8",  34, 4 }, /* gpa8-3 TCPCI */
	{ "gpa9",  38, 7 },
	{ "gpa10", 45, 5 },
	{ "gpa5",  50, 8 }, /* FAR_ALIVE: gpa5-1 cp2ap_wakeup, gpa5-6 bt_host_wake */
};

struct probe_state {
	void __iomem *pmu_va;
	void __iomem *intr_gen_va;
	void __iomem *sram_va;
	void __iomem *flexpmu_va;
	u32 flexpmu_off;
	u32 flexpmu_size;
	struct dentry *dbg_dir;
};

static struct probe_state g_state;

static bool sram_range_ok(u32 off, u32 len)
{
	if (off >= ZUMA_APM_SRAM_SIZE)
		return false;
	return len <= (ZUMA_APM_SRAM_SIZE - off);
}

static void find_flexpmu_dbg(struct probe_state *st, struct seq_file *m)
{
	struct acpm_fw_hdr hdr;
	u32 i;

	st->flexpmu_va = NULL;
	st->flexpmu_off = 0;
	st->flexpmu_size = 0;

	if (!st->sram_va)
		return;

	memcpy_fromio(&hdr, st->sram_va + ZUMA_ACPM_INITDATA_OFF, sizeof(hdr));
	if (m)
		seq_printf(m, "ACPM SRAM initdata@0x%x: plugins=0x%x num_plugins=%u num_ipc=%u\n",
			   ZUMA_ACPM_INITDATA_OFF, hdr.plugins, hdr.num_plugins,
			   hdr.num_ipc_channels);
	else
		pr_info("ACPM SRAM initdata@0x%x: plugins=0x%x num_plugins=%u num_ipc=%u\n",
			ZUMA_ACPM_INITDATA_OFF, hdr.plugins, hdr.num_plugins,
			hdr.num_ipc_channels);

	if (hdr.num_plugins == 0 || hdr.num_plugins > 64)
		return;
	if (!sram_range_ok(hdr.plugins, hdr.num_plugins * sizeof(struct acpm_plugin_sram)))
		return;

	for (i = 0; i < hdr.num_plugins; i++) {
		struct acpm_plugin_sram pl;
		struct acpm_plugin_ops_sram pops;
		u32 next, guard_cnt = 0;

		memcpy_fromio(&pl, st->sram_va + hdr.plugins + i * sizeof(pl), sizeof(pl));
		if (!pl.plugin_ops || !sram_range_ok(pl.plugin_ops, sizeof(pops)))
			continue;

		memcpy_fromio(&pops, st->sram_va + pl.plugin_ops, sizeof(pops));
		if (pops.build_version[47] != '\0' || pops.major < 1)
			continue;

		next = pops.buffers;
		while (next && guard_cnt++ < 32) {
			struct acpm_plugin_buf_sram buf;
			char bname[13];

			if (!sram_range_ok(next, sizeof(buf)))
				break;
			memcpy_fromio(&buf, st->sram_va + next, sizeof(buf));
			memcpy(bname, buf.name, 12);
			bname[12] = '\0';

			if (m)
				seq_printf(m, "  plugin[%u] buf %-12s @ SRAM+0x%05x size=%u\n",
					   i, bname, buf.address, buf.size);

			if (!strcmp(bname, "FLEXPMU_DBG") &&
			    sram_range_ok(buf.address, buf.size) &&
			    buf.size >= (FLEXPMU_DID_MIF_SICD + 1) * FLEXPMU_DATA_LINE) {
				st->flexpmu_va = st->sram_va + buf.address;
				st->flexpmu_off = buf.address;
				st->flexpmu_size = buf.size;
			}
			next = buf.next;
		}
	}
}

static void decode_eint_unmasked(struct seq_file *m, const u32 mask[3])
{
	unsigned int i, pin;
	bool any = false;

	seq_puts(m, "  Unmasked (enabled=0) EINT wake pins:");
	for (i = 0; i < ARRAY_SIZE(zumapro_eint_map); i++) {
		for (pin = 0; pin < zumapro_eint_map[i].nr_pins; pin++) {
			u32 bit = zumapro_eint_map[i].start_bit + pin;
			u32 word = bit / 32;
			u32 shift = bit % 32;

			if (word < 3 && !(mask[word] & BIT(shift))) {
				seq_printf(m, " %s-%u(b%u)",
					   zumapro_eint_map[i].name, pin, bit);
				any = true;
			}
		}
	}
	if (!any)
		seq_puts(m, " (none; all bits masked=1)");
	seq_puts(m, "\n");
}

static void dump_regmap_allowlist_check(struct seq_file *m)
{
	static const struct {
		const char *name;
		u32 off;
	} probes[] = {
		{ "PMU_INFORM0",	0x0800 },
		{ "CPU_INFORM0",	0x0860 },
		{ "CL0_CPU0_INT_EN",	0x1044 },
		{ "CL1_NONCPU_STATUS",	0x1504 },
		{ "TOP_OUT",		0x3920 },
		{ "WAKEUP_INT_EN",	0x3944 },
		{ "WAKEUP_STAT",	0x3950 },
		{ "WAKEUP2_INT_EN",	0x3964 },
		{ "SYSTEM_CTRL",	0x3a10 },
		{ "EINT_WAKEUP_MASK",	0x3a80 },
		{ "EXT_REG_MIF_DUR",	0x3cb0 },
	};
	struct regmap *pmureg;
	unsigned int i;

	seq_puts(m, "\n=== 1. Mainline exynos_get_pmu_regmap() allow-list check ===\n");
	pmureg = exynos_get_pmu_regmap();
	if (IS_ERR(pmureg)) {
		seq_printf(m, "exynos_get_pmu_regmap() failed: %ld\n", PTR_ERR(pmureg));
		return;
	}
	for (i = 0; i < ARRAY_SIZE(probes); i++) {
		unsigned int val = 0;
		int ret = regmap_read(pmureg, probes[i].off, &val);

		if (ret)
			seq_printf(m, "  %-20s (0x%04x): BLOCKED (%d) -> needs Patch 0001\n",
				   probes[i].name, probes[i].off, ret);
		else
			seq_printf(m, "  %-20s (0x%04x): OK (val=0x%08x)\n",
				   probes[i].name, probes[i].off, val);
	}
}

static int probe_report_show(struct seq_file *m, void *v)
{
	struct probe_state *st = &g_state;
	unsigned int i;
	u32 eint_mask[3];

	seq_puts(m, "zumapro SYS_SLEEP Stage 0 read-only hardware probe\n");
	seq_puts(m, "No registers were written by this module.\n");

	dump_regmap_allowlist_check(m);

	seq_puts(m, "\n=== 2. PMU_ALIVE (0x15460000) core & wakeup registers ===\n");
	for (i = 0; i < ARRAY_SIZE(pmu_core_regs); i++) {
		u32 val = readl(st->pmu_va + pmu_core_regs[i].off);

		if (pmu_core_regs[i].check_expected) {
			bool ok = (val & pmu_core_regs[i].mask) ==
				  (pmu_core_regs[i].expected & pmu_core_regs[i].mask);
			seq_printf(m, "  %-20s +0x%04x = 0x%08x  [expected 0x%08x & 0x%08x -> %s]\n",
				   pmu_core_regs[i].name, pmu_core_regs[i].off, val,
				   pmu_core_regs[i].expected, pmu_core_regs[i].mask,
				   ok ? "MATCH" : "DIFF");
		} else {
			seq_printf(m, "  %-20s +0x%04x = 0x%08x\n",
				   pmu_core_regs[i].name, pmu_core_regs[i].off, val);
		}
	}

	eint_mask[0] = readl(st->pmu_va + 0x3a80);
	eint_mask[1] = readl(st->pmu_va + 0x3a84);
	eint_mask[2] = readl(st->pmu_va + 0x3a88);
	decode_eint_unmasked(m, eint_mask);

	seq_puts(m, "\n=== 3. PMU power-domain STATUS (bit 0: 1=ON, 0=OFF) ===\n");
	for (i = 0; i < ARRAY_SIZE(pmu_pd_status_regs); i++) {
		u32 val = readl(st->pmu_va + pmu_pd_status_regs[i].off);

		seq_printf(m, "  %-14s +0x%04x = 0x%08x (%s)\n",
			   pmu_pd_status_regs[i].name, pmu_pd_status_regs[i].off,
			   val, (val & BIT(0)) ? "ON" : "OFF");
	}

	if (st->intr_gen_va) {
		seq_puts(m, "\n=== 4. PMU_INTR_GEN (0x15470000) ===\n");
		for (i = 0; i < ARRAY_SIZE(pmu_intr_gen_regs); i++) {
			u32 val = readl(st->intr_gen_va + pmu_intr_gen_regs[i].off);

			seq_printf(m, "  %-22s +0x%04x = 0x%08x\n",
				   pmu_intr_gen_regs[i].name,
				   pmu_intr_gen_regs[i].off, val);
		}
	}

	if (st->sram_va) {
		seq_puts(m, "\n=== 5. ACPM SRAM & FLEXPMU_DBG counters ===\n");
		find_flexpmu_dbg(st, m);
		if (st->flexpmu_va) {
			u32 sw_hi = readl(st->flexpmu_va + FLEXPMU_DATA_LINE * FLEXPMU_DID_SW_FLAG + FLEXPMU_DATA_IDX + 4);
			u32 mif_alw = readl(st->flexpmu_va + FLEXPMU_DATA_LINE * FLEXPMU_DID_MIF_ALW_ON + FLEXPMU_DATA_IDX + 4);
			u32 ap_early = readl(st->flexpmu_va + FLEXPMU_DATA_LINE * FLEXPMU_DID_AP_SLEEP + FLEXPMU_DATA_IDX);
			u32 ap_sleep = readl(st->flexpmu_va + FLEXPMU_DATA_LINE * FLEXPMU_DID_AP_SLEEP + FLEXPMU_DATA_IDX + 4);
			u32 mif_sleep = readl(st->flexpmu_va + FLEXPMU_DATA_LINE * FLEXPMU_DID_MIF_SLEEP + FLEXPMU_DATA_IDX + 4);
			u32 ap_sicd = readl(st->flexpmu_va + FLEXPMU_DATA_LINE * FLEXPMU_DID_AP_SICD + FLEXPMU_DATA_IDX + 4);
			u32 mif_sicd = readl(st->flexpmu_va + FLEXPMU_DATA_LINE * FLEXPMU_DID_MIF_SICD + FLEXPMU_DATA_IDX + 4);

			seq_printf(m, "  FLEXPMU_DBG found at SRAM+0x%05x (size=%u)\n",
				   st->flexpmu_off, st->flexpmu_size);
			seq_printf(m, "  [SLEEP] early_wakeup=%u apsocdn_cnt=%u mifdn_cnt=%u\n",
				   ap_early, ap_sleep, mif_sleep);
			seq_printf(m, "  [SICD]  apsocdn_cnt=%u mifdn_cnt=%u\n",
				   ap_sicd, mif_sicd);
			seq_printf(m, "  [SW]    mif_always_on=%u mif_req_master=0x%02x (raw=0x%08x)\n",
				   mif_alw, (sw_hi >> 16) & 0xff, sw_hi);
		} else {
			seq_puts(m, "  FLEXPMU_DBG buffer NOT found in ACPM SRAM!\n");
		}
	}

	if (probe_cmu) {
		seq_puts(m, "\n=== 6. CMU / MIF / SYSREG lpm_init comparison (read-only) ===\n");
		for (i = 0; i < ARRAY_SIZE(cmu_lpm_checks); i++) {
			const struct cmu_check_reg *c = &cmu_lpm_checks[i];
			void __iomem *va;
			u32 val;
			bool ok;

			if (c->pmu_status_off) {
				u32 st_val = readl(st->pmu_va + c->pmu_status_off);

				if (!(st_val & BIT(0))) {
					seq_printf(m, "  %-24s 0x%08x+0x%04x: SKIPPED (PD 0x%04x OFF)\n",
						   c->name, c->base_pa, c->off, c->pmu_status_off);
					continue;
				}
			}

			va = ioremap(c->base_pa + (c->off & PAGE_MASK), PAGE_SIZE);
			if (!va) {
				seq_printf(m, "  %-24s ioremap failed\n", c->name);
				continue;
			}
			val = readl(va + (c->off & ~PAGE_MASK));
			iounmap(va);

			ok = (val & c->mask) == (c->expected & c->mask);
			seq_printf(m, "  %-24s 0x%08x+0x%04x = 0x%08x [exp 0x%08x & 0x%08x -> %s]\n",
				   c->name, c->base_pa, c->off, val,
				   c->expected, c->mask, ok ? "MATCH" : "DIFF");
		}
	} else {
		seq_puts(m, "\n=== 6. CMU/MIF/SYSREG check skipped (pass probe_cmu=1 to enable) ===\n");
	}

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(probe_report);

static int __init zumapro_sleep_probe_init(void)
{
	struct probe_state *st = &g_state;
	u32 inform0, wake_en0, wake_en1, eint0, eint1, eint2;

	st->pmu_va = ioremap(ZUMA_PMU_BASE, ZUMA_PMU_SIZE);
	if (!st->pmu_va)
		return -ENOMEM;

	if (probe_intr_gen) {
		st->intr_gen_va = ioremap(ZUMA_PMU_INTR_GEN_BASE, ZUMA_PMU_INTR_GEN_SIZE);
		if (!st->intr_gen_va)
			pr_warn("failed to map PMU_INTR_GEN 0x%lx\n", ZUMA_PMU_INTR_GEN_BASE);
	}

	if (probe_acpm) {
		st->sram_va = ioremap(ZUMA_APM_SRAM_BASE, ZUMA_APM_SRAM_SIZE);
		if (!st->sram_va)
			pr_warn("failed to map APM SRAM 0x%lx\n", ZUMA_APM_SRAM_BASE);
		else
			find_flexpmu_dbg(st, NULL);
	}

	inform0 = readl(st->pmu_va + 0x0800);
	wake_en0 = readl(st->pmu_va + 0x3944);
	wake_en1 = readl(st->pmu_va + 0x3964);
	eint0 = readl(st->pmu_va + 0x3a80);
	eint1 = readl(st->pmu_va + 0x3a84);
	eint2 = readl(st->pmu_va + 0x3a88);

	pr_info("loaded (READ-ONLY): INFORM0=0x%x WAKEUP_INT_EN=0x%08x/0x%08x EINT_MASK=0x%08x/0x%08x/0x%08x FLEXPMU_DBG=%s\n",
		inform0, wake_en0, wake_en1, eint0, eint1, eint2,
		st->flexpmu_va ? "FOUND" : "NOT_FOUND");

	st->dbg_dir = debugfs_create_dir("zumapro-sys-sleep-probe", NULL);
	if (!IS_ERR_OR_NULL(st->dbg_dir))
		debugfs_create_file("report", 0444, st->dbg_dir, NULL, &probe_report_fops);

	return 0;
}

static void __exit zumapro_sleep_probe_exit(void)
{
	struct probe_state *st = &g_state;

	debugfs_remove_recursive(st->dbg_dir);
	if (st->sram_va)
		iounmap(st->sram_va);
	if (st->intr_gen_va)
		iounmap(st->intr_gen_va);
	if (st->pmu_va)
		iounmap(st->pmu_va);

	pr_info("unloaded\n");
}

module_init(zumapro_sleep_probe_init);
module_exit(zumapro_sleep_probe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only SYS_SLEEP hardware probe for Pixel 10a (zumapro)");
MODULE_AUTHOR("LinuxOnPixel deep-sleep project");
