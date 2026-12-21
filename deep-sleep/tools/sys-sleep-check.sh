#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Staged verification helper for Pixel 10a (stallion / zumapro) SYS_SLEEP
# bring-up (deep-sleep/REPORT.md + TASK-2/3/4/5).
#
# Run ON THE PHONE (never writes to any block device or other partition).
# Safe by default: never enters live SYS_SLEEP unless explicitly passed
# --stage 3-psci-probe or --stage 3-live AND all safety preconditions pass.
#
# IMPORTANT: Every WDT or Power-hold reset decrements slot-retry-count:b (max 3).
#            Check/reset `fastboot --set-active=b` before running live tests!
#
# Recommended detached launch for Stage 3B-3 (after Patch 0006):
#   # 1. Unload Wi-Fi (NEVER unload pcie_gs201!) and camera ISPFE drivers:
#   modprobe -r brcmfmac_wcc brcmfmac
#   modprobe -r gs201_csis phy_gs201_mipi_dcphy_rx
#   # 2. Set gs_decon.screen_off=2 BEFORE turning display off (DPMS off):
#   echo 2 > /sys/module/gs_decon/parameters/screen_off
#   #    (turn screen off via DPMS / compositor so trigger_masked=1, panel_asleep=1)
#   # 3. Launch detached:
#   systemd-run --unit=sys-sleep-3b3 \
#     /bin/bash /usr/local/lib/linuxonpixel/sys-sleep-check.sh \
#       --stage 3-live --sec 30 --wake stock --wdt 65 --pd-off ispfe,mfc,rgbp
#
# Usage:
#   bash sys-sleep-check.sh --stage 0                          # Read-only probe + power baseline
#   bash sys-sleep-check.sh --stage 1 [--sec 30]               # Verify Patch 0001+0002+0005 in s2idle (0 SMC -22)
#   bash sys-sleep-check.sh --stage 3-blocked                  # Stage 3A: enable=0 -> expect -EPERM
#   bash sys-sleep-check.sh --stage 3-dryrun                   # Stage 3A: enable=1 dry_run=1 -> expect -ECANCELED (336/336)
#   bash sys-sleep-check.sh --stage 3-psci-probe [--sec 15] [--wdt 45] [--force-tty]
#   bash sys-sleep-check.sh --stage 3-live [--sec 30] [--wake stock|narrow] [--wdt 65] \
#                                          [--pd-off ispfe,mfc,rgbp] [--mod /run/zumapro-sys-sleep.ko] [--force-tty]
#   bash sys-sleep-check.sh --stage pstore                     # Inspect console-ramoops-0 + PSCI/ACPM logs
set -euo pipefail

STAGE="0"
SLEEP_SEC="${SLEEP_SEC:-30}"
WAKE_PROFILE="stock"
WDT_SEC="${WDT_SEC:-}"
PD_OFF="${PD_OFF:-ispfe,mfc,rgbp}"
MOD_PATH="${MOD_PATH:-/run/zumapro-sys-sleep.ko}"
FORCE_TTY=0
IGNORE_DISPLAY=0
LOG_DIR="/var/log/linuxonpixel"
mkdir -p "$LOG_DIR"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage)          STAGE="$2"; shift 2 ;;
        --sec)            SLEEP_SEC="$2"; shift 2 ;;
        --wake)           WAKE_PROFILE="$2"; shift 2 ;;
        --wdt)            WDT_SEC="$2"; shift 2 ;;
        --pd-off)         PD_OFF="$2"; shift 2 ;;
        --mod)            MOD_PATH="$2"; shift 2 ;;
        --force-tty)      FORCE_TTY=1; shift ;;
        --ignore-display) IGNORE_DISPLAY=1; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

# Default WDT timeout: 45s for 3-psci-probe, 65s (or SLEEP_SEC+35, max 80s) for 3-live
if [[ -z "$WDT_SEC" ]]; then
    if [[ "$STAGE" == "3-psci-probe" ]]; then
        WDT_SEC=45
    elif [[ "$STAGE" == "3-live" ]]; then
        WDT_SEC=$((SLEEP_SEC + 35))
        if [[ "$WDT_SEC" -gt 80 ]]; then
            WDT_SEC=80
        fi
    else
        WDT_SEC=0
    fi
