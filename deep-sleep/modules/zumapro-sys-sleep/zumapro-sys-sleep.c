// SPDX-License-Identifier: GPL-2.0-only
/*
 * zumapro-sys-sleep.c - Table-driven SYS_SLEEP (deep) syscore + PMUCAL engine
 * for Google Pixel 10a (stallion / Tensor G4 / zumapro).
 *
 * Purpose (Stages 3A/3B of deep-sleep/REPORT.md + TASK-3/4/5):
 *   Implements the AP-side SYS_SLEEP entry/exit sequence required around
 *   mainline PSCI SYSTEM_SUSPEND (SMC 0xC400000E):
 *     1. Built-in CPU hotplug C2/CPD/C1 hints (cpu_inform_hotplug=1, active
 *        when enable=1): writes CPU_INFORM(cpu) = C2 (1) on core offline and
 *        CPD (2) on the last online core of clusters 1 (CPU 4-6) and 2 (CPU 7),
 *        and C1 (0) on online — matching Google's cpuhp_cpupm_offline() so APM
 *        powers down clusters 1 & 2 instead of aborting with ErrClOn.
 *     2. One-way power-down of unused power domains (param pd_off, default
 *        "ispfe,mfc,rgbp", plus debugfs writeable "pd_off"): executes Google's
 *        3-step flexpmu_cal_local_zuma.h sequence (CMU+0x800 &= ~BIT(24),
 *        PMU <PD>_CONFIGURATION bit 0 = 0, poll <PD>_STATUS bit 0 == 0) ONLY
 *        after verifying no platform driver is bound in the block's MMIO range.
 *        Requires Patch 0006 (PMU CONFIGURATION allow-list).
 *     3. Wakeup mask programming (WAKEUP_INT_EN 0x3944, WAKEUP2_INT_EN 0x3964,
 *        optional EINT_WAKEUP_MASK 0x3a80..0x3a84 override; 0x3a88 is RO).
 *     4. CPU_INFORM(cpu) = cpu_inform_val (default CPU_INFORM_SLEEP = 4) via
 *        mainline exynos-pmu SMC regmap.
 *     5. Save/restore of 336 CMU/DIV/MUX/QCH/SHORTSTOP/CLKDIVSTEP registers
 *        from Google's flexpmu_cal_system_zuma.h (skipping 223 diagnostic reads).
 *     6. enter_sleep (3 ops), exit_sleep (28 ops), early_sleep (9 ops).
 *     7. FLEXPMU_DBG counter readout from APM SRAM (0x15700000 + 0xa000),
 *        pre-PSCI cluster/PD/NOCL2AA_STATES logging, and deferred TOP_OUT pad
 *        retention release in resume_early after samsung_pinctrl_resume().
 *     8. Reset-surviving diagnostic telemetry:
 *        - Dual-channel progress breadcrumbs inside ramoops@fd3ff000:
 *          (a) pr_notice("trace: ...") checkpoints into console-ramoops-0
 *              (proven on hardware to survive WDT reset when console_suspend=N).
 *          (b) Structured binary record in ramoops_tail (0xfd7fe000 + 0x800,
 *              mapped via ioremap_wc).
 *        - Opt-in Cluster-0 hardware watchdog guard (watchdog_cl0 @ 0x10060000,
 *          param wdt_timeout=1..80 s, default 0=off).
 *
 * Safety defaults (mandatory):
 *   - enable=0 (default): blocks PM_SUSPEND_MEM (-EPERM); inert during s2idle
 *     and leaves CPU hotplug hints inactive.
 *   - dry_run=1 (default): runs save_sleep read-only and aborts (-ECANCELED)
 *     before touching PMU enter registers or calling PSCI SYSTEM_SUSPEND.
 *   - wdt_timeout=0 (default): watchdog guard disabled unless explicitly armed.
 *   - pd_off="ispfe,mfc,rgbp" (default): refuses any PD with a bound platform
 *     driver in its MMIO window; pass pd_off=none for strictly read-only load.
 *
 * Derived from Google's GPL-2.0-only kernel sources (android-gs-tegu-6.1-android16)
 * and mainline Linux drivers/watchdog/s3c2410_wdt.c:
 *   - drivers/soc/google/exynos-pm.c
 *   - drivers/soc/google/exynos-cpupm.c (cpuhp_cpupm_offline)
 *   - drivers/soc/google/cal-if/pmucal_system.c
 *   - drivers/soc/google/cal-if/pmucal_rae.c
 *   - drivers/soc/google/cal-if/pmucal_powermode.c
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_local_zuma.h
 *   - drivers/soc/google/cal-if/zuma/flexpmu_cal_define_zuma.h
 *   - drivers/soc/google/acpm/acpm_flexpmu_dbg.c
 *   - drivers/soc/google/acpm/fw_header/{framework.h,common.h}
 *   - drivers/watchdog/s3c2410_wdt.c (drv_data_zuma_cl0)
 *
 * Verification status:
 *   Compile-checked against out-stallion (7.3.0-rc6-omamobile-push1-pocket)
 *   with LLVM=1 W=1. Stage 3A (336/336), WDT preservation of console-ramoops-0,
 *   and standalone CPD logic verified on phone; integrated CPD + pd_off +
 *   NOCL2AA diagnostics compile-checked only, pending phone test.
 */

#define pr_fmt(fmt) "zumapro-sys-sleep: " fmt

#include <linux/bitops.h>
#include <linux/cpuhotplug.h>
#include <linux/cpumask.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/soc/samsung/exynos-pmu.h>
#include <linux/string.h>
#include <linux/suspend.h>
#include <linux/syscore_ops.h>
#include <linux/uaccess.h>

#include "zumapro-sys-sleep-tables.h"

#define ZUMA_PMU_BASE_PA		0x15460000U
#define ZUMA_PMU_CPU_INFORM(c)		(0x0860U + ((c) * 4U))
#define ZUMA_PMU_CL0_CPU0_INTEN		0x1044U
#define ZUMA_PMU_CL0_NONCPU_OUT		0x1220U
#define ZUMA_PMU_CL0_NONCPU_INTEN	0x1244U
#define ZUMA_PMU_CL1_NONCPU_STATUS	0x1504U
#define ZUMA_PMU_CL2_NONCPU_STATUS	0x1704U
#define ZUMA_PMU_NOCL2AA_STATUS		0x2984U
#define ZUMA_PMU_NOCL2AA_STATES		0x2988U
#define ZUMA_PMU_NOCL2AA_PMLINK0	0x29a0U
#define ZUMA_PMU_NOCL2AA_PMLINK1	0x29a4U
#define ZUMA_PMU_TOP_OUT		0x3920U
#define ZUMA_PMU_WAKEUP_INT_EN		0x3944U
#define ZUMA_PMU_WAKEUP_STAT		0x3950U
#define ZUMA_PMU_WAKEUP2_INT_EN		0x3964U
#define ZUMA_PMU_WAKEUP2_STAT		0x3970U
#define ZUMA_PMU_SYSTEM_CTRL		0x3a10U
#define ZUMA_PMU_EINT_MASK0		0x3a80U
#define ZUMA_PMU_EINT_MASK1		0x3a84U
#define ZUMA_PMU_EINT_MASK2		0x3a88U

/* flexpmu_cal_define_zuma.h */
#define ZUMA_CPU_INFORM_CLEAR		0U	/* C1 */
#define ZUMA_CPU_INFORM_C2		1U
#define ZUMA_CPU_INFORM_CPD		2U
#define ZUMA_CPU_INFORM_SLEEP		4U

#define ZUMA_CMU_CTRL_OPT_OFF		0x0800U
#define ZUMA_CMU_CTRL_OPT_EN_BIT	BIT(24)
#define ZUMA_PD_OFF_TIMEOUT_MS		100U

/* Cluster-0 hardware watchdog (zumapro.dtsi:633, s3c2410_wdt.c drv_data_zuma_cl0) */
#define ZUMA_WDT_CL0_PA			0x10060000UL
#define ZUMA_WDT_CL0_SIZE		0x100UL
#define ZUMA_WDT_WTCON			0x00U
#define ZUMA_WDT_WTDAT			0x04U
#define ZUMA_WDT_WTCNT			0x08U
#define ZUMA_WDT_WTCLRINT		0x0cU
#define ZUMA_WDT_WTCON_RSTEN		BIT(0)
#define ZUMA_WDT_WTCON_DIV128		(3U << 3)
#define ZUMA_WDT_WTCON_ENABLE		BIT(5)
#define ZUMA_WDT_WTCON_PRESCALE_MAX	(0xffU << 8)
#define ZUMA_WDT_WTCON_DBGACK_MASK	BIT(16)
/* oscclk = 24,576,000 Hz; / (255 + 1) / 128 = 750 Hz; 16-bit max = 87.38 s */
#define ZUMA_WDT_TICKS_PER_SEC		750U
#define ZUMA_WDT_MAX_SECS		80U
#define ZUMA_WDT_PMU_CNT_EN_BIT		BIT(4)	/* 0x1220 bit 4 */
#define ZUMA_WDT_PMU_RESET_UNMASK_BIT	BIT(2)	/* 0x1244 bit 2 (inverted mask) */

/*
 * Tail 4 KiB of stock ramoops@fd3ff000 (0xfd3ff000..0xfd7fefff, 4 MiB =
 * 2 MiB console + 2 MiB pmsg). persistent_ram_zap() only resets the 12-byte
 * header at 0xfd5ff000 and never clears 0xfd7fe000. Mapped via ioremap_wc()
 * to match ramoops MEM_TYPE_WCOMBINE (Normal-NC) without ARM64 attribute alias.
 */
#define ZUMA_TRACE_PA			0xfd7fe000UL
#define ZUMA_TRACE_SIZE			0x1000UL
#define ZUMA_TRACE_OFF			0x800U
#define ZSS_TRACE_MAGIC			0x5a535332U	/* "ZSS2" */
#define ZSS_TRACE_VER			2U
#define ZSS_TRACE_RING_SZ		16U

#define ZSS_TFLAG_WDT_ARMED		BIT(0)
#define ZSS_TFLAG_EARLY_WAKE		BIT(1)
#define ZSS_TFLAG_SKIP_ENTER		BIT(2)
#define ZSS_TFLAG_SKIP_SAVE		BIT(3)
#define ZSS_TFLAG_LPM_INIT		BIT(4)
#define ZSS_TFLAG_SKIP_WAKE		BIT(5)
#define ZSS_TFLAG_CL1_ON		BIT(8)
#define ZSS_TFLAG_CL2_ON		BIT(9)

