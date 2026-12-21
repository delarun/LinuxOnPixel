#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Staged verification helper for Pixel 10a (stallion / zumapro) SYS_SLEEP
# bring-up (deep-sleep/REPORT.md).
#
# Run ON THE PHONE (never writes to any block device or other partition).
# Safe by default: never enters deep sleep unless explicitly passed
# --stage 3-live AND RTC wakealarm is verified.
#
# Usage:
#   bash sys-sleep-check.sh --stage 0         # Read-only probe + power baseline
#   bash sys-sleep-check.sh --stage 1         # Verify Patch 0001+0002 in s2idle
#   bash sys-sleep-check.sh --stage 3-dryrun  # Test zumapro-sys-sleep dry_run=1
#   bash sys-sleep-check.sh --stage 3-live    # Single 45s RTC-woken SYS_SLEEP
set -euo pipefail

STAGE="0"
SLEEP_SEC="${SLEEP_SEC:-45}"
LOG_DIR="/var/log/linuxonpixel"
mkdir -p "$LOG_DIR"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage) STAGE="$2"; shift 2 ;;
        --sec)   SLEEP_SEC="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

ts=$(date +%Y%m%d-%H%M%S)
LOG="$LOG_DIR/sys-sleep-stage${STAGE}-${ts}.log"
exec > >(tee -a "$LOG") 2>&1

echo "=== Pixel 10a SYS_SLEEP check: stage=$STAGE ts=$ts ==="
echo "uname: $(uname -a)"

# Hard safety preconditions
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
echo "suspend_stats: success=$(cat /sys/power/suspend_stats/success) fail=$(cat /sys/power/suspend_stats/fail)"
echo "battery:"
for ps in /sys/class/power_supply/*; do
    [[ -r "$ps/current_now" ]] || continue
    echo "  $(basename "$ps"): status=$(cat "$ps/status" 2>/dev/null) current_now=$(cat "$ps/current_now") uA voltage_now=$(cat "$ps/voltage_now" 2>/dev/null) uV"
done

check_kernel_health() {
    local ufs_err ext4_err oops_err
    ufs_err=$(dmesg | grep -cE 'link startup failed|Host init failed|ufshcd_err_handler' || true)
    ext4_err=$(dmesg | grep -cE 'EXT4-fs error|emergency_ro' || true)
    oops_err=$(dmesg | grep -cE 'Internal error:|Unable to handle kernel|BUG:|RCU.*stall' || true)
    echo "health: ufs_err=$ufs_err ext4_err=$ext4_err oops=$oops_err"
    if [[ "$ufs_err" -gt 0 || "$ext4_err" -gt 0 || "$oops_err" -gt 0 ]]; then
        echo "STOP: kernel health error detected!"
        return 1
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
            echo "Then optionally: rmmod zumapro-sys-sleep-probe && insmod /run/zumapro-sys-sleep-probe.ko probe_cmu=1"
        fi
        check_kernel_health
        ;;

    1)
        echo "=== Stage 1: Verify PMU regmap + EINT wake masks in s2idle ==="
        grep -q '\[s2idle\]' /sys/power/mem_sleep || { echo "STOP: mem_sleep is not s2idle"; exit 1; }
        [[ -w /sys/class/rtc/rtc0/wakealarm ]] || { echo "STOP: no RTC wakealarm"; exit 1; }
        echo 0 > /sys/class/rtc/rtc0/wakealarm
        rtcwake -m no -s "$SLEEP_SEC"
        echo "Entering s2idle via systemctl suspend for ${SLEEP_SEC}s..."
        systemctl suspend
        sleep 2
        echo "Post-s2idle suspend_stats: success=$(cat /sys/power/suspend_stats/success) fail=$(cat /sys/power/suspend_stats/fail)"
        if [[ -r /sys/kernel/debug/zumapro-sys-sleep-probe/report ]]; then
            grep -E 'EINT_WAKEUP_MASK|Unmasked|BLOCKED|OK \(val=' /sys/kernel/debug/zumapro-sys-sleep-probe/report || true
        fi
        check_kernel_health
        ;;

    3-dryrun)
        echo "=== Stage 3A: zumapro-sys-sleep dry_run=1 (must abort with -ECANCELED) ==="
        [[ -r /sys/kernel/debug/zumapro-sys-sleep/status ]] || {
            echo "STOP: zumapro-sys-sleep.ko not loaded"
            exit 1
        }
        echo 1 > /sys/module/zumapro_sys_sleep/parameters/enable
        echo 1 > /sys/module/zumapro_sys_sleep/parameters/dry_run
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        echo "Triggering deep dry_run (will abort cleanly before PSCI SYSTEM_SUSPEND)..."
        echo deep > /sys/power/mem_sleep
        echo mem > /sys/power/state || true
        echo s2idle > /sys/power/mem_sleep
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        dmesg | grep 'zumapro-sys-sleep:' | tail -n 20
        check_kernel_health
        ;;

    3-live)
        echo "=== Stage 3B: LIVE SYS_SLEEP (HIGH RISK: single ${SLEEP_SEC}s RTC wake) ==="
        [[ -r /sys/kernel/debug/zumapro-sys-sleep/status ]] || {
            echo "STOP: zumapro-sys-sleep.ko not loaded"
            exit 1
        }
        grep -q 'pmureg_ready=1' /sys/kernel/debug/zumapro-sys-sleep/status || {
            echo "STOP: pmureg_ready!=1 (Patch 0001 missing)"
            exit 1
        }
        if lsmod | grep -qE '^(cpif|pcie_gs201_cp|brcmfmac)'; then
            echo "STOP: unload modem/Wi-Fi modules before first SYS_SLEEP test"
            exit 1
        fi
        [[ -w /sys/class/rtc/rtc0/wakealarm ]] || { echo "STOP: no RTC wakealarm"; exit 1; }
        echo N > /sys/module/printk/parameters/console_suspend || true
        sysctl -w kernel.panic=10 kernel.sysrq=1 >/dev/null || true
        sync
        echo 1 > /sys/module/zumapro_sys_sleep/parameters/enable
        echo 0 > /sys/module/zumapro_sys_sleep/parameters/dry_run
        echo 0 > /sys/class/rtc/rtc0/wakealarm
        rtcwake -m no -s "$SLEEP_SEC"
        echo "Pre-sleep status:"
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        echo deep > /sys/power/mem_sleep
        echo mem > /sys/power/state || true
        echo s2idle > /sys/power/mem_sleep
        echo 0 > /sys/module/zumapro_sys_sleep/parameters/enable
        echo 1 > /sys/module/zumapro_sys_sleep/parameters/dry_run
        sleep 2
        echo "Post-sleep status:"
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        dmesg | grep 'zumapro-sys-sleep:' | tail -n 30
        check_kernel_health
        ;;

    *)
        echo "Unknown stage: $STAGE (use 0, 1, 3-dryrun, 3-live)" >&2
        exit 2
        ;;
esac

echo "=== Done: log saved to $LOG ==="
