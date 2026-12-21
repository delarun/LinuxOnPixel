#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Generate compact GPL-2.0 SYS_SLEEP PMUCAL register tables for zumapro from
Google's GPL flexpmu_cal_system_zuma.h (android-gs-tegu-6.1-android16).

What this generates:
  deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep-tables.h
    - zumapro_lpm_init_seq[]       (pmucal_lpm_init, with PMU domain guards)
    - zumapro_enter_sleep_seq[]    (enter_sleep, 3 entries)
    - zumapro_save_sleep_seq[]     (336 active SAVE_RESTORE/COND_SAVE_RESTORE;
                                    skips 223 diagnostic PMUCAL_READ entries)
    - zumapro_exit_sleep_seq[]     (28 exit_sleep entries excluding TOP_OUT)
    - zumapro_pad_release_bits[]   (6 TOP_OUT 0x3920 atomic bit indices)
    - zumapro_early_sleep_seq[]    (early_sleep, 9 entries)
    - zumapro_wakeup_stat_names[]  (stock-0.dts:14854-14860 ws-name tables)

Derived from:
  android.googlesource.com/kernel/google-modules/soc/gs
  branch android-gs-tegu-6.1-android16
  drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h (GPL-2.0-only)
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(
    ROOT,
    "ref/gs/drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h",
)
DST = os.path.join(
    ROOT,
    "modules/zumapro-sys-sleep/zumapro-sys-sleep-tables.h",
)

# Map non-always-on SYSREG/CMU bases in pmucal_lpm_init to their PMU *_STATUS
# register offset (from flexpmu_cal_local_zuma.h) so we NEVER touch a powered-off
# domain on mainline Linux where ABL/Linux may leave unused domains powered down.
DOMAIN_STATUS_BY_BASE = {
    0x29D00000: 0x1504,  # CPUCL1
    0x29D80000: 0x1704,  # CPUCL2
    0x1EE00000: 0x1A84,  # G3D CMU
    0x1EE20000: 0x1A84,  # G3D SYSREG
    0x19420000: 0x1D04,  # DPUB SYSREG
    0x19820000: 0x1D84,  # DPUF0 SYSREG
    0x19C20000: 0x1E04,  # DPUF1 SYSREG
    0x1A820000: 0x1E84,  # G2D SYSREG
    0x1D420000: 0x1F04,  # GDC SYSREG
    0x1D820000: 0x1F84,  # GSE SYSREG
    0x1D020000: 0x2004,  # MCSC SYSREG
    0x1A420000: 0x2084,  # MFC SYSREG
    0x1C420000: 0x2104,  # RGBP SYSREG
    0x1CC20000: 0x2184,  # TNR SYSREG
    0x1C820000: 0x2184,  # TNR/ISP sub SYSREG (guarded conservatively by TNR)
    0x16C20000: 0x2204,  # YUVP SYSREG
    0x19020000: 0x2284,  # AOC SYSREG
    0x20A00000: 0x2304,  # AUR CMU
    0x20A40000: 0x2304,  # AUR SYSREG
    0x1A620000: 0x2384,  # BW SYSREG
    0x1C020000: 0x2484,  # ISPFE SYSREG
    0x1A300000: 0x2504,  # TPU CMU
    0x1A320000: 0x2504,  # TPU SYSREG
    0x26020000: 0x2804,  # NOCL0 SYSREG
    0x26420000: 0x2884,  # NOCL1A SYSREG
    0x26820000: 0x2904,  # NOCL1B SYSREG
    0x26C20000: 0x2984,  # NOCL2AA SYSREG
    0x27020000: 0x2A04,  # NOCL2AB SYSREG
    0x11020000: 0x2A84,  # HSI0 SYSREG
    0x12020000: 0x2B04,  # HSI1 SYSREG
}

OP_MAP = {
    "PMUCAL_WRITE": "ZSS_OP_WRITE",
    "PMUCAL_COND_WRITE": "ZSS_OP_COND_WRITE",
    "PMUCAL_CLEAR_PEND": "ZSS_OP_CLEAR_PEND",
    "PMUCAL_SET_BIT_ATOMIC": "ZSS_OP_SET_BIT_ATOMIC",
    "PMUCAL_SAVE_RESTORE": "ZSS_OP_SAVE_RESTORE",
    "PMUCAL_COND_SAVE_RESTORE": "ZSS_OP_COND_SAVE_RESTORE",
}