fi

ts=$(date +%Y%m%d-%H%M%S)
LOG="$LOG_DIR/sys-sleep-stage${STAGE}-${ts}.log"
exec > >(tee -a "$LOG") 2>&1

kmsg() {
    echo "sys-sleep-check: $*" > /dev/kmsg 2>/dev/null || true
}

echo "=== Pixel 10a SYS_SLEEP check: stage=$STAGE wake=$WAKE_PROFILE sec=$SLEEP_SEC wdt=${WDT_SEC}s pd_off=$PD_OFF ts=$ts ==="
echo "uname: $(uname -a)"

# Post-reset pstore + ramoops_tail + PSCI/ACPM reader
if [[ "$STAGE" == "pstore" ]]; then
    echo "=== Post-reset pstore / console-ramoops / ramoops_tail inspection ==="
    echo "--- Binary breadcrumb (ramoops_tail 0xfd7fe000 + 0x800) ---"
    if [[ -r /sys/kernel/debug/zumapro-sys-sleep/status ]]; then
        grep -E '^(flexpmu_dbg=|pds:|nocl2aa:|prev_trace:|cur_trace:|  pre|  wake|  ring)' /sys/kernel/debug/zumapro-sys-sleep/status || true
    else
        echo "NOTE: zumapro-sys-sleep.ko is not loaded yet."
        echo "      Load strictly read-only to decode ramoops_tail 0xfd7fe000:"
        echo "        insmod $MOD_PATH pd_off=none"
        echo "        dmesg | grep 'zumapro-sys-sleep:.*last progress'"
    fi
    dmesg | grep -E 'zumapro-sys-sleep:.*last progress' | tail -n 10 || true

    echo "--- /sys/fs/pstore ---"
    if [[ ! -d /sys/fs/pstore ]]; then
        echo "No /sys/fs/pstore directory (mount -t pstore pstore /sys/fs/pstore?)"
        exit 1
    fi
    ls -la /sys/fs/pstore
    CONSOLE_LOG=$(ls -1 /sys/fs/pstore/console-ramoops* 2>/dev/null | head -n 1 || true)
    if [[ -z "$CONSOLE_LOG" ]]; then
        echo "No console-ramoops-* file found in /sys/fs/pstore."
        exit 0
    fi
    COPY="$LOG_DIR/pstore-console-${ts}.log"
    cp "$CONSOLE_LOG" "$COPY"
    echo "Saved full console-ramoops copy to: $COPY ($(wc -l < "$COPY") lines)"

    echo "--- ABL Reset Reason, Slot Retries, PSCI Breadcrumbs & ACPM Log ---"
    grep -nE '\[PRE\] RST_STAT:|\[PRE\] Reboot reason:|Reboot reason:|slot data [ab]:|AB Decision:|PSCI Breadcrumbs|Core[0-7]: 0000|Core0 is off|SEQ_STAT|pdn_err|wait_val|PMLK|ent_soc|ent_cpd|\[LNXDBG\]|\[PSTORE\]|No kernel logs' "$COPY" | tail -n 60 || true

    echo "--- Key SYS_SLEEP / cpuhp / pd_off / NOCL2AA / trace: / PM lines ---"
    grep -nE 'sys-sleep-check:|zumapro-sys-sleep:|PM: suspend|Disabling non-boot CPUs|Enabling non-boot CPUs|psci: CPU|SMC failed|Internal error:|Unable to handle|BUG:|Kernel panic|Watchdog|ufs|EXT4-fs error' "$COPY" | tail -n 100 || true
    exit 0
fi

# Hard safety preconditions for all active stages
ROOT_SRC=$(findmnt -n -o SOURCE /)
echo "root: $ROOT_SRC"
if [[ "$ROOT_SRC" == /dev/nbd* ]]; then
    echo "STOP: root is on NBD ($ROOT_SRC); suspend would break rootfs!"
    exit 1
fi