/* APM SRAM + FLEXPMU_DBG offsets */
#define ZUMA_APM_SRAM_BASE		0x15700000UL
#define ZUMA_APM_SRAM_SIZE		0x58000UL
#define ZUMA_ACPM_INITDATA_OFF		0xa000U

#define FLEXPMU_DATA_LINE		16U
#define FLEXPMU_DATA_IDX		8U
#define FLEXPMU_DID_SEQ_STATUS		1U
#define FLEXPMU_DID_CUR_SEQ0		2U
#define FLEXPMU_DID_CUR_SEQ1		3U
#define FLEXPMU_DID_SW_FLAG		10U
#define FLEXPMU_DID_MIF_ALWAYS_ON	21U
#define FLEXPMU_DID_AP_SLEEP		22U
#define FLEXPMU_DID_MIF_SLEEP		23U

/*
 * Controllable unused power domains (verified from flexpmu_cal_local_zuma.h).
 * Critical/active domains (DPUB, DPUF0/1, G3D*, AOC, HSI*, NOCL*, MISC, PERIC,
 * CPUCL*, MIF) are intentionally absent and must never be powered off here.
 */
struct zss_pd_desc {
	const char *name;
	u32 cfg_off;
	u32 stat_off;
	u32 cmu_pa;
	resource_size_t mmio_start;
	resource_size_t mmio_end;
};

static const struct zss_pd_desc zss_pd_table[] = {
	/* Group 1: NOCL2AA multimedia/ISP clients */
	{ "ispfe", 0x2480U, 0x2484U, 0x1c000000U, 0x1c000000ULL, 0x1c3fffffULL },
	{ "mfc",   0x2080U, 0x2084U, 0x1a400000U, 0x1a400000ULL, 0x1a5fffffULL },
	{ "rgbp",  0x2100U, 0x2104U, 0x1c400000U, 0x1c400000ULL, 0x1c7fffffULL },
	/* Group 2: other unused multimedia/compute blocks */
	{ "g2d",   0x1e80U, 0x1e84U, 0x1a800000U, 0x1a800000ULL, 0x1a9fffffULL },
	{ "gdc",   0x1f00U, 0x1f04U, 0x1d400000U, 0x1d400000ULL, 0x1d7fffffULL },
	{ "gse",   0x1f80U, 0x1f84U, 0x1d800000U, 0x1d800000ULL, 0x1dbfffffULL },
	{ "mcsc",  0x2000U, 0x2004U, 0x1d000000U, 0x1d000000ULL, 0x1d3fffffULL },
	{ "tnr",   0x2180U, 0x2184U, 0x1cc00000U, 0x1cc00000ULL, 0x1cffffffULL },
	{ "yuvp",  0x2200U, 0x2204U, 0x1c800000U, 0x1c800000ULL, 0x1cbfffffULL },
	{ "aur",   0x2300U, 0x2304U, 0x20a00000U, 0x20a00000ULL, 0x21ffffffULL },
	{ "bw",    0x2380U, 0x2384U, 0x1a600000U, 0x1a600000ULL, 0x1a7fffffULL },
	{ "eh",    0x2400U, 0x2404U, 0x16c00000U, 0x16c00000ULL, 0x16ffffffULL },
	{ "tpu",   0x2500U, 0x2504U, 0x1a300000U, 0x1a300000ULL, 0x1a3fffffULL },
};

/* Tensor G4 (zumapro) cluster map: CL0 = 0..3, CL1 = 4..6, CL2 = 7 */
static const u8 zss_cluster_of[8] = { 0, 0, 0, 0, 1, 1, 1, 2 };

enum zss_stage {
	ZSS_ST_NONE		= 0x00,
	ZSS_ST_SUSP_BEGIN	= 0x10,
	ZSS_ST_SUSP_SNAPSHOT	= 0x11,
	ZSS_ST_SUSP_SAVE_BEGIN	= 0x12,
	ZSS_ST_SUSP_SAVE_DONE	= 0x13,
	ZSS_ST_SUSP_MASKS_BEGIN	= 0x14,
	ZSS_ST_SUSP_MASKS_DONE	= 0x15,
	ZSS_ST_SUSP_CPU_INFORM	= 0x16,
	ZSS_ST_SUSP_ENTER_BEGIN	= 0x17,
	ZSS_ST_SUSP_ENTER_DONE	= 0x18,
	ZSS_ST_SUSP_WDT_ARMED	= 0x19,
	ZSS_ST_SUSP_HSI2_BEGIN	= 0x1a,
	ZSS_ST_SUSP_HSI2_DONE	= 0x1b,
	ZSS_ST_SUSP_TO_PSCI	= 0x1f,
	ZSS_ST_RES_ENTRY	= 0x20,
	ZSS_ST_RES_WDT_DISARMED	= 0x21,
	ZSS_ST_RES_FLEXPMU_READ	= 0x22,
	ZSS_ST_RES_EARLY_BEGIN	= 0x23,
	ZSS_ST_RES_EARLY_DONE	= 0x24,
	ZSS_ST_RES_EXIT_BEGIN	= 0x25,
	ZSS_ST_RES_EXIT_DONE	= 0x26,
	ZSS_ST_RES_RESTORE_BEGIN = 0x27,
	ZSS_ST_RES_RESTORE_DONE	= 0x28,
	ZSS_ST_RES_CPU_INFORM_CLR = 0x29,
	ZSS_ST_RES_WAKE_STAT	= 0x2a,
	ZSS_ST_RES_SYSCORE_DONE	= 0x2f,
	ZSS_ST_RES_EARLY_PM_BEGIN = 0x30,
	ZSS_ST_RES_PAD_REL_BEGIN = 0x31,
	ZSS_ST_RES_PAD_REL_DONE	= 0x32,
	ZSS_ST_COMPLETE		= 0x3f,
	ZSS_ST_ABORT_ERR	= 0xe0,
	ZSS_ST_ABORT_DRYRUN	= 0xe1,
	ZSS_ST_ABORT_BLOCKED	= 0xe2,
};

struct zss_trace_rec {
	u32 magic;
	u32 version;
	u32 seq_no;
	u32 stage;
	u32 substep;
	u32 last_err;
	u32 flags;
	u32 cpu_inform_req;
	u32 wdt_secs;
	u32 apdn_pre;
	u32 mifdn_pre;
	u32 early_pre;
	u32 mif_req_pre;
	u32 apdn_post;
	u32 mifdn_post;
	u32 early_post;
	u32 mif_req_post;
	u32 flex_seq_status;
	u32 flex_cur_seq0;
	u32 flex_cur_seq1;
	u32 wake_stat0;
	u32 wake_stat1;
	u32 wake_en0;
	u32 wake_en1;
	u32 eint_mask0;
	u32 eint_mask1;
	u32 ring_idx;
	u32 ring[ZSS_TRACE_RING_SZ];
};

/* Runtime safety knobs - SYS_SLEEP is strictly OFF by default */
static bool enable;
module_param(enable, bool, 0644);
MODULE_PARM_DESC(enable, "Allow SYS_SLEEP syscore path on mem/deep (default: false; refuses deep)");

static bool dry_run = true;
module_param(dry_run, bool, 0644);
MODULE_PARM_DESC(dry_run, "Run save_sleep read-only & abort before PSCI SYSTEM_SUSPEND (default: true)");

static bool cpu_inform_hotplug = true;
module_param(cpu_inform_hotplug, bool, 0644);
MODULE_PARM_DESC(cpu_inform_hotplug, "Write CPU_INFORM C2/CPD/C1 on CPU hotplug when enable=1 (default: true)");

static char *pd_off = "ispfe,mfc,rgbp";
module_param(pd_off, charp, 0444);
MODULE_PARM_DESC(pd_off, "Comma-separated unused PDs to power off at load (default: \"ispfe,mfc,rgbp\"; \"none\" to skip)");

static bool apply_lpm_init;
module_param(apply_lpm_init, bool, 0444);
MODULE_PARM_DESC(apply_lpm_init, "Apply guarded pmucal_lpm_init[] table once at module load (default: false)");

static bool defer_pad_release = true;
module_param(defer_pad_release, bool, 0644);
MODULE_PARM_DESC(defer_pad_release, "Release TOP_OUT pad retention in resume_early after pinctrl (default: true)");

static bool trace_console = true;
module_param(trace_console, bool, 0644);
MODULE_PARM_DESC(trace_console, "Log phase breadcrumbs via printk into console-ramoops-0 (default: true)");

static bool skip_save_restore;
module_param(skip_save_restore, bool, 0644);
MODULE_PARM_DESC(skip_save_restore, "Diagnostic only: skip CMU save/restore (default: false)");

static bool skip_enter_seq;
module_param(skip_enter_seq, bool, 0644);
MODULE_PARM_DESC(skip_enter_seq, "Diagnostic (Stage 3B-1b): skip enter_sleep/exit_sleep PMUCAL sequences (default: false)");

/*
 * HSI2 preparation right before PSCI (21.12.2026, from the BL31/APM reverse
 * engineering, private/firmware-re/REPORT.md part 3): APM's last PMLINK round
 * (command 0x30) waits for HSI2_IN bit 6 = 0. Stock leaves CMU_HSI2's gates in
 * hardware auto mode and isolates the Wi-Fi PCIe PHY (PMU 0x3EC8 bit0 = 0)
 * once its link is down; mainline does neither.
 *   bit 0: isolate PCIe1 PHY (PMU 0x3EC8), restored at resume
 *   bit 1: CMU_HSI2 gates to HW auto (clear GATE_MANUAL bit20, set HWACG bit28),
 *          restored at resume (or after an early return)
 * Always: refuse when UFS PHY is not isolated (PMU 0x3EC0 bit0 = 1).
 */
static unsigned int hsi2_prep = 3;
module_param(hsi2_prep, uint, 0644);
MODULE_PARM_DESC(hsi2_prep, "Before PSCI: bit0 isolate PCIe1 PHY 0x3EC8, bit1 CMU_HSI2 gates to HW auto, bit2 gates as stock Android before sleep (open, not manual, no HWACG; wins over bit1) (default 3)");