def eval_u32(expr: str) -> int:
    expr = expr.strip()
    # Safe evaluation of simple hex/shift/or integer constants in header
    if not re.fullmatch(r"[0-9a-fA-FxX()<>|\s]+", expr):
        raise ValueError(f"Unexpected integer expression: {expr!r}")
    return eval(expr, {"__builtins__": None}, {}) & 0xFFFFFFFF


def parse_array(host_src: str, name: str):
    m = re.search(rf"struct pmucal_seq {name}\[\]\s*=\s*\{{(.*?)\}};", host_src, re.S)
    if not m:
        raise RuntimeError(f"Array {name} not found")
    rows = []
    for raw in re.findall(r"PMUCAL_SEQ_DESC\((.*?)\),\s*$", m.group(1), re.M):
        parts = [p.strip() for p in raw.split(",")]
        if len(parts) != 10:
            raise RuntimeError(f"Bad row in {name}: {raw}")
        acc, sfr, base, off, mask, val, cbase, coff, cmask, cval = parts
        rows.append(
            {
                "acc": acc,
                "sfr": sfr.strip('"'),
                "base": eval_u32(base),
                "off": eval_u32(off),
                "mask": eval_u32(mask),
                "val": eval_u32(val),
                "cbase": eval_u32(cbase),
                "coff": eval_u32(coff),
                "cmask": eval_u32(cmask),
                "cval": eval_u32(cval),
            }
        )
    return rows