UFS_SPM=$(cat /sys/devices/platform/soc*/13200000.ufs/spm_lvl 2>/dev/null || echo "MISSING")
echo "UFS spm_lvl: $UFS_SPM"
if [[ "$STAGE" != "0" && "$UFS_SPM" != "5" ]]; then
    echo "STOP: UFS spm_lvl=$UFS_SPM (must be 5)"
    exit 1
fi

echo "mem_sleep: $(cat /sys/power/mem_sleep)"
echo "online CPUs: $(cat /sys/devices/system/cpu/online)"
echo "suspend_stats: success=$(cat /sys/power/suspend_stats/success) fail=$(cat /sys/power/suspend_stats/fail)"
echo "battery:"
for ps in /sys/class/power_supply/*; do
    [[ -r "$ps/current_now" ]] || continue
    echo "  $(basename "$ps"): status=$(cat "$ps/status" 2>/dev/null) current_now=$(cat "$ps/current_now") uA voltage_now=$(cat "$ps/voltage_now" 2>/dev/null) uV"
done

count_smc_err() {
    dmesg | grep -c 'tensor_sec_reg_write(): SMC failed:' || true
}

check_kernel_health() {
    local ufs_err ext4_err oops_err smc_err
    ufs_err=$(dmesg | grep -cE 'link startup failed|Host init failed|ufshcd_err_handler' || true)
    ext4_err=$(dmesg | grep -cE 'EXT4-fs error|emergency_ro' || true)
    oops_err=$(dmesg | grep -cE 'Internal error:|Unable to handle kernel|BUG:|RCU.*stall' || true)
    smc_err=$(count_smc_err)
    echo "health: ufs_err=$ufs_err ext4_err=$ext4_err oops=$oops_err smc_write_err=$smc_err"
    if [[ "$ufs_err" -gt 0 || "$ext4_err" -gt 0 || "$oops_err" -gt 0 ]]; then
        echo "STOP: kernel health error detected!"
        return 1
    fi
}

check_clean_boot_no_modem_wifi() {
    if lsmod | grep -qE '^(cpif|pcie_gs201_cp|s5100|mif_sleep)\b'; then
        echo "STOP: modem modules are loaded (cpif rejects suspend once CP was stopped)."
        echo "      Reboot into a clean boot without starting the modem."
        exit 1
    fi
    if dmesg | grep -qE 'modem_suspend.*returns -16|cpif:.*cp_state'; then
        echo "STOP: modem was active earlier in this boot; reboot without starting modem."
        exit 1
    fi
    # NOTE: Do NOT require unloading pcie_gs201 (unloading it crashes the kernel
    # in irq_migrate_all_off_this_cpu during CPU offline); only Wi-Fi drivers.
    if lsmod | grep -qE '^(brcmfmac_wcc|brcmfmac)\b'; then
        echo "STOP: Wi-Fi modules are still loaded. Unload first (keep pcie_gs201 loaded!):"
        echo "      modprobe -r brcmfmac_wcc brcmfmac"
        exit 1
    fi
}

check_camera_drivers_for_ispfe() {
    if [[ ",$PD_OFF," == *",ispfe,"* ]]; then
        if lsmod | grep -qE '^(gs201_csis|phy_gs201_mipi_dcphy_rx)\b'; then
            echo "STOP: ISPFE camera drivers are still bound (module will refuse pd_off=ispfe)."
            echo "      Unload them first:"
            echo "        modprobe -r gs201_csis phy_gs201_mipi_dcphy_rx"
            exit 1
        fi
    fi
}

check_display_idle() {
    if [[ -w /sys/module/gs_decon/parameters/screen_off ]]; then
        echo 2 > /sys/module/gs_decon/parameters/screen_off || true
    fi
    if [[ -r /sys/module/gs_decon/parameters/screen_off ]]; then
        echo "gs_decon.screen_off=$(cat /sys/module/gs_decon/parameters/screen_off)"
    fi
    if [[ -r /sys/module/gs_decon/parameters/self_refresh ]]; then
        echo "gs_decon.self_refresh=$(cat /sys/module/gs_decon/parameters/self_refresh)"
    fi

    local stats_file
    stats_file=$(ls -1 /sys/devices/platform/soc*/19470000.display-controller/stats 2>/dev/null | head -n 1 || true)
    if [[ -z "$stats_file" ]]; then
        echo "gs-decon stats: not present (gs_decon not bound)"
        return 0
    fi

    local tm pa fc1 fc2
    tm=$(awk '$1=="trigger_masked"{print $2}' "$stats_file")
    pa=$(awk '$1=="panel_asleep"{print $2}' "$stats_file")
    fc1=$(awk '$1=="frame_count"{print $2}' "$stats_file")
    sleep 0.25
    fc2=$(awk '$1=="frame_count"{print $2}' "$stats_file")
    echo "gs-decon: trigger_masked=${tm:-?} panel_asleep=${pa:-?} frame_count=${fc1:-?}->${fc2:-?}"

    if [[ "${tm:-0}" != "1" || "${fc1:-0}" != "${fc2:-1}" ]]; then
        echo "STOP: DECON trigger is NOT masked (DPUF0 DMA is still fetching frames through NOCL2AA!)."
        echo "      Note: gs_decon.screen_off=2 only takes effect on DPMS ON -> OFF transition."
        echo "      Turn display off via compositor/DPMS now and re-run (or pass --ignore-display)."
        if [[ "$IGNORE_DISPLAY" -eq 0 ]]; then
            exit 1
        fi
    fi
    if [[ "${pa:-0}" != "1" ]]; then
        echo "WARN: trigger_masked=1 (DPUF0 DMA stopped), but panel_asleep=${pa:-0} (expected 1 with screen_off=2 + DPMS off)."
    fi
}