#define ZSS_PMU_RD_BASE		0x15462000UL	/* covers PMU 0x2000..0x3fff */
#define ZSS_PMU_RD_SIZE		0x2000
#define ZSS_HSI2_STATUS		0x2b84
#define ZSS_HSI2_STATES		0x2b88
#define ZSS_HSI2_OUT		0x2ba0
#define ZSS_HSI2_IN		0x2ba4
#define ZSS_PHY_CTRL_UFS	0x3ec0
#define ZSS_PHY_CTRL_PCIE1	0x3ec8
#define ZSS_CMU_HSI2_BASE	0x13000000UL
#define ZSS_CMU_HSI2_SIZE	0x4000
#define ZSS_GATE_MANUAL		BIT(20)
#define ZSS_GATE_HWACG		BIT(28)
#define ZSS_GATE_CG_VAL		BIT(21)
/* clk-zumapro.c hsi2_regs[]: the 22 CMU_HSI2 gate registers */
static const u16 zss_hsi2_gates[22] = {
	0x2008, 0x2060, 0x20cc, 0x20d0, 0x20e8, 0x210c, 0x2110, 0x2114,
	0x2094, 0x2088, 0x2090, 0x208c, 0x2098, 0x209c, 0x201c, 0x2000,
	0x2020, 0x20a4, 0x2038, 0x203c, 0x204c, 0x2050,
};

static bool skip_wake_masks;
module_param(skip_wake_masks, bool, 0644);
MODULE_PARM_DESC(skip_wake_masks, "Diagnostic only: skip WAKEUP_INT_EN programming (default: false; keep false so wake works)");

static unsigned int cpu_inform_val = ZUMA_CPU_INFORM_SLEEP;
module_param(cpu_inform_val, uint, 0644);
MODULE_PARM_DESC(cpu_inform_val, "Value written to CPU_INFORM(cpu) before PSCI (default: 4=SLEEP; 0=probe)");

static unsigned int wdt_timeout;
module_param(wdt_timeout, uint, 0644);
MODULE_PARM_DESC(wdt_timeout, "Arm Cluster-0 WDT before PSCI for warm-reset diagnostics (0=off, 1..80 sec)");

static unsigned int wakeup_int_en0 = 0x0001d0bfU;
module_param(wakeup_int_en0, uint, 0644);
MODULE_PARM_DESC(wakeup_int_en0, "PMU WAKEUP_INT_EN (0x3944) value (stock zumapro: 0x1d0bf)");

static unsigned int wakeup_int_en1 = 0x000401f0U;
module_param(wakeup_int_en1, uint, 0644);
MODULE_PARM_DESC(wakeup_int_en1, "PMU WAKEUP2_INT_EN (0x3964) value (stock 0x1f0 | VGPIO2PMU_EINT b18)");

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
	/* HSI2 preparation (hsi2_prep): PMU read window, CMU_HSI2, saved values */
	void __iomem *pmu_rd_va;
	void __iomem *cmu_hsi2_va;
	u32 hsi2_gate_saved[22];
	bool hsi2_gates_changed;
	u32 pcie1_iso_saved;
	bool pcie1_iso_changed;
	struct regmap *pmureg;
	bool pmureg_ready;
	bool lpm_init_applied;
	int cpuhp_state;
	void __iomem *mmio_va[ARRAY_SIZE(zumapro_mmio_regions)];
	void __iomem *sram_va;
	void __iomem *flexpmu_va;
	void __iomem *trace_va;
	void __iomem *wdt_va;
	u32 flexpmu_off;
	u32 save_vals[ARRAY_SIZE(zumapro_save_sleep_seq)];
	bool save_valid[ARRAY_SIZE(zumapro_save_sleep_seq)];

	/* Bitmask of zss_pd_table[] indices requested via pd_off param/debugfs */
	u32 pd_watched_mask;
	u32 pd_off_done_mask;

	/* Persistent breadcrumb telemetry (ramoops_tail 0xfd7fe000 + 0x800) */
	struct zss_trace_rec prev_trace;
	struct zss_trace_rec cur_trace;
	bool prev_trace_valid;
	u32 trace_head_word;
	u32 trace_step_cnt;

	/* Per-sleep state */
	bool entered_sys_sleep;
	bool cycle_active;
	bool need_pad_release;
	bool wdt_armed;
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

/* ---- Built-in CPU hotplug C2/CPD/C1 hint logic (cpd-test / exynos-cpupm) ---- */

static bool zss_last_in_cluster(unsigned int cpu)
{
	unsigned int c, n = 0;

	for_each_online_cpu(c) {
		if (c < ARRAY_SIZE(zss_cluster_of) &&
		    zss_cluster_of[c] == zss_cluster_of[cpu])
			n++;
	}
	return n == 1; /* dying core is still online here */
}

static int zss_cpuhp_offline(unsigned int cpu)
{
	struct zss_ctx *ctx = &g_zss;
	u32 v = ZUMA_CPU_INFORM_C2;
	int ret;

	if (!READ_ONCE(enable) || !READ_ONCE(cpu_inform_hotplug) || !ctx->pmureg_ready)
		return 0;
	if (cpu >= ARRAY_SIZE(zss_cluster_of))
		return 0;

	if (zss_cluster_of[cpu] && zss_last_in_cluster(cpu))
		v = ZUMA_CPU_INFORM_CPD;

	ret = regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu), v);
	pr_info("cpuhp: cpu%u offline (cl%u) -> CPU_INFORM=%u (ret=%d)\n",
		cpu, zss_cluster_of[cpu], v, ret);
	return 0;
}

static int zss_cpuhp_online(unsigned int cpu)
{
	struct zss_ctx *ctx = &g_zss;

	if (!READ_ONCE(cpu_inform_hotplug) || !ctx->pmureg_ready)
		return 0;
	if (cpu < ARRAY_SIZE(zss_cluster_of))
		regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu),
			     ZUMA_CPU_INFORM_CLEAR);
	return 0;
}

/* ---- Unused power-domain power-off with bound-driver safety guard ---- */

struct zss_pd_bound_check {
	const struct zss_pd_desc *pd;
	const char *bound_dev;
	const char *bound_drv;
};

static int zss_pd_check_dev(struct device *dev, void *data)
{
	struct zss_pd_bound_check *chk = data;
	struct platform_device *pdev = to_platform_device(dev);
	unsigned int i;

	if (!dev->driver)
		return 0;

	for (i = 0; i < pdev->num_resources; i++) {
		const struct resource *r = &pdev->resource[i];

		if (resource_type(r) != IORESOURCE_MEM)
			continue;
		if (r->start <= chk->pd->mmio_end && r->end >= chk->pd->mmio_start) {
			chk->bound_dev = dev_name(dev);
			chk->bound_drv = dev->driver->name;
			return 1;
		}
	}
	return 0;
}

static bool zss_pd_has_bound_driver(const struct zss_pd_desc *pd,
				    struct zss_pd_bound_check *out)
{
	memset(out, 0, sizeof(*out));
	out->pd = pd;
	return bus_for_each_dev(&platform_bus_type, NULL, out, zss_pd_check_dev) != 0;
}

static int zss_pd_find_index(const char *name)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(zss_pd_table); i++) {
		if (!strcmp(zss_pd_table[i].name, name))
			return (int)i;
	}
	return -ENOENT;
}

static int zss_pd_power_off_one(struct zss_ctx *ctx, unsigned int idx)
{
	const struct zss_pd_desc *pd = &zss_pd_table[idx];
	struct zss_pd_bound_check chk;
	unsigned int st = 0, cfg = 0;
	void __iomem *cmu_va;
	ktime_t deadline;
	u32 opt, new_opt;
	int ret;

	ctx->pd_watched_mask |= BIT(idx);

	ret = regmap_read(ctx->pmureg, pd->stat_off, &st);
	if (ret) {
		pr_err("pd_off: '%s' STATUS(0x%04x) read failed: %d\n",
		       pd->name, pd->stat_off, ret);
		return ret;
	}
	if (!(st & BIT(0))) {
		ctx->pd_off_done_mask |= BIT(idx);
		pr_info("pd_off: '%s' already OFF (status=0x%x)\n", pd->name, st);
		return 0;
	}

	if (zss_pd_has_bound_driver(pd, &chk)) {
		pr_err("pd_off: REFUSING to power off '%s': bound driver '%s' on '%s' in 0x%llx..0x%llx (unload driver first!)\n",
		       pd->name, chk.bound_drv, chk.bound_dev,
		       (unsigned long long)pd->mmio_start,
		       (unsigned long long)pd->mmio_end);
		return -EBUSY;
	}

	ret = regmap_read(ctx->pmureg, pd->cfg_off, &cfg);
	if (ret) {
		pr_err("pd_off: '%s' CONFIGURATION(0x%04x) not in PMU regmap (%d; install Patch 0006)\n",
		       pd->name, pd->cfg_off, ret);
		return ret;
	}

	/* Step (a): CMU_<PD>_CONTROLLER_OPTION (base + 0x800) &= ~BIT(24) */
	cmu_va = ioremap(pd->cmu_pa, 0x1000);
	if (!cmu_va) {
		pr_err("pd_off: '%s' ioremap(0x%08x) failed\n", pd->name, pd->cmu_pa);
		return -ENOMEM;
	}
	opt = readl(cmu_va + ZUMA_CMU_CTRL_OPT_OFF);
	new_opt = opt & ~(u32)ZUMA_CMU_CTRL_OPT_EN_BIT;
	writel(new_opt, cmu_va + ZUMA_CMU_CTRL_OPT_OFF);
	wmb();
	iounmap(cmu_va);

	/* Step (b): PMU <PD>_CONFIGURATION bit 0 = 0 via direct SMC regmap_write */
	ret = regmap_write(ctx->pmureg, pd->cfg_off, cfg & ~BIT(0));
	if (ret) {
		pr_err("pd_off: '%s' CONFIGURATION(0x%04x) write failed: %d\n",
		       pd->name, pd->cfg_off, ret);
		return ret;
	}

	/* Step (c): Wait for PMU <PD>_STATUS bit 0 == 0 */
	deadline = ktime_add_ms(ktime_get(), ZUMA_PD_OFF_TIMEOUT_MS);
	for (;;) {
		ret = regmap_read(ctx->pmureg, pd->stat_off, &st);
		if (ret)
			return ret;
		if (!(st & BIT(0)))
			break;
		if (ktime_after(ktime_get(), deadline)) {
			pr_err("pd_off: '%s' timeout waiting for STATUS(0x%04x) bit 0 == 0 (val=0x%x)\n",
			       pd->name, pd->stat_off, st);
			return -ETIMEDOUT;
		}
		usleep_range(100, 200);
	}

	ctx->pd_off_done_mask |= BIT(idx);
	pr_warn("pd_off: '%s' powered OFF (CMU 0x%08x+0x800 opt 0x%08x->0x%08x, PMU 0x%04x->0, status=0x%x); block unavailable until reboot (no power-on path)\n",
		pd->name, pd->cmu_pa, opt, new_opt, pd->cfg_off, st);
	return 0;
}