def main() -> int:
    with open(SRC, "r", encoding="utf-8") as f:
        txt = f.read()
    host = txt.split("#else /* ACPM F/W side */")[0]

    lpm_init = parse_array(host, "pmucal_lpm_init")
    enter_sleep = parse_array(host, "enter_sleep")
    save_sleep_all = parse_array(host, "save_sleep")
    exit_sleep_all = parse_array(host, "exit_sleep")
    early_sleep = parse_array(host, "early_sleep")

    save_sleep = [r for r in save_sleep_all if r["acc"] != "PMUCAL_READ"]
    exit_sleep = []
    pad_release_bits = []
    for r in exit_sleep_all:
        if r["acc"] == "PMUCAL_SET_BIT_ATOMIC" and r["base"] == 0x15460000 and r["off"] == 0x3920:
            pad_release_bits.append(r["val"])
        else:
            exit_sleep.append(r)

    # For pmucal_lpm_init, upgrade writes to non-always-on domains to COND_WRITE
    # guarded by their PMU *_STATUS register bit 0 == 1.
    lpm_init_safe = []
    for r in lpm_init:
        r2 = dict(r)
        if r2["base"] in DOMAIN_STATUS_BY_BASE:
            r2["acc"] = "PMUCAL_COND_WRITE"
            r2["cbase"] = 0x15460000
            r2["coff"] = DOMAIN_STATUS_BY_BASE[r2["base"]]
            r2["cmask"] = 0x1
            r2["cval"] = 0x1
        lpm_init_safe.append(r2)

    # Collect unique MMIO bases needed (excluding 0x15460000 PMU_ALIVE, handled via regmap/pmu_va)
    def collect_bases(rows):
        out = set()
        for r in rows:
            if r["base"]:
                out.add(r["base"])
            if r["cbase"] and (
                r["acc"].startswith("PMUCAL_COND_") or r["acc"] == "PMUCAL_CLEAR_PEND"
            ):
                out.add(r["cbase"])
        return out

    sleep_bases = sorted(
        collect_bases(enter_sleep)
        | collect_bases(save_sleep)
        | collect_bases(exit_sleep)
        | collect_bases(early_sleep)
    )
    lpm_init_bases = sorted(collect_bases(lpm_init_safe))
    all_bases = sorted(set(sleep_bases) | set(lpm_init_bases))

    # Determine required mapping size per base PA
    base_max_off = {b: 0 for b in all_bases}
    for seq in (lpm_init_safe, enter_sleep, save_sleep, exit_sleep, early_sleep):
        for r in seq:
            if r["base"] in base_max_off:
                base_max_off[r["base"]] = max(base_max_off[r["base"]], r["off"] + 4)
            if r["cbase"] in base_max_off and (
                r["acc"].startswith("PMUCAL_COND_") or r["acc"] == "PMUCAL_CLEAR_PEND"
            ):
                base_max_off[r["cbase"]] = max(base_max_off[r["cbase"]], r["coff"] + 4)

    def page_round(sz: int) -> int:
        return ((sz + 0xFFF) // 0x1000) * 0x1000

    out = []
    out.append("/* SPDX-License-Identifier: GPL-2.0-only */")
    out.append("/*")
    out.append(" * Auto-generated SYS_SLEEP PMUCAL register tables for Google Tensor G4 (zumapro).")
    out.append(" *")
    out.append(" * Derived from Google's GPL-2.0-only kernel source (android-gs-tegu-6.1-android16):")
    out.append(" *   drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h")
    out.append(" *   drivers/soc/google/cal-if/zuma/flexpmu_cal_local_zuma.h")
    out.append(" *   stock-0.dts (exynos-pm wakeup_stats ws-name tables)")
    out.append(" *")
    out.append(" * Generated by deep-sleep/tools/gen-tables.py. Do not edit manually.")
    out.append(" */")
    out.append("#ifndef _ZUMAPRO_SYS_SLEEP_TABLES_H")
    out.append("#define _ZUMAPRO_SYS_SLEEP_TABLES_H")
    out.append("")
    out.append("#include <linux/types.h>")
    out.append("")
    out.append("enum zss_op {")
    out.append("\tZSS_OP_WRITE = 0,")
    out.append("\tZSS_OP_COND_WRITE,")
    out.append("\tZSS_OP_CLEAR_PEND,")
    out.append("\tZSS_OP_SET_BIT_ATOMIC,")
    out.append("\tZSS_OP_SAVE_RESTORE,")
    out.append("\tZSS_OP_COND_SAVE_RESTORE,")
    out.append("};")
    out.append("")
    out.append("struct zss_reg_step {")
    out.append("\tu8 op;")
    out.append("\tu32 base_pa;")
    out.append("\tu32 offset;")
    out.append("\tu32 mask;")
    out.append("\tu32 value;")
    out.append("\tu32 cond_base_pa;")
    out.append("\tu32 cond_offset;")
    out.append("\tu32 cond_mask;")
    out.append("\tu32 cond_value;")
    out.append("};")
    out.append("")
    out.append("struct zss_mmio_region {")
    out.append("\tu32 base_pa;")
    out.append("\tu32 size;")
    out.append("\tbool sleep_path;")
    out.append("};")
    out.append("")

    out.append("static const struct zss_mmio_region zumapro_mmio_regions[] = {")
    sleep_base_set = set(sleep_bases)
    for b in all_bases:
        if b == 0x15460000:
            continue  # PMU_ALIVE uses exynos_get_pmu_regmap()
        sz = page_round(base_max_off[b])
        is_sleep = "true" if b in sleep_base_set else "false"
        out.append(f"\t{{ 0x{b:08x}, 0x{sz:05x}, {is_sleep} }},")
    out.append("};")
    out.append("")

    def emit_seq(cname: str, rows):
        out.append(f"static const struct zss_reg_step {cname}[] = {{")
        for r in rows:
            op = OP_MAP[r["acc"]]
            # Strip unused cond fields for unconditional ops
            if r["acc"] in ("PMUCAL_WRITE", "PMUCAL_SAVE_RESTORE", "PMUCAL_SET_BIT_ATOMIC"):
                cb, co, cm, cv = 0, 0, 0, 0
            else:
                cb, co, cm, cv = r["cbase"], r["coff"], r["cmask"], r["cval"]
            out.append(
                f"\t{{ {op}, 0x{r['base']:08x}, 0x{r['off']:04x}, 0x{r['mask']:08x}, "
                f"0x{r['val']:08x}, 0x{cb:08x}, 0x{co:04x}, 0x{cm:08x}, 0x{cv:08x} }},"
                f" /* {r['sfr']} */"
            )
        out.append("};")
        out.append("")

    emit_seq("zumapro_enter_sleep_seq", enter_sleep)
    emit_seq("zumapro_save_sleep_seq", save_sleep)
    emit_seq("zumapro_exit_sleep_seq", exit_sleep)
    emit_seq("zumapro_early_sleep_seq", early_sleep)
    emit_seq("zumapro_lpm_init_seq", lpm_init_safe)

    out.append("static const u8 zumapro_pad_release_bits[] = {")
    out.append("\t" + ", ".join(str(b) for b in pad_release_bits) + ",")
    out.append("};")
    out.append("")

    ws0 = [
        "RTC_ALARM", "RTC_TICK", "TRTC_ALARM", "TRTC_TICK",
        "EINT", "EINT_FAR", "RESERVED6", "RESERVED7",
        "L1SUB_PCIE_GEN3_2L", "L1SUB_PCIE_GEN3_1L0", "L1SUB_PCIE_GEN3_1L1", "RESERVED11",
        "EXT_PCIE_GEN3_2L", "EXT_PCIE_GEN3_1L0", "EXT_PCIE_GEN3_1L1", "RESERVED15",
        "USB_REWA", "USBDP", "MMC_CARD", "TIMER",
        "CLUSTER0_CPU0_GIC", "CLUSTER0_CPU1_GIC", "CLUSTER0_CPU2_GIC", "CLUSTER0_CPU3_GIC",
        "CLUSTER1_CPU0_GIC", "CLUSTER1_CPU1_GIC", "CLUSTER1_CPU2_GIC", "CLUSTER1_CPU3_GIC",
        "CLUSTER2_CPU0_GIC", "RESERVED29", "RESERVED30", "RESERVED31",
    ]
    ws1 = [
        "RESERVED0", "RESERVED1", "USB20_PHY_FS_VMINUS", "USB20_PHY_FS_VPLUS",
        "MAILBOX_APM2AP", "MAILBOX_AOCA322AP", "MAILBOX_AOCF12AP", "MAILBOX_AOCP62AP",
        "MAILBOX_DBGCORE2AP", "MAILBOX_AUR02AP", "MAILBOX_AUR12AP", "MAILBOX_AUR22AP",
        "MAILBOX_AUR32AP", "MAILBOX_AURMCUNS42AP", "MAILBOX_AURMCUTZ2AP", "MAILBOX_AURCORE02AP",
        "MAILBOX_AURCORE12AP", "MAILBOX_AURCORE22AP", "VGPIO2PMU_EINT", "WAKEUP_SPARE0",
        "WAKEUP_SPARE1", "WAKEUP_SPARE2", "WAKEUP_SPARE3", "WAKEUP_SFR_SPARE0",
        "WAKEUP_SFR_SPARE1", "WAKEUP_SFR_SPARE2", "WAKEUP_SFR_SPARE3", "INTREQ_PCIE_GEN3_2L",
        "INTREQ_PCIE_GEN3_1L0", "INTREQ_PCIE_GEN3_1L1", "RESERVED30", "RESERVED31",
    ]
    out.append("static const char * const zumapro_wakeup_stat0_names[32] = {")
    for s in ws0:
        out.append(f'\t"{s}",')
    out.append("};")
    out.append("")
    out.append("static const char * const zumapro_wakeup_stat1_names[32] = {")
    for s in ws1:
        out.append(f'\t"{s}",')
    out.append("};")
    out.append("")
    out.append("#endif /* _ZUMAPRO_SYS_SLEEP_TABLES_H */")
    out.append("")

    os.makedirs(os.path.dirname(DST), exist_ok=True)
    with open(DST, "w", encoding="utf-8") as f:
        f.write("\n".join(out))

    print(
        f"Generated {DST}: enter={len(enter_sleep)}, save={len(save_sleep)}, "
        f"exit={len(exit_sleep)} (+{len(pad_release_bits)} pad bits), "
        f"early={len(early_sleep)}, lpm_init={len(lpm_init_safe)}, "
        f"mmio_regions={len(all_bases) - 1}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