require_detached() {
    local hint="$1"
    if [[ "$FORCE_TTY" -eq 0 && ( -t 0 || -n "${SSH_CONNECTION:-}" ) && -z "${INVOCATION_ID:-}" ]]; then
        echo "STOP: run $STAGE detached via systemd-run (SSH drops during sleep):"
        echo "  $hint"
        echo "  (or pass --force-tty if on serial console)"
        exit 1
    fi
}

P_MOD=/sys/module/zumapro_sys_sleep/parameters
CS_SAVED=""

restore_safe_state() {
    echo s2idle > /sys/power/mem_sleep 2>/dev/null || true
    if [[ -d "$P_MOD" ]]; then
        echo 0 > "$P_MOD/enable" 2>/dev/null || true
        echo 1 > "$P_MOD/dry_run" 2>/dev/null || true
        echo 0 > "$P_MOD/wdt_timeout" 2>/dev/null || true
        echo 4 > "$P_MOD/cpu_inform_val" 2>/dev/null || true
        echo 0 > "$P_MOD/skip_enter_seq" 2>/dev/null || true
        echo 0 > "$P_MOD/skip_wake_masks" 2>/dev/null || true
        echo 0 > "$P_MOD/skip_save_restore" 2>/dev/null || true
        echo 0 > "$P_MOD/eint_mask_override" 2>/dev/null || true
    fi
    rtcwake -m disable >/dev/null 2>&1 || true
    if [[ -n "$CS_SAVED" ]]; then
        echo "$CS_SAVED" > /sys/module/printk/parameters/console_suspend 2>/dev/null || true
    fi
}