static int zss_pd_off_list(struct zss_ctx *ctx, const char *list_str)
{
	char *buf, *p, *tok;
	int first_err = 0;

	if (!list_str || !*list_str)
		return 0;

	buf = kstrdup(list_str, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	p = buf;
	while ((tok = strsep(&p, ", \t\n")) != NULL) {
		int idx, ret;

		if (!*tok || !strcmp(tok, "none"))
			continue;
		idx = zss_pd_find_index(tok);
		if (idx < 0) {
			pr_err("pd_off: unknown or disallowed domain '%s' (refused)\n", tok);
			if (!first_err)
				first_err = -EINVAL;
			continue;
		}
		ret = zss_pd_power_off_one(ctx, (unsigned int)idx);
		if (ret && !first_err)
			first_err = ret;
	}

	kfree(buf);
	return first_err;
}

static void zss_log_pd_and_nocl2aa_status(struct zss_ctx *ctx)
{
	char line[256];
	int pos = 0;
	unsigned int i, st = 0;
	unsigned int n2_st = 0, n2_states = 0, n2_p0 = 0, n2_p1 = 0;
	u32 mask = ctx->pd_watched_mask;
	int r_states, r_p0, r_p1;

	/* Always report at least ispfe,mfc,rgbp (bits 0..2) plus any requested PDs */
	mask |= BIT(0) | BIT(1) | BIT(2);

	for (i = 0; i < ARRAY_SIZE(zss_pd_table); i++) {
		if (!(mask & BIT(i)))
			continue;
		st = 0xffU;
		if (!regmap_read(ctx->pmureg, zss_pd_table[i].stat_off, &st))
			st &= BIT(0);
		pos += scnprintf(line + pos, sizeof(line) - pos, "%s%s=%u",
				 pos ? " " : "", zss_pd_table[i].name, st);
	}

	regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_STATUS, &n2_st);
	r_states = regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_STATES, &n2_states);
	r_p0 = regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_PMLINK0, &n2_p0);
	r_p1 = regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_PMLINK1, &n2_p1);

	if (!r_states && !r_p0 && !r_p1) {
		pr_notice("pre-PSCI PDs: %s | NOCL2AA st=%u states=0x%08x pmlk=0x%08x/0x%08x\n",
			  line, n2_st & 1U, n2_states, n2_p0, n2_p1);
	} else {
		pr_notice("pre-PSCI PDs: %s | NOCL2AA st=%u (states/pmlk need Patch 0006)\n",
			  line, n2_st & 1U);
	}
}

static const char *zss_stage_name(u32 stage)
{
	switch (stage) {
	case ZSS_ST_NONE:		return "NONE";
	case ZSS_ST_SUSP_BEGIN:		return "SUSP_BEGIN";
	case ZSS_ST_SUSP_SNAPSHOT:	return "SUSP_SNAPSHOT";
	case ZSS_ST_SUSP_SAVE_BEGIN:	return "SUSP_SAVE_BEGIN";
	case ZSS_ST_SUSP_SAVE_DONE:	return "SUSP_SAVE_DONE";
	case ZSS_ST_SUSP_MASKS_BEGIN:	return "SUSP_MASKS_BEGIN";
	case ZSS_ST_SUSP_MASKS_DONE:	return "SUSP_MASKS_DONE";
	case ZSS_ST_SUSP_CPU_INFORM:	return "SUSP_CPU_INFORM";
	case ZSS_ST_SUSP_ENTER_BEGIN:	return "SUSP_ENTER_BEGIN";
	case ZSS_ST_SUSP_ENTER_DONE:	return "SUSP_ENTER_DONE";
	case ZSS_ST_SUSP_WDT_ARMED:	return "SUSP_WDT_ARMED";
	case ZSS_ST_SUSP_HSI2_BEGIN:	return "SUSP_HSI2_BEGIN";
	case ZSS_ST_SUSP_HSI2_DONE:	return "SUSP_HSI2_DONE";
	case ZSS_ST_SUSP_TO_PSCI:	return "SUSP_TO_PSCI";
	case ZSS_ST_RES_ENTRY:		return "RES_ENTRY";
	case ZSS_ST_RES_WDT_DISARMED:	return "RES_WDT_DISARMED";
	case ZSS_ST_RES_FLEXPMU_READ:	return "RES_FLEXPMU_READ";
	case ZSS_ST_RES_EARLY_BEGIN:	return "RES_EARLY_BEGIN";
	case ZSS_ST_RES_EARLY_DONE:	return "RES_EARLY_DONE";
	case ZSS_ST_RES_EXIT_BEGIN:	return "RES_EXIT_BEGIN";
	case ZSS_ST_RES_EXIT_DONE:	return "RES_EXIT_DONE";
	case ZSS_ST_RES_RESTORE_BEGIN:	return "RES_RESTORE_BEGIN";
	case ZSS_ST_RES_RESTORE_DONE:	return "RES_RESTORE_DONE";
	case ZSS_ST_RES_CPU_INFORM_CLR:	return "RES_CPU_INFORM_CLR";
	case ZSS_ST_RES_WAKE_STAT:	return "RES_WAKE_STAT";
	case ZSS_ST_RES_SYSCORE_DONE:	return "RES_SYSCORE_DONE";
	case ZSS_ST_RES_EARLY_PM_BEGIN:	return "RES_EARLY_PM_BEGIN";
	case ZSS_ST_RES_PAD_REL_BEGIN:	return "RES_PAD_REL_BEGIN";
	case ZSS_ST_RES_PAD_REL_DONE:	return "RES_PAD_REL_DONE";
	case ZSS_ST_COMPLETE:		return "COMPLETE";
	case ZSS_ST_ABORT_ERR:		return "ABORT_ERR";
	case ZSS_ST_ABORT_DRYRUN:	return "ABORT_DRYRUN";
	case ZSS_ST_ABORT_BLOCKED:	return "ABORT_BLOCKED";
	default:			return "UNKNOWN";
	}
}

/*
 * Uncached Write-Combining (Normal-NC) writes to ramoops_tail
 * (0xfd7fe000 + 0x800, inside stock ramoops@fd3ff000). Flushed with wmb()
 * so data commits directly to DRAM with no cache maintenance or EL3 SMCs.
 */
static void zss_trace_sync(struct zss_ctx *ctx)
{
	const u32 *src = (const u32 *)&ctx->cur_trace;
	void __iomem *dst;
	unsigned int i, nwords = sizeof(ctx->cur_trace) / sizeof(u32);

	if (!ctx->trace_va)
		return;

	dst = ctx->trace_va + ZUMA_TRACE_OFF;
	for (i = 0; i < nwords; i++)
		writel_relaxed(src[i], dst + i * sizeof(u32));
	wmb();
}

static void zss_trace_read_io(void __iomem *base, struct zss_trace_rec *out)
{
	u32 *dst = (u32 *)out;
	unsigned int i, nwords = sizeof(*out) / sizeof(u32);

	for (i = 0; i < nwords; i++)
		dst[i] = readl_relaxed(base + ZUMA_TRACE_OFF + i * sizeof(u32));
	rmb();
}

static void zss_trace_substep(struct zss_ctx *ctx, u32 substep)
{
	ctx->cur_trace.substep = substep;
	if (!ctx->trace_va)
		return;
	writel_relaxed(substep, ctx->trace_va + ZUMA_TRACE_OFF +
			offsetof(struct zss_trace_rec, substep));
	wmb();
}

static void zss_trace_mark(struct zss_ctx *ctx, u32 stage, u32 substep, int err)
{
	u32 idx = ctx->cur_trace.ring_idx % ZSS_TRACE_RING_SZ;
	u32 entry = ((stage & 0xffU) << 24) |
		    ((substep & 0xffU) << 16) |
		    (ctx->trace_step_cnt & 0xffffU);

	ctx->trace_step_cnt++;
	ctx->cur_trace.stage = stage;
	ctx->cur_trace.substep = substep;
	ctx->cur_trace.last_err = (u32)err;
	ctx->cur_trace.ring[idx] = entry;
	ctx->cur_trace.ring_idx++;
	zss_trace_sync(ctx);

	if (trace_console)
		pr_notice("trace: seq=%u st=0x%02x(%s) sub=%u err=%d\n",
			  ctx->cur_trace.seq_no, stage, zss_stage_name(stage),
			  substep, err);
}

static void zss_trace_print_ring(const char *prefix, const struct zss_trace_rec *r)
{
	char line[256];
	int pos = 0;
	u32 count = min_t(u32, r->ring_idx, ZSS_TRACE_RING_SZ);
	u32 start = (r->ring_idx > ZSS_TRACE_RING_SZ) ?
		    (r->ring_idx - ZSS_TRACE_RING_SZ) : 0;
	u32 i;

	for (i = 0; i < count && pos < (int)sizeof(line) - 24; i++) {
		u32 e = r->ring[(start + i) % ZSS_TRACE_RING_SZ];
		u32 st = (e >> 24) & 0xffU;
		u32 sub = (e >> 16) & 0xffU;

		pos += scnprintf(line + pos, sizeof(line) - pos,
				 "%s%02x:%u", i ? "->" : "", st, sub);
	}
	pr_info("%s ring[%u]: %s\n", prefix, r->ring_idx, count ? line : "(empty)");
}

static void zss_trace_show_rec(struct seq_file *m, const char *label,
			       const struct zss_trace_rec *r, bool valid)
{
	u32 count, start, i;

	if (!valid) {
		seq_printf(m, "%s: none (magic=0x%08x)\n", label, r->magic);
		return;
	}
	seq_printf(m, "%s: seq=%u stage=0x%02x(%s) substep=%u err=%d flags=0x%x cpu_inform=%u wdt=%us\n",
		   label, r->seq_no, r->stage, zss_stage_name(r->stage),
		   r->substep, (int)r->last_err, r->flags,
		   r->cpu_inform_req, r->wdt_secs);
	seq_printf(m, "  pre(ap=%u mif=%u early=%u mif_req=0x%02x) post(ap=%u mif=%u early=%u mif_req=0x%02x)\n",
		   r->apdn_pre, r->mifdn_pre, r->early_pre, r->mif_req_pre,
		   r->apdn_post, r->mifdn_post, r->early_post, r->mif_req_post);
	seq_printf(m, "  wake_en=0x%08x/0x%08x eint=0x%08x/0x%08x wake_stat=0x%08x/0x%08x flex(seq=0x%08x down=%u idx=%u)\n",
		   r->wake_en0, r->wake_en1, r->eint_mask0, r->eint_mask1,
		   r->wake_stat0, r->wake_stat1,
		   r->flex_seq_status, r->flex_cur_seq0, r->flex_cur_seq1);
	seq_printf(m, "  ring[%u]:", r->ring_idx);
	count = min_t(u32, r->ring_idx, ZSS_TRACE_RING_SZ);
	start = (r->ring_idx > ZSS_TRACE_RING_SZ) ?
		(r->ring_idx - ZSS_TRACE_RING_SZ) : 0;
	for (i = 0; i < count; i++) {
		u32 e = r->ring[(start + i) % ZSS_TRACE_RING_SZ];

		seq_printf(m, "%s%02x:%u", i ? "->" : " ",
			   (e >> 24) & 0xffU, (e >> 16) & 0xffU);
	}
	seq_puts(m, "\n");
}

static int zss_wdt_arm(struct zss_ctx *ctx, unsigned int secs)
{
	u32 wtcon, cnt;
	int ret;

	if (!secs)
		return 0;
	if (!ctx->wdt_va)
		return -ENODEV;

	if (secs > ZUMA_WDT_MAX_SECS)
		secs = ZUMA_WDT_MAX_SECS;
	cnt = secs * ZUMA_WDT_TICKS_PER_SEC;

	wtcon = readl(ctx->wdt_va + ZUMA_WDT_WTCON);
	wtcon &= ~(ZUMA_WDT_WTCON_ENABLE | ZUMA_WDT_WTCON_RSTEN);
	writel(wtcon, ctx->wdt_va + ZUMA_WDT_WTCON);
	writel(1, ctx->wdt_va + ZUMA_WDT_WTCLRINT);

	writel(cnt, ctx->wdt_va + ZUMA_WDT_WTDAT);
	writel(cnt, ctx->wdt_va + ZUMA_WDT_WTCNT);

	ret = regmap_update_bits(ctx->pmureg, ZUMA_PMU_CL0_NONCPU_INTEN,
				 ZUMA_WDT_PMU_RESET_UNMASK_BIT,
				 ZUMA_WDT_PMU_RESET_UNMASK_BIT);
	if (ret)
		return ret;
	ret = regmap_update_bits(ctx->pmureg, ZUMA_PMU_CL0_NONCPU_OUT,
				 ZUMA_WDT_PMU_CNT_EN_BIT,
				 ZUMA_WDT_PMU_CNT_EN_BIT);
	if (ret) {
		regmap_update_bits(ctx->pmureg, ZUMA_PMU_CL0_NONCPU_INTEN,
				   ZUMA_WDT_PMU_RESET_UNMASK_BIT, 0);
		return ret;
	}

	wtcon = ZUMA_WDT_WTCON_PRESCALE_MAX | ZUMA_WDT_WTCON_DIV128 |
		ZUMA_WDT_WTCON_ENABLE | ZUMA_WDT_WTCON_RSTEN |
		ZUMA_WDT_WTCON_DBGACK_MASK;
	writel(wtcon, ctx->wdt_va + ZUMA_WDT_WTCON);
	wmb();

	ctx->wdt_armed = true;
	ctx->cur_trace.wdt_secs = secs;
	ctx->cur_trace.flags |= ZSS_TFLAG_WDT_ARMED;
	return 0;
}