case "$STAGE" in
    0)
        echo "=== Stage 0: Read-only probe ==="
        if [[ -r /sys/kernel/debug/zumapro-sys-sleep-probe/report ]]; then
            cat /sys/kernel/debug/zumapro-sys-sleep-probe/report
        else
            echo "NOTE: zumapro-sys-sleep-probe.ko not loaded yet."
            echo "Load with: insmod /run/zumapro-sys-sleep-probe.ko"
        fi
        check_kernel_health
        ;;

    1)
        echo "=== Stage 1: Verify PMU regmap + EINT wake masks in s2idle (expect 0 new SMC -22) ==="
        grep -q '\[s2idle\]' /sys/power/mem_sleep || { echo "STOP: mem_sleep is not s2idle"; exit 1; }
        [[ -w /sys/class/rtc/rtc0/wakealarm ]] || { echo "STOP: no RTC wakealarm"; exit 1; }
        smc_before=$(count_smc_err)
        echo 0 > /sys/class/rtc/rtc0/wakealarm
        rtcwake -m no -s "$SLEEP_SEC"
        sync
        echo "Entering s2idle for ${SLEEP_SEC}s (smc_write_err before=$smc_before)..."
        kmsg "stage1 s2idle start sec=$SLEEP_SEC"
        echo mem > /sys/power/state
        sleep 2
        smc_after=$(count_smc_err)
        echo "Post-s2idle suspend_stats: success=$(cat /sys/power/suspend_stats/success) fail=$(cat /sys/power/suspend_stats/fail)"
        echo "SMC write errors delta: $((smc_after - smc_before)) (expected: 0 after Patch 0005)"
        if [[ -r /sys/kernel/debug/zumapro-sys-sleep-probe/report ]]; then
            grep -E 'EINT_WAKEUP_MASK|Unmasked|BLOCKED|OK \(val=' /sys/kernel/debug/zumapro-sys-sleep-probe/report || true
        fi
        check_kernel_health
        if [[ "$((smc_after - smc_before))" -gt 0 ]]; then
            echo "FAIL: SMC write errors still occurring (apply Patch 0005 before 3B!)"
            exit 1
        fi
        ;;

    3-blocked|3-dryrun)
        echo "=== Stage 3A ($STAGE): deep path test without entering PSCI SYSTEM_SUSPEND ==="
        [[ -r /sys/kernel/debug/zumapro-sys-sleep/status ]] || {
            echo "STOP: zumapro-sys-sleep.ko not loaded (insmod $MOD_PATH pd_off=none)"
            exit 1
        }
        check_clean_boot_no_modem_wifi
        trap restore_safe_state EXIT
        CS_SAVED=$(cat /sys/module/printk/parameters/console_suspend)
        echo N > /sys/module/printk/parameters/console_suspend

        echo 0 > "$P_MOD/wdt_timeout"
        echo 4 > "$P_MOD/cpu_inform_val"
        echo 1 > "$P_MOD/cpu_inform_hotplug"
        echo 0 > "$P_MOD/skip_enter_seq"
        echo 0 > "$P_MOD/skip_wake_masks"
        echo 0 > "$P_MOD/skip_save_restore"
        echo 1 > "$P_MOD/trace_console"
        if [[ "$STAGE" == "3-blocked" ]]; then
            echo 0 > "$P_MOD/enable"
            echo 1 > "$P_MOD/dry_run"
        else
            echo 1 > "$P_MOD/dry_run"
            echo 1 > "$P_MOD/enable"
        fi
        smc_before=$(count_smc_err)
        echo 0 > /sys/class/rtc/rtc0/wakealarm
        rtcwake -m no -s 40
        sync
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        kmsg "stage $STAGE start"
        echo deep > /sys/power/mem_sleep
        set +e
        echo mem > /sys/power/state
        rc=$?
        set -e
        restore_safe_state
        trap - EXIT
        smc_after=$(count_smc_err)
        echo "rc=$rc (3-blocked expects 1/EPERM; 3-dryrun expects 1/ECANCELED) online=$(cat /sys/devices/system/cpu/online)"
        echo "SMC write errors delta: $((smc_after - smc_before))"
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        dmesg | grep 'zumapro-sys-sleep:' | tail -n 30
        check_kernel_health
        ;;

    3-psci-probe)
        echo "=== Stage 3B-1b: PSCI SYSTEM_SUSPEND probe WITH live wake masks (CPU_INFORM=0, skip_enter=1, wdt=${WDT_SEC}s) ==="
        [[ -r /sys/kernel/debug/zumapro-sys-sleep/status ]] || {
            echo "STOP: zumapro-sys-sleep.ko not loaded"
            exit 1
        }
        grep -q 'pmureg_ready=1' /sys/kernel/debug/zumapro-sys-sleep/status || {
            echo "STOP: pmureg_ready!=1 (Patch 0001 missing)"
            exit 1
        }
        if [[ "$WDT_SEC" -gt 80 ]]; then
            echo "STOP: --wdt $WDT_SEC exceeds hardware max 80s"
            exit 2
        fi
        if [[ "$WDT_SEC" -gt 0 && "$WDT_SEC" -lt $((SLEEP_SEC + 15)) ]]; then
            echo "STOP: --wdt ($WDT_SEC s) must be >= --sec + 15 ($((SLEEP_SEC + 15)) s) so RTC fires before WDT"
            exit 2
        fi
        check_clean_boot_no_modem_wifi
        require_detached "systemd-run --unit=sys-sleep-3b1b /bin/bash $0 --stage 3-psci-probe --sec $SLEEP_SEC --wdt $WDT_SEC"

        trap restore_safe_state EXIT
        CS_SAVED=$(cat /sys/module/printk/parameters/console_suspend)
        echo N > /sys/module/printk/parameters/console_suspend
        sysctl -w kernel.panic=10 kernel.sysrq=1 >/dev/null || true

        smc_before=$(count_smc_err)
        echo 0 > /sys/class/rtc/rtc0/wakealarm
        rtcwake -m no -s "$SLEEP_SEC"

        echo 0x0011d0bf > "$P_MOD/wakeup_int_en0"
        echo 0x000401f0 > "$P_MOD/wakeup_int_en1"
        echo 0 > "$P_MOD/eint_mask_override"
        echo 0 > "$P_MOD/cpu_inform_val"
        echo 1 > "$P_MOD/cpu_inform_hotplug"
        echo 1 > "$P_MOD/skip_enter_seq"
        echo 0 > "$P_MOD/skip_wake_masks"
        echo 1 > "$P_MOD/skip_save_restore"
        echo 1 > "$P_MOD/trace_console"
        echo "$WDT_SEC" > "$P_MOD/wdt_timeout"
        echo 1 > "$P_MOD/enable"
        echo 0 > "$P_MOD/dry_run"

        echo "Pre-probe status:"
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        kmsg "stage 3-psci-probe entering PSCI SYSTEM_SUSPEND inform=0 wake=0x11d0bf/0x401f0 sec=$SLEEP_SEC wdt=${WDT_SEC}s"
        sync
        sleep 1

        t0=$(date +%s)
        echo deep > /sys/power/mem_sleep
        set +e
        echo mem > /sys/power/state
        rc=$?
        set -e
        t1=$(date +%s)

        restore_safe_state
        trap - EXIT

        sleep 2
        smc_after=$(count_smc_err)
        echo "=== Returned from 3B-1b PSCI probe: rc=$rc wall_dt=$((t1 - t0))s online=$(cat /sys/devices/system/cpu/online) ==="
        kmsg "stage 3-psci-probe returned rc=$rc dt=$((t1 - t0))s"
        echo "SMC write errors delta: $((smc_after - smc_before))"
        echo "Post-probe status:"
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        dmesg | grep 'zumapro-sys-sleep:' | tail -n 30
        check_kernel_health
        ;;

    3-live)
        echo "=== Stage 3B-3: LIVE SYS_SLEEP (sec=${SLEEP_SEC}s, profile=$WAKE_PROFILE, wdt=${WDT_SEC}s, pd_off=$PD_OFF) ==="
        if [[ "$WDT_SEC" -gt 80 ]]; then
            echo "STOP: --wdt $WDT_SEC exceeds hardware max 80s"
            exit 2
        fi
        if [[ "$WDT_SEC" -gt 0 && "$WDT_SEC" -lt $((SLEEP_SEC + 15)) ]]; then
            echo "STOP: --wdt ($WDT_SEC s) must be >= --sec + 15 ($((SLEEP_SEC + 15)) s) so RTC fires before WDT"
            exit 2
        fi
        check_clean_boot_no_modem_wifi
        check_camera_drivers_for_ispfe
        check_display_idle
        require_detached "systemd-run --unit=sys-sleep-3b3 /bin/bash $0 --stage 3-live --sec $SLEEP_SEC --wake $WAKE_PROFILE --wdt $WDT_SEC --pd-off $PD_OFF"

        [[ -w /sys/class/rtc/rtc0/wakealarm ]] || { echo "STOP: no RTC wakealarm"; exit 1; }

        # Load module with apply_lpm_init=1 and pd_off=... if not loaded yet
        if [[ ! -r /sys/kernel/debug/zumapro-sys-sleep/status ]]; then
            [[ -r "$MOD_PATH" ]] || { echo "STOP: module not loaded and $MOD_PATH not found"; exit 1; }
            echo "Loading $MOD_PATH apply_lpm_init=1 pd_off=$PD_OFF ..."
            insmod "$MOD_PATH" apply_lpm_init=1 pd_off="$PD_OFF"
        else
            if [[ -n "$PD_OFF" && "$PD_OFF" != "none" && -w /sys/kernel/debug/zumapro-sys-sleep/pd_off ]]; then
                echo "Ensuring requested PDs are powered off via debugfs pd_off: $PD_OFF"
                echo "$PD_OFF" > /sys/kernel/debug/zumapro-sys-sleep/pd_off
            fi
        fi

        grep -q 'pmureg_ready=1' /sys/kernel/debug/zumapro-sys-sleep/status || {
            echo "STOP: pmureg_ready!=1 (Patch 0001 missing)"
            exit 1
        }
        grep -q 'flexpmu_dbg=FOUND' /sys/kernel/debug/zumapro-sys-sleep/status || {
            echo "STOP: flexpmu_dbg!=FOUND (cannot distinguish real SYS_SLEEP from early wakeup)"
            exit 1
        }
        if grep -q 'lpm_init=0' /sys/kernel/debug/zumapro-sys-sleep/status; then
            echo "WARN: lpm_init=0 (TCXO_DURATION=0x0 vs stock 0x66c!). Reload with apply_lpm_init=1."
        fi

        echo "--- Power-domain table (/sys/kernel/debug/zumapro-sys-sleep/pd_off) ---"
        cat /sys/kernel/debug/zumapro-sys-sleep/pd_off
        if [[ -n "$PD_OFF" && "$PD_OFF" != "none" ]]; then
            IFS=',' read -r -a pd_arr <<< "$PD_OFF"
            for pd in "${pd_arr[@]}"; do
                [[ -n "$pd" && "$pd" != "none" ]] || continue
                if ! grep -Eq "^${pd}[[:space:]]+status=OFF" /sys/kernel/debug/zumapro-sys-sleep/pd_off; then
                    echo "STOP: domain '$pd' is NOT OFF! Check dmesg (Patch 0006 installed? bound driver unloaded?)."
                    dmesg | grep 'zumapro-sys-sleep: pd_off:' | tail -n 15
                    exit 1
                fi
            done
        fi

        # Configure wake mask profile
        case "$WAKE_PROFILE" in
            narrow)
                echo 0x00000011 > "$P_MOD/wakeup_int_en0"
                echo 0x00040010 > "$P_MOD/wakeup_int_en1"
                echo 0xfffbffff > "$P_MOD/eint_mask0"
                echo 0xffffffff > "$P_MOD/eint_mask1"
                echo 1 > "$P_MOD/eint_mask_override"
                ;;
            stock)
                # Stock zumapro masks + bit 18 (VGPIO2PMU_EINT) for s2mpg14-rtc safety
                echo 0x0001d0bf > "$P_MOD/wakeup_int_en0"
                echo 0x000401f0 > "$P_MOD/wakeup_int_en1"
                echo 0 > "$P_MOD/eint_mask_override"
                ;;
            *)
                echo "STOP: unknown --wake profile '$WAKE_PROFILE' (use stock|narrow)"
                exit 2
                ;;
        esac

        trap restore_safe_state EXIT
        CS_SAVED=$(cat /sys/module/printk/parameters/console_suspend)
        echo N > /sys/module/printk/parameters/console_suspend
        sysctl -w kernel.panic=10 kernel.sysrq=1 >/dev/null || true

        smc_before=$(count_smc_err)
        echo 0 > /sys/class/rtc/rtc0/wakealarm
        rtcwake -m no -s "$SLEEP_SEC"
        echo "RTC wakealarm armed: $(cat /sys/class/rtc/rtc0/wakealarm) (now=$(date +%s), +${SLEEP_SEC}s)"

        echo 4 > "$P_MOD/cpu_inform_val"
        echo 1 > "$P_MOD/cpu_inform_hotplug"
        echo 0 > "$P_MOD/skip_enter_seq"
        echo 0 > "$P_MOD/skip_wake_masks"
        echo 0 > "$P_MOD/skip_save_restore"
        echo 1 > "$P_MOD/trace_console"
        echo "$WDT_SEC" > "$P_MOD/wdt_timeout"
        echo 1 > "$P_MOD/enable"
        echo 0 > "$P_MOD/dry_run"

        echo "Pre-sleep status:"
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        kmsg "stage 3-live entering SYS_SLEEP profile=$WAKE_PROFILE sec=$SLEEP_SEC wdt=${WDT_SEC}s pd_off=$PD_OFF"
        sync
        sleep 1

        t0=$(date +%s)
        echo deep > /sys/power/mem_sleep
        set +e
        echo mem > /sys/power/state
        rc=$?
        set -e
        t1=$(date +%s)

        restore_safe_state
        trap - EXIT

        sleep 2
        smc_after=$(count_smc_err)
        echo "=== Returned from SYS_SLEEP: rc=$rc wall_dt=$((t1 - t0))s online=$(cat /sys/devices/system/cpu/online) ==="
        kmsg "stage 3-live returned rc=$rc dt=$((t1 - t0))s"
        echo "Post-sleep suspend_stats: success=$(cat /sys/power/suspend_stats/success) fail=$(cat /sys/power/suspend_stats/fail)"
        echo "SMC write errors delta: $((smc_after - smc_before))"
        echo "Post-sleep status:"
        cat /sys/kernel/debug/zumapro-sys-sleep/status

        enter_line=$(dmesg | grep 'zumapro-sys-sleep: entering SYS_SLEEP' | tail -n 1 || true)
        echo "Last enter line: $enter_line"
        if [[ -n "$enter_line" && "$enter_line" != *"cl1=0 cl2=0"* ]]; then
            echo "WARN: CL1/CL2 were NOT both 0 before PSCI! Check cpuhp CPD logs."
        fi

        apdn_d=$(sed -n 's/.*apdn_delta=\([0-9]*\).*/\1/p' /sys/kernel/debug/zumapro-sys-sleep/status)
        mifdn_d=$(sed -n 's/.*mifdn_delta=\([0-9]*\).*/\1/p' /sys/kernel/debug/zumapro-sys-sleep/status)
        if [[ "${apdn_d:-0}" -gt 0 && "${mifdn_d:-0}" -gt 0 ]]; then
            echo "VERDICT: REAL SYS_SLEEP CONFIRMED (AP + MIF powered down: apdn_delta=$apdn_d mifdn_delta=$mifdn_d)"
        elif [[ "${apdn_d:-0}" -gt 0 ]]; then
            echo "VERDICT: PARTIAL SYS_SLEEP (AP down apdn_delta=$apdn_d, MIF blocked mifdn_delta=0; check mif_req)"
        else
            echo "VERDICT: EARLY WAKEUP (apdn_delta=0 — returned from PSCI without AP power-down; check wakeup_stat/dmesg)"
        fi

        echo "Post-sleep battery:"
        for ps in /sys/class/power_supply/*; do
            [[ -r "$ps/current_now" ]] || continue
            echo "  $(basename "$ps"): status=$(cat "$ps/status" 2>/dev/null) current_now=$(cat "$ps/current_now") uA"
        done
        dmesg | grep 'zumapro-sys-sleep:' | tail -n 40
        check_kernel_health
        ;;

    *)
        echo "Unknown stage: $STAGE (use 0, 1, 3-blocked, 3-dryrun, 3-psci-probe, 3-live, pstore)" >&2
        exit 2
        ;;
esac

echo "=== Done: log saved to $LOG ==="