static void zss_wdt_disarm(struct zss_ctx *ctx)
{
	u32 wtcon;

	if (!ctx->wdt_armed || !ctx->wdt_va)
		return;

	wtcon = readl(ctx->wdt_va + ZUMA_WDT_WTCON);
	wtcon &= ~(ZUMA_WDT_WTCON_ENABLE | ZUMA_WDT_WTCON_RSTEN);
	writel(wtcon, ctx->wdt_va + ZUMA_WDT_WTCON);
	writel(1, ctx->wdt_va + ZUMA_WDT_WTCLRINT);
	wmb();

	regmap_update_bits(ctx->pmureg, ZUMA_PMU_CL0_NONCPU_OUT,
			   ZUMA_WDT_PMU_CNT_EN_BIT, 0);
	regmap_update_bits(ctx->pmureg, ZUMA_PMU_CL0_NONCPU_INTEN,
			   ZUMA_WDT_PMU_RESET_UNMASK_BIT, 0);
	ctx->wdt_armed = false;
}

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
		       unsigned int count, u32 trace_stage)
{
	unsigned int i;
	int ret = 0;

	if (trace_stage)
		zss_trace_mark(ctx, trace_stage, 0, 0);

	for (i = 0; i < count; i++) {
		const struct zss_reg_step *s = &seq[i];
		u32 pend = 0;

		if (trace_stage)
			zss_trace_substep(ctx, i);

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

	zss_trace_mark(ctx, ZSS_ST_SUSP_SAVE_BEGIN, 0, 0);

	for (i = 0; i < ARRAY_SIZE(zumapro_save_sleep_seq); i++) {
		const struct zss_reg_step *s = &zumapro_save_sleep_seq[i];
		u32 val = 0;

		zss_trace_substep(ctx, i);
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
	zss_trace_mark(ctx, ZSS_ST_SUSP_SAVE_DONE, cnt, 0);
	return 0;
}

static int zss_restore_sleep_regs(struct zss_ctx *ctx)
{
	unsigned int i, restored = 0;
	int ret;

	zss_trace_mark(ctx, ZSS_ST_RES_RESTORE_BEGIN, 0, 0);

	for (i = 0; i < ARRAY_SIZE(zumapro_save_sleep_seq); i++) {
		const struct zss_reg_step *s = &zumapro_save_sleep_seq[i];

		zss_trace_substep(ctx, i);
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
		restored++;
	}
	zss_trace_mark(ctx, ZSS_ST_RES_RESTORE_DONE, restored, 0);
	return 0;
}

static void zss_release_pad_retention(struct zss_ctx *ctx)
{
	u32 mask = 0;
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(zumapro_pad_release_bits); i++)
		mask |= BIT(zumapro_pad_release_bits[i]);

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

static void zss_trace_start_cycle(struct zss_ctx *ctx, unsigned int cpu)
{
	u32 next_seq = ctx->cur_trace.seq_no + 1;

	memset(&ctx->cur_trace, 0, sizeof(ctx->cur_trace));
	ctx->cur_trace.magic = ZSS_TRACE_MAGIC;
	ctx->cur_trace.version = ZSS_TRACE_VER;
	ctx->cur_trace.seq_no = next_seq;
	ctx->cur_trace.cpu_inform_req = cpu_inform_val;
	if (skip_enter_seq)
		ctx->cur_trace.flags |= ZSS_TFLAG_SKIP_ENTER;
	if (skip_save_restore)
		ctx->cur_trace.flags |= ZSS_TFLAG_SKIP_SAVE;
	if (skip_wake_masks)
		ctx->cur_trace.flags |= ZSS_TFLAG_SKIP_WAKE;
	if (ctx->lpm_init_applied)
		ctx->cur_trace.flags |= ZSS_TFLAG_LPM_INIT;
	ctx->trace_step_cnt = 0;

	zss_trace_mark(ctx, ZSS_ST_SUSP_BEGIN, cpu, 0);
}

static u32 zss_pmu_rd(struct zss_ctx *ctx, u32 off)
{
	return ctx->pmu_rd_va ? readl(ctx->pmu_rd_va + (off - 0x2000)) : 0xdeadbeef;
}

/* CMU_HSI2 QCH_CON registers known from Google's tables (0x3008..0x3020 do not exist: reading them faults) */
static const u16 zss_hsi2_qch[] = {
	0x3000, 0x3004, 0x3024, 0x3028, 0x302c, 0x3030, 0x3034, 0x3038, 0x303c, 0x3040,
	0x3044, 0x3048, 0x304c, 0x3050, 0x3054, 0x3058, 0x305c, 0x3060, 0x3064, 0x3068,
	0x306c, 0x3070, 0x3074, 0x3078, 0x307c, 0x3080, 0x3084, 0x3088, 0x308c, 0x3090,
	0x3094, 0x3098, 0x309c, 0x30a0, 0x30a4, 0x30a8, 0x30ac, 0x30b0, 0x30b4, 0x30b8,
	0x30bc, 0x30c0, 0x30c4, 0x30c8, 0x30cc, 0x30d0,
};

static void zss_hsi2_qch_log(struct zss_ctx *ctx, const char *when)
{
	char buf[64 * 14];
	unsigned int i, n = 0;

	if (!ctx->cmu_hsi2_va || !(zss_pmu_rd(ctx, ZSS_HSI2_STATUS) & 1))
		return;
	for (i = 0; i < ARRAY_SIZE(zss_hsi2_qch) && n < sizeof(buf) - 16; i++)
		n += scnprintf(buf + n, sizeof(buf) - n, " %03x:%x", zss_hsi2_qch[i] & 0xfff,
			       readl(ctx->cmu_hsi2_va + zss_hsi2_qch[i]));
	pr_info("hsi2 qch %s: OPTION=0x%08x%s\n", when, readl(ctx->cmu_hsi2_va + 0x800), buf);
}

static void zss_hsi2_log(struct zss_ctx *ctx, const char *when)
{
	pr_info("hsi2 %s: STATUS=0x%08x STATES=0x%08x OUT=0x%08x IN=0x%08x PHY_UFS=0x%08x PHY_PCIE1=0x%08x\n",
		when, zss_pmu_rd(ctx, ZSS_HSI2_STATUS), zss_pmu_rd(ctx, ZSS_HSI2_STATES),
		zss_pmu_rd(ctx, ZSS_HSI2_OUT), zss_pmu_rd(ctx, ZSS_HSI2_IN),
		zss_pmu_rd(ctx, ZSS_PHY_CTRL_UFS), zss_pmu_rd(ctx, ZSS_PHY_CTRL_PCIE1));
}

/* Undo hsi2_prep; only touches CMU_HSI2 while the HSI2 domain reports on. */
static void zss_hsi2_restore(struct zss_ctx *ctx)
{
	unsigned int i;

	if (ctx->hsi2_gates_changed) {
		if (zss_pmu_rd(ctx, ZSS_HSI2_STATUS) & 1) {
			for (i = 0; i < ARRAY_SIZE(zss_hsi2_gates); i++)
				writel(ctx->hsi2_gate_saved[i], ctx->cmu_hsi2_va + zss_hsi2_gates[i]);
		} else {
			pr_err("hsi2 restore: HSI2 domain off, CMU_HSI2 gates not restored\n");
		}
		ctx->hsi2_gates_changed = false;
	}
	if (ctx->pcie1_iso_changed) {
		regmap_update_bits(ctx->pmureg, ZSS_PHY_CTRL_PCIE1, BIT(0), ctx->pcie1_iso_saved & BIT(0));
		ctx->pcie1_iso_changed = false;
	}
}

static int zss_hsi2_prepare(struct zss_ctx *ctx)
{
	unsigned int i;
	u32 v;

	if (!ctx->pmu_rd_va)
		return -ENODEV;
	zss_hsi2_log(ctx, "before");
	if (zss_pmu_rd(ctx, ZSS_PHY_CTRL_UFS) & 1) {
		pr_err("hsi2: UFS PHY not isolated (0x3EC0 bit0 = 1): UFS link still on, refusing\n");
		return -EBUSY;
	}
	if (hsi2_prep & 1) {
		ctx->pcie1_iso_saved = zss_pmu_rd(ctx, ZSS_PHY_CTRL_PCIE1);
		if (ctx->pcie1_iso_saved & 1) {
			int ret = regmap_update_bits(ctx->pmureg, ZSS_PHY_CTRL_PCIE1, BIT(0), 0);

			if (ret)
				return ret;
			ctx->pcie1_iso_changed = true;
		}
	}
	if ((hsi2_prep & 6) && ctx->cmu_hsi2_va) {
		char buf[22 * 12];
		unsigned int n = 0;

		for (i = 0; i < ARRAY_SIZE(zss_hsi2_gates); i++) {
			v = readl(ctx->cmu_hsi2_va + zss_hsi2_gates[i]);
			ctx->hsi2_gate_saved[i] = v;
			n += scnprintf(buf + n, sizeof(buf) - n, " %x", v);
			/* stock Android right before sleep: 0x00200000 on all 22 */
			if (hsi2_prep & 4)
				v = (v & ~(ZSS_GATE_MANUAL | ZSS_GATE_HWACG)) | ZSS_GATE_CG_VAL;
			else
				v = (v & ~ZSS_GATE_MANUAL) | ZSS_GATE_HWACG;
			writel(v, ctx->cmu_hsi2_va + zss_hsi2_gates[i]);
		}
		ctx->hsi2_gates_changed = true;
		pr_info("hsi2 gates before:%s now %08x (mode %s)\n", buf,
			readl(ctx->cmu_hsi2_va + zss_hsi2_gates[0]),
			(hsi2_prep & 4) ? "stock" : "hwacg");
	}
	zss_hsi2_log(ctx, "after");
	zss_hsi2_qch_log(ctx, "before-psci");
	return 0;
}

static int zss_syscore_suspend(void *data)
{
	struct zss_ctx *ctx = data;
	unsigned int cpu = smp_processor_id();
	unsigned int saved_cnt = 0;
	unsigned int em0 = 0, em1 = 0;
	unsigned int cl1_st = 0, cl2_st = 0;
	int ret;

	/* Never interfere with s2idle (freeze) */
	if (pm_suspend_target_state == PM_SUSPEND_TO_IDLE)
		return 0;

	ctx->entered_sys_sleep = false;
	ctx->cycle_active = false;
	ctx->need_pad_release = false;

	if (!enable) {
		ctx->count_deep_blocked++;
		pr_warn("blocking mem/deep suspend because enable=0 (use s2idle or set enable=1)\n");
		return -EPERM;
	}

	zss_trace_start_cycle(ctx, cpu);

	if (!ctx->pmureg_ready) {
		pr_err("PMU regmap missing required SYS_SLEEP registers (install Patch 0001 first)\n");
		zss_trace_mark(ctx, ZSS_ST_ABORT_ERR, 1, -EIO);
		return -EIO;
	}

	ctx->early_prev = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 0);
	ctx->apdn_prev = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 4);
	ctx->mifdn_prev = zss_flexpmu_read(ctx, FLEXPMU_DID_MIF_SLEEP, 4);
	ctx->mif_req_prev = (zss_flexpmu_read(ctx, FLEXPMU_DID_SW_FLAG, 4) >> 16) & 0xff;

	regmap_read(ctx->pmureg, ZUMA_PMU_CL1_NONCPU_STATUS, &cl1_st);
	regmap_read(ctx->pmureg, ZUMA_PMU_CL2_NONCPU_STATUS, &cl2_st);
	if (cl1_st & BIT(0))
		ctx->cur_trace.flags |= ZSS_TFLAG_CL1_ON;
	if (cl2_st & BIT(0))
		ctx->cur_trace.flags |= ZSS_TFLAG_CL2_ON;

	ctx->cur_trace.early_pre = ctx->early_prev;
	ctx->cur_trace.apdn_pre = ctx->apdn_prev;
	ctx->cur_trace.mifdn_pre = ctx->mifdn_prev;
	ctx->cur_trace.mif_req_pre = ctx->mif_req_prev;
	ctx->cur_trace.flex_seq_status = zss_flexpmu_read(ctx, FLEXPMU_DID_SEQ_STATUS, 0);
	ctx->cur_trace.flex_cur_seq0 = zss_flexpmu_read(ctx, FLEXPMU_DID_CUR_SEQ0, 4);
	ctx->cur_trace.flex_cur_seq1 = zss_flexpmu_read(ctx, FLEXPMU_DID_CUR_SEQ1, 4);
	zss_trace_mark(ctx, ZSS_ST_SUSP_SNAPSHOT,
		       ((cl1_st & 1U) << 1) | (cl2_st & 1U), 0);

	if (!skip_save_restore) {
		ret = zss_save_sleep_regs(ctx, &saved_cnt);
		if (ret) {
			zss_trace_mark(ctx, ZSS_ST_ABORT_ERR, 2, ret);
			return ret;
		}
	}

	if (dry_run) {
		ctx->count_dry_run++;
		zss_log_pd_and_nocl2aa_status(ctx);
		zss_trace_mark(ctx, ZSS_ST_ABORT_DRYRUN, saved_cnt, -ECANCELED);
		pr_info("dry_run: cpu%u saved %u/%zu CMU regs, cl1=%u cl2=%u pre apdn=%u mifdn=%u early=%u mif_req=0x%02x; aborting before PSCI SYSTEM_SUSPEND\n",
			cpu, saved_cnt, ARRAY_SIZE(zumapro_save_sleep_seq),
			cl1_st & 1U, cl2_st & 1U,
			ctx->apdn_prev, ctx->mifdn_prev, ctx->early_prev,
			ctx->mif_req_prev);
		return -ECANCELED;
	}

	if (!skip_wake_masks) {
		zss_trace_mark(ctx, ZSS_ST_SUSP_MASKS_BEGIN, 0, 0);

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
		ctx->cur_trace.wake_en0 = wakeup_int_en0;
		ctx->cur_trace.wake_en1 = wakeup_int_en1;
		zss_trace_mark(ctx, ZSS_ST_SUSP_MASKS_DONE, 0, 0);
	}

	ret = regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu), cpu_inform_val);
	if (ret) {
		pr_err("failed to write CPU_INFORM(%u)=%u: %d\n",
		       cpu, cpu_inform_val, ret);
		goto err_abort;
	}
	zss_trace_mark(ctx, ZSS_ST_SUSP_CPU_INFORM, cpu_inform_val, 0);

	if (!skip_enter_seq) {
		ret = zss_run_seq(ctx, zumapro_enter_sleep_seq,
				  ARRAY_SIZE(zumapro_enter_sleep_seq),
				  ZSS_ST_SUSP_ENTER_BEGIN);
		if (ret)
			goto err_abort;
		zss_trace_mark(ctx, ZSS_ST_SUSP_ENTER_DONE,
			       ARRAY_SIZE(zumapro_enter_sleep_seq), 0);
	}

	regmap_read(ctx->pmureg, ZUMA_PMU_EINT_MASK0, &em0);
	regmap_read(ctx->pmureg, ZUMA_PMU_EINT_MASK1, &em1);
	ctx->cur_trace.eint_mask0 = em0;
	ctx->cur_trace.eint_mask1 = em1;

	if (wdt_timeout) {
		ret = zss_wdt_arm(ctx, wdt_timeout);
		if (ret) {
			pr_err("failed to arm watchdog_cl0 (%us): %d\n", wdt_timeout, ret);
			goto err_abort;
		}
		zss_trace_mark(ctx, ZSS_ST_SUSP_WDT_ARMED, ctx->cur_trace.wdt_secs, 0);
	}

	{
		zss_trace_mark(ctx, ZSS_ST_SUSP_HSI2_BEGIN, hsi2_prep, 0);
		ret = zss_hsi2_prepare(ctx);
		if (ret) {
			zss_hsi2_restore(ctx);
			goto err_abort;
		}
		zss_trace_mark(ctx, ZSS_ST_SUSP_HSI2_DONE, hsi2_prep, 0);
	}

	/* Print watched PD STATUS + NOCL2AA_STATES right before SUSP_TO_PSCI */
	zss_log_pd_and_nocl2aa_status(ctx);

	ctx->entered_sys_sleep = true;
	ctx->cycle_active = true;
	zss_trace_mark(ctx, ZSS_ST_SUSP_TO_PSCI, cpu, 0);

	pr_info("entering SYS_SLEEP on cpu%u: seq=%u saved=%u inform=%u skip_enter=%u cl1=%u cl2=%u lpm_init=%u wdt=%us wake_en=0x%08x/0x%08x eint=0x%08x/0x%08x pre apdn=%u mifdn=%u\n",
		cpu, ctx->cur_trace.seq_no, saved_cnt, cpu_inform_val,
		skip_enter_seq, cl1_st & 1U, cl2_st & 1U, ctx->lpm_init_applied,
		ctx->cur_trace.wdt_secs, ctx->cur_trace.wake_en0,
		ctx->cur_trace.wake_en1, em0, em1,
		ctx->apdn_prev, ctx->mifdn_prev);
	return 0;

err_abort:
	zss_wdt_disarm(ctx);
	if (!skip_wake_masks) {
		regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP_INT_EN, 0);
		regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP2_INT_EN, 0);
	}
	regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu), ZUMA_CPU_INFORM_CLEAR);
	zss_trace_mark(ctx, ZSS_ST_ABORT_ERR, cpu, ret);
	return ret;
}

static void zss_syscore_resume(void *data)
{
	struct zss_ctx *ctx = data;
	unsigned int cpu = smp_processor_id();
	u32 apdn_post, mifdn_post, early_post, mif_req_post;
	unsigned int stat0 = 0, stat1 = 0;
	bool is_early_wakeup;
	bool skipped_enter;
	bool skipped_wake;

	if (!ctx->entered_sys_sleep)
		return;
	ctx->entered_sys_sleep = false;

	zss_trace_mark(ctx, ZSS_ST_RES_ENTRY, cpu, 0);

	zss_hsi2_log(ctx, "resume");
	zss_hsi2_restore(ctx);

	if (ctx->wdt_armed) {
		zss_wdt_disarm(ctx);
		zss_trace_mark(ctx, ZSS_ST_RES_WDT_DISARMED, cpu, 0);
	}

	early_post = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 0);
	apdn_post = zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 4);
	mifdn_post = zss_flexpmu_read(ctx, FLEXPMU_DID_MIF_SLEEP, 4);
	mif_req_post = (zss_flexpmu_read(ctx, FLEXPMU_DID_SW_FLAG, 4) >> 16) & 0xff;

	ctx->cur_trace.early_post = early_post;
	ctx->cur_trace.apdn_post = apdn_post;
	ctx->cur_trace.mifdn_post = mifdn_post;
	ctx->cur_trace.mif_req_post = mif_req_post;
	ctx->cur_trace.flex_seq_status = zss_flexpmu_read(ctx, FLEXPMU_DID_SEQ_STATUS, 0);
	ctx->cur_trace.flex_cur_seq0 = zss_flexpmu_read(ctx, FLEXPMU_DID_CUR_SEQ0, 4);
	ctx->cur_trace.flex_cur_seq1 = zss_flexpmu_read(ctx, FLEXPMU_DID_CUR_SEQ1, 4);

	if (ctx->flexpmu_va)
		is_early_wakeup = (apdn_post == ctx->apdn_prev);
	else
		is_early_wakeup = false;

	if (is_early_wakeup)
		ctx->cur_trace.flags |= ZSS_TFLAG_EARLY_WAKE;
	zss_trace_mark(ctx, ZSS_ST_RES_FLEXPMU_READ, is_early_wakeup ? 1 : 0, 0);

	ctx->last_apdn_delta = apdn_post - ctx->apdn_prev;
	ctx->last_mifdn_delta = mifdn_post - ctx->mifdn_prev;
	skipped_enter = !!(ctx->cur_trace.flags & ZSS_TFLAG_SKIP_ENTER);
	skipped_wake = !!(ctx->cur_trace.flags & ZSS_TFLAG_SKIP_WAKE);

	if (is_early_wakeup) {
		ctx->count_early_wake++;
		pr_info("SYS_SLEEP early wakeup! apdn=%u mifdn=%u early=%u->%u mif_req=0x%02x->0x%02x\n",
			apdn_post, mifdn_post, ctx->early_prev, early_post,
			ctx->mif_req_prev, mif_req_post);
		if (!skipped_enter) {
			zss_run_seq(ctx, zumapro_early_sleep_seq,
				    ARRAY_SIZE(zumapro_early_sleep_seq),
				    ZSS_ST_RES_EARLY_BEGIN);
			zss_trace_mark(ctx, ZSS_ST_RES_EARLY_DONE,
				       ARRAY_SIZE(zumapro_early_sleep_seq), 0);
		} else if (!skipped_wake) {
			regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP_INT_EN, 0);
			regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP2_INT_EN, 0);
		}
		if (!skip_save_restore)
			zss_restore_sleep_regs(ctx);
		regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu),
			     ZUMA_CPU_INFORM_CLEAR);
		zss_trace_mark(ctx, ZSS_ST_RES_CPU_INFORM_CLR, cpu, 0);
	} else {
		ctx->count_real_sleep++;
		pr_info("SYS_SLEEP wake! apdn=%u(+%u) mifdn=%u(+%u) early=%u\n",
			apdn_post, ctx->last_apdn_delta,
			mifdn_post, ctx->last_mifdn_delta, early_post);
		if (!skipped_enter) {
			zss_run_seq(ctx, zumapro_exit_sleep_seq,
				    ARRAY_SIZE(zumapro_exit_sleep_seq),
				    ZSS_ST_RES_EXIT_BEGIN);
			zss_trace_mark(ctx, ZSS_ST_RES_EXIT_DONE,
				       ARRAY_SIZE(zumapro_exit_sleep_seq), 0);
		} else if (!skipped_wake) {
			regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP_INT_EN, 0);
			regmap_write(ctx->pmureg, ZUMA_PMU_WAKEUP2_INT_EN, 0);
		}
		if (!skip_save_restore)
			zss_restore_sleep_regs(ctx);
		regmap_write(ctx->pmureg, ZUMA_PMU_CPU_INFORM(cpu),
			     ZUMA_CPU_INFORM_CLEAR);
		zss_trace_mark(ctx, ZSS_ST_RES_CPU_INFORM_CLR, cpu, 0);

		if (!skipped_enter) {
			if (defer_pad_release) {
				ctx->need_pad_release = true;
			} else {
				zss_trace_mark(ctx, ZSS_ST_RES_PAD_REL_BEGIN, 0, 0);
				zss_release_pad_retention(ctx);
				zss_trace_mark(ctx, ZSS_ST_RES_PAD_REL_DONE, 0, 0);
			}
		}
	}

	regmap_read(ctx->pmureg, ZUMA_PMU_WAKEUP_STAT, &stat0);
	regmap_read(ctx->pmureg, ZUMA_PMU_WAKEUP2_STAT, &stat1);
	ctx->last_wakeup_stat0 = stat0;
	ctx->last_wakeup_stat1 = stat1;
	ctx->cur_trace.wake_stat0 = stat0;
	ctx->cur_trace.wake_stat1 = stat1;
	zss_trace_mark(ctx, ZSS_ST_RES_WAKE_STAT, 0, 0);
	zss_log_wakeup_stat(stat0, stat1);
	zss_trace_mark(ctx, ZSS_ST_RES_SYSCORE_DONE, cpu, 0);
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

	if (!ctx->cycle_active)
		return 0;

	zss_trace_mark(ctx, ZSS_ST_RES_EARLY_PM_BEGIN,
		       ctx->need_pad_release ? 1 : 0, 0);

	if (ctx->need_pad_release) {
		ctx->need_pad_release = false;
		zss_trace_mark(ctx, ZSS_ST_RES_PAD_REL_BEGIN, 1, 0);
		zss_release_pad_retention(ctx);
		zss_trace_mark(ctx, ZSS_ST_RES_PAD_REL_DONE, 1, 0);
		pr_info("released TOP_OUT pad retention in resume_early (after pinctrl)\n");
	}

	ctx->cycle_active = false;
	zss_trace_mark(ctx, ZSS_ST_COMPLETE, 0, 0);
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

/* ---- debugfs: status & pd_off ---- */

static int zss_status_show(struct seq_file *m, void *v)
{
	struct zss_ctx *ctx = &g_zss;
	unsigned int i, st = 0, n2_st = 0, n2_states = 0, n2_p0 = 0, n2_p1 = 0;

	seq_printf(m, "enable=%u dry_run=%u pmureg_ready=%u cpuhp_cpd=%u defer_pad_release=%u lpm_init=%u trace_console=%u\n",
		   enable, dry_run, ctx->pmureg_ready, cpu_inform_hotplug,
		   defer_pad_release, ctx->lpm_init_applied, trace_console);
	seq_printf(m, "diag: cpu_inform_val=%u skip_enter_seq=%u skip_wake_masks=%u skip_save_restore=%u wdt_timeout=%us\n",
		   cpu_inform_val, skip_enter_seq, skip_wake_masks,
		   skip_save_restore, wdt_timeout);
	seq_printf(m, "wakeup_int_en=0x%08x/0x%08x eint_override=%u\n",
		   wakeup_int_en0, wakeup_int_en1, eint_mask_override);
	seq_printf(m, "flexpmu_dbg=%s (SRAM+0x%05x) trace_mem=%s (ramoops_tail PA=0x%lx+0x%x head0=0x%08x)\n",
		   ctx->flexpmu_va ? "FOUND" : "NOT_FOUND", ctx->flexpmu_off,
		   ctx->trace_va ? "MAPPED_WC" : "NONE",
		   ZUMA_TRACE_PA, ZUMA_TRACE_OFF, ctx->trace_head_word);

	seq_puts(m, "pds:");
	for (i = 0; i < ARRAY_SIZE(zss_pd_table); i++) {
		st = 0;
		if (!regmap_read(ctx->pmureg, zss_pd_table[i].stat_off, &st))
			seq_printf(m, " %s=%u", zss_pd_table[i].name, st & 1U);
		else
			seq_printf(m, " %s=?", zss_pd_table[i].name);
	}
	seq_puts(m, "\n");

	regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_STATUS, &n2_st);
	if (!regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_STATES, &n2_states) &&
	    !regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_PMLINK0, &n2_p0) &&
	    !regmap_read(ctx->pmureg, ZUMA_PMU_NOCL2AA_PMLINK1, &n2_p1)) {
		seq_printf(m, "nocl2aa: status=%u states=0x%08x pmlink=0x%08x/0x%08x\n",
			   n2_st & 1U, n2_states, n2_p0, n2_p1);
	} else {
		seq_printf(m, "nocl2aa: status=%u (states/pmlink need Patch 0006)\n",
			   n2_st & 1U);
	}

	if (ctx->flexpmu_va) {
		u32 sw_w1 = zss_flexpmu_read(ctx, FLEXPMU_DID_SW_FLAG, 4);

		seq_printf(m, "live_counters: early=%u apsocdn=%u mifdn=%u mif_always_on=%u mif_req=0x%02x(cnt=%u) seq=0x%08x down=%u idx=%u\n",
			   zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 0),
			   zss_flexpmu_read(ctx, FLEXPMU_DID_AP_SLEEP, 4),
			   zss_flexpmu_read(ctx, FLEXPMU_DID_MIF_SLEEP, 4),
			   zss_flexpmu_read(ctx, FLEXPMU_DID_MIF_ALWAYS_ON, 4),
			   (sw_w1 >> 16) & 0xffU, (sw_w1 >> 24) & 0xffU,
			   zss_flexpmu_read(ctx, FLEXPMU_DID_SEQ_STATUS, 0),
			   zss_flexpmu_read(ctx, FLEXPMU_DID_CUR_SEQ0, 4),
			   zss_flexpmu_read(ctx, FLEXPMU_DID_CUR_SEQ1, 4));
	}
	seq_printf(m, "stats: deep_blocked=%u dry_run=%u real_sleep=%u early_wake=%u\n",
		   ctx->count_deep_blocked, ctx->count_dry_run,
		   ctx->count_real_sleep, ctx->count_early_wake);
	seq_printf(m, "last_wake: stat0=0x%08x stat1=0x%08x apdn_delta=%u mifdn_delta=%u\n",
		   ctx->last_wakeup_stat0, ctx->last_wakeup_stat1,
		   ctx->last_apdn_delta, ctx->last_mifdn_delta);
	zss_trace_show_rec(m, "prev_trace", &ctx->prev_trace, ctx->prev_trace_valid);
	zss_trace_show_rec(m, "cur_trace", &ctx->cur_trace,
			   ctx->cur_trace.magic == ZSS_TRACE_MAGIC);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(zss_status);

static int zss_pd_off_show(struct seq_file *m, void *v)
{
	struct zss_ctx *ctx = &g_zss;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(zss_pd_table); i++) {
		const struct zss_pd_desc *pd = &zss_pd_table[i];
		struct zss_pd_bound_check chk;
		unsigned int st = 0, cfg = 0;
		int r_st = regmap_read(ctx->pmureg, pd->stat_off, &st);
		int r_cfg = regmap_read(ctx->pmureg, pd->cfg_off, &cfg);
		bool bound = zss_pd_has_bound_driver(pd, &chk);

		seq_printf(m, "%-6s status=%s cfg=%s cmu=0x%08x mmio=0x%08llx..0x%08llx bound=%s%s%s\n",
			   pd->name,
			   r_st ? "ERR" : ((st & 1U) ? "ON " : "OFF"),
			   r_cfg ? "LOCKED" : "OK    ",
			   pd->cmu_pa,
			   (unsigned long long)pd->mmio_start,
			   (unsigned long long)pd->mmio_end,
			   bound ? chk.bound_drv : "none",
			   bound ? "@" : "",
			   bound ? chk.bound_dev : "");
	}
	return 0;
}

static int zss_pd_off_open(struct inode *inode, struct file *file)
{
	return single_open(file, zss_pd_off_show, inode->i_private);
}

static ssize_t zss_pd_off_write(struct file *file, const char __user *ubuf,
				size_t len, loff_t *ppos)
{
	struct zss_ctx *ctx = &g_zss;
	char kbuf[128];
	size_t n = min(len, sizeof(kbuf) - 1);
	int ret;

	if (copy_from_user(kbuf, ubuf, n))
		return -EFAULT;
	kbuf[n] = '\0';

	ret = zss_pd_off_list(ctx, kbuf);
	return ret ? ret : (ssize_t)len;
}

static const struct file_operations zss_pd_off_fops = {
	.owner   = THIS_MODULE,
	.open    = zss_pd_off_open,
	.read    = seq_read,
	.write   = zss_pd_off_write,
	.llseek  = seq_lseek,
	.release = single_release,
};

static bool zss_verify_pmureg(struct regmap *pmureg)
{
	static const u32 required_offs[] = {
		ZUMA_PMU_CPU_INFORM(0),
		ZUMA_PMU_CL0_CPU0_INTEN,
		ZUMA_PMU_CL0_NONCPU_OUT,
		ZUMA_PMU_CL0_NONCPU_INTEN,
		ZUMA_PMU_CL1_NONCPU_STATUS,
		ZUMA_PMU_CL2_NONCPU_STATUS,
		ZUMA_PMU_NOCL2AA_STATUS,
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
	if (ctx->trace_va) {
		iounmap(ctx->trace_va);
		ctx->trace_va = NULL;
	}
	if (ctx->wdt_va) {
		iounmap(ctx->wdt_va);
		ctx->wdt_va = NULL;
	}
	if (ctx->pmu_rd_va)
		iounmap(ctx->pmu_rd_va);
	if (ctx->cmu_hsi2_va)
		iounmap(ctx->cmu_hsi2_va);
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

	ctx->pmu_rd_va = ioremap(ZSS_PMU_RD_BASE, ZSS_PMU_RD_SIZE);
	ctx->cmu_hsi2_va = ioremap(ZSS_CMU_HSI2_BASE, ZSS_CMU_HSI2_SIZE);
	if (!ctx->pmu_rd_va || !ctx->cmu_hsi2_va)
		pr_warn("hsi2: ioremap failed (pmu %p cmu %p)\n", ctx->pmu_rd_va, ctx->cmu_hsi2_va);

	ctx->wdt_va = ioremap(ZUMA_WDT_CL0_PA, ZUMA_WDT_CL0_SIZE);
	if (!ctx->wdt_va)
		pr_warn("ioremap watchdog_cl0 (0x%lx) failed; wdt_timeout disabled\n",
			ZUMA_WDT_CL0_PA);

	ctx->trace_va = ioremap_wc(ZUMA_TRACE_PA, ZUMA_TRACE_SIZE);
	if (ctx->trace_va) {
		ctx->trace_head_word = readl_relaxed(ctx->trace_va);
		rmb();
		zss_trace_read_io(ctx->trace_va, &ctx->prev_trace);
		if (ctx->prev_trace.magic == ZSS_TRACE_MAGIC &&
		    ctx->prev_trace.version == ZSS_TRACE_VER) {
			ctx->prev_trace_valid = true;
			ctx->cur_trace.seq_no = ctx->prev_trace.seq_no;
			pr_info("last progress: seq=%u stage=0x%02x (%s) substep=%u err=%d flags=0x%x cpu_inform=%u wdt=%us pre(ap=%u mif=%u early=%u mif_req=0x%02x) post(ap=%u mif=%u early=%u) wake=0x%08x/0x%08x flex(seq=0x%08x down=%u idx=%u)\n",
				ctx->prev_trace.seq_no,
				ctx->prev_trace.stage,
				zss_stage_name(ctx->prev_trace.stage),
				ctx->prev_trace.substep,
				(int)ctx->prev_trace.last_err,
				ctx->prev_trace.flags,
				ctx->prev_trace.cpu_inform_req,
				ctx->prev_trace.wdt_secs,
				ctx->prev_trace.apdn_pre,
				ctx->prev_trace.mifdn_pre,
				ctx->prev_trace.early_pre,
				ctx->prev_trace.mif_req_pre,
				ctx->prev_trace.apdn_post,
				ctx->prev_trace.mifdn_post,
				ctx->prev_trace.early_post,
				ctx->prev_trace.wake_stat0,
				ctx->prev_trace.wake_stat1,
				ctx->prev_trace.flex_seq_status,
				ctx->prev_trace.flex_cur_seq0,
				ctx->prev_trace.flex_cur_seq1);
			zss_trace_print_ring("last progress", &ctx->prev_trace);
		} else {
			pr_info("last progress: none (cold boot or ramoops_tail cleared, magic=0x%08x head0=0x%08x; check /sys/fs/pstore/console-ramoops-0 for trace: lines)\n",
				ctx->prev_trace.magic, ctx->trace_head_word);
		}
	} else {
		pr_warn("ioremap_wc ramoops_tail (0x%lx) failed; binary trace disabled (printk trace still active)\n",
			ZUMA_TRACE_PA);
	}

	/* Power off requested unused PDs BEFORE apply_lpm_init (guarded) */
	if (pd_off && *pd_off && strcmp(pd_off, "none")) {
		ret = zss_pd_off_list(ctx, pd_off);
		if (ret)
			pr_warn("pd_off=\"%s\" completed with warnings/errors (%d)\n",
				pd_off, ret);
	}

	if (apply_lpm_init) {
		if (!ctx->pmureg_ready) {
			pr_warn("skipping apply_lpm_init: PMU regmap not ready\n");
		} else {
			ret = zss_run_seq(ctx, zumapro_lpm_init_seq,
					  ARRAY_SIZE(zumapro_lpm_init_seq), 0);
			ctx->lpm_init_applied = (ret == 0);
			pr_info("apply_lpm_init done (ret=%d)\n", ret);
		}
	}

	ctx->cpuhp_state = cpuhp_setup_state_nocalls(CPUHP_AP_ONLINE_DYN,
						     "zumapro-sys-sleep:cpuhp",
						     zss_cpuhp_online,
						     zss_cpuhp_offline);
	if (ctx->cpuhp_state < 0) {
		ret = ctx->cpuhp_state;
		pr_err("cpuhp_setup_state_nocalls failed: %d\n", ret);
		goto err_unmap;
	}

	ret = platform_driver_register(&zss_pm_driver);
	if (ret)
		goto err_cpuhp;

	ctx->pdev = platform_device_register_simple("zumapro-sys-sleep-pm",
						    PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(ctx->pdev)) {
		ret = PTR_ERR(ctx->pdev);
		platform_driver_unregister(&zss_pm_driver);
		goto err_cpuhp;
	}

	register_syscore(&zss_syscore);

	ctx->dbg_dir = debugfs_create_dir("zumapro-sys-sleep", NULL);
	if (!IS_ERR_OR_NULL(ctx->dbg_dir)) {
		debugfs_create_file("status", 0444, ctx->dbg_dir, NULL, &zss_status_fops);
		debugfs_create_file("pd_off", 0644, ctx->dbg_dir, NULL, &zss_pd_off_fops);
	}

	zss_hsi2_qch_log(ctx, "load");
	pr_info("loaded: enable=%u dry_run=%u pmureg_ready=%u cpuhp_cpd=%u flexpmu_dbg=%s defer_pad_release=%u lpm_init=%u trace_console=%u wdt=%s trace_mem=%s\n",
		enable, dry_run, ctx->pmureg_ready, cpu_inform_hotplug,
		ctx->flexpmu_va ? "FOUND" : "NOT_FOUND",
		defer_pad_release, ctx->lpm_init_applied, trace_console,
		ctx->wdt_va ? "READY" : "NONE",
		ctx->trace_va ? "RAMOOPS_TAIL" : "NONE");
	return 0;

err_cpuhp:
	cpuhp_remove_state_nocalls(ctx->cpuhp_state);
err_unmap:
	zss_unmap_all(ctx);
	return ret;
}

static void __exit zumapro_sys_sleep_exit(void)
{
	struct zss_ctx *ctx = &g_zss;

	zss_wdt_disarm(ctx);
	debugfs_remove_recursive(ctx->dbg_dir);
	unregister_syscore(&zss_syscore);
	platform_device_unregister(ctx->pdev);
	platform_driver_unregister(&zss_pm_driver);
	cpuhp_remove_state_nocalls(ctx->cpuhp_state);
	zss_unmap_all(ctx);
	pr_info("unloaded\n");
}

module_init(zumapro_sys_sleep_init);
module_exit(zumapro_sys_sleep_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Table-driven SYS_SLEEP (deep) syscore driver for Pixel 10a (zumapro)");
MODULE_AUTHOR("LinuxOnPixel deep-sleep project");
