#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Staged verification helper for Pixel 10a (stallion / zumapro) SYS_SLEEP
# bring-up (deep-sleep/REPORT.md + deep-sleep/TASK-2.md).
#
# Run ON THE PHONE (never writes to any block device or other partition).
# Safe by default: never enters live SYS_SLEEP unless explicitly passed
# --stage 3-live AND all safety preconditions pass.
#
# Recommended detached launch for 3-live (SSH/USB drops during sleep):
#   systemd-run --unit=sys-sleep-3b \
#     /bin/bash /usr/local/lib/linuxonpixel/sys-sleep-check.sh --stage 3-live --sec 30 --wake narrow
#
# Usage:
#   bash sys-sleep-check.sh --stage 0                          # Read-only probe + power baseline
#   bash sys-sleep-check.sh --stage 1 [--sec 30]               # Verify Patch 0001+0002+0005 in s2idle (0 SMC -22)
#   bash sys-sleep-check.sh --stage 3-blocked                  # Stage 3A: enable=0 -> expect -EPERM
#   bash sys-sleep-check.sh --stage 3-dryrun                   # Stage 3A: enable=1 dry_run=1 -> expect -ECANCELED (336/336)
#   bash sys-sleep-check.sh --stage 3-live [--sec 30] [--wake narrow|stock] [--force-tty]
#   bash sys-sleep-check.sh --stage pstore                     # Inspect /sys/fs/pstore after a hard reset
set -euo pipefail

STAGE="0"
SLEEP_SEC="${SLEEP_SEC:-30}"
WAKE_PROFILE="narrow"
FORCE_TTY=0
LOG_DIR="/var/log/linuxonpixel"
mkdir -p "$LOG_DIR"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage)     STAGE="$2"; shift 2 ;;
        --sec)       SLEEP_SEC="$2"; shift 2 ;;
        --wake)      WAKE_PROFILE="$2"; shift 2 ;;
        --force-tty) FORCE_TTY=1; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

ts=$(date +%Y%m%d-%H%M%S)
LOG="$LOG_DIR/sys-sleep-stage${STAGE}-${ts}.log"
exec > >(tee -a "$LOG") 2>&1

kmsg() {
    echo "sys-sleep-check: $*" > /dev/kmsg 2>/dev/null || true
}

echo "=== Pixel 10a SYS_SLEEP check: stage=$STAGE wake=$WAKE_PROFILE sec=$SLEEP_SEC ts=$ts ==="
echo "uname: $(uname -a)"

# Post-reset pstore reader does not require live suspend preconditions
if [[ "$STAGE" == "pstore" ]]; then
    echo "=== Post-reset pstore / ramoops inspection ==="
    if [[ ! -d /sys/fs/pstore ]]; then
        echo "No /sys/fs/pstore directory (mount -t pstore pstore /sys/fs/pstore?)"
        exit 1
    fi
    ls -la /sys/fs/pstore
    CONSOLE_LOG=$(ls -1 /sys/fs/pstore/console-ramoops* 2>/dev/null | head -n 1 || true)
    if [[ -z "$CONSOLE_LOG" ]]; then
        echo "No console-ramoops-* file found in /sys/fs/pstore."
        echo "Note: ramoops survives warm reset / hard reset (Power hold), but not full power loss."
        exit 0
    fi
    COPY="$LOG_DIR/pstore-console-${ts}.log"
    cp "$CONSOLE_LOG" "$COPY"
    echo "Saved full console-ramoops copy to: $COPY ($(wc -l < "$COPY") lines)"
    echo "--- Key SYS_SLEEP / PM / SMC / panic lines from console-ramoops ---"
    grep -nE 'sys-sleep-check:|zumapro-sys-sleep:|PM: suspend|Disabling non-boot CPUs|Enabling non-boot CPUs|SMC failed|Internal error:|Unable to handle|BUG:|Kernel panic|Watchdog|ufs|EXT4-fs error' "$COPY" | tail -n 80 || true
    echo "--- Tail (last 60 lines) of console-ramoops ---"
    tail -n 60 "$COPY"
    echo "--- Interpretation guide ---"
    echo "  1. Last line is 'entering SYS_SLEEP ... pre apdn=X mifdn=Y' (no 'SYS_SLEEP wake!' / 'early wakeup!'):"
    echo "     -> Hung inside PSCI SYSTEM_SUSPEND or never woke (check wake mask / RTC / DECON / TF-A)."
    echo "  2. 'SYS_SLEEP early wakeup! apdn=X mifdn=Y early=A->B':"
    echo "     -> AP did NOT power down; returned directly from PSCI (check wakeup_stat / mif_req)."
    echo "  3. 'SYS_SLEEP wake! apdn=X(+1) mifdn=Y(+1)' followed by hang/oops:"
    echo "     -> Chip DID enter & exit SYS_SLEEP! Failure is in resume path (CMU/GIC/UFS/pinctrl/DECON)."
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
    if lsmod | grep -qE '^(brcmfmac_wcc|brcmfmac|pcie_gs201)\b'; then
        echo "STOP: Wi-Fi modules are still loaded. Unload first:"
        echo "      modprobe -r brcmfmac_wcc brcmfmac pcie_gs201"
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
            echo "STOP: zumapro-sys-sleep.ko not loaded"
            exit 1
        }
        check_clean_boot_no_modem_wifi
        trap restore_safe_state EXIT
        CS_SAVED=$(cat /sys/module/printk/parameters/console_suspend)
        echo N > /sys/module/printk/parameters/console_suspend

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
        dmesg | grep 'zumapro-sys-sleep:' | tail -n 20
        check_kernel_health
        ;;

    3-live)
        echo "=== Stage 3B: LIVE SYS_SLEEP (HIGH RISK: single ${SLEEP_SEC}s wake, profile=$WAKE_PROFILE) ==="
        [[ -r /sys/kernel/debug/zumapro-sys-sleep/status ]] || {
            echo "STOP: zumapro-sys-sleep.ko not loaded"
            exit 1
        }
        grep -q 'pmureg_ready=1' /sys/kernel/debug/zumapro-sys-sleep/status || {
            echo "STOP: pmureg_ready!=1 (Patch 0001 missing)"
            exit 1
        }
        grep -q 'flexpmu_dbg=FOUND' /sys/kernel/debug/zumapro-sys-sleep/status || {
            echo "STOP: flexpmu_dbg!=FOUND (cannot distinguish real SYS_SLEEP from early wakeup)"
            exit 1
        }
        check_clean_boot_no_modem_wifi

        # Require detached run (SSH over USB gadget drops during sleep)
        if [[ "$FORCE_TTY" -eq 0 && ( -t 0 || -n "${SSH_CONNECTION:-}" ) && -z "${INVOCATION_ID:-}" ]]; then
            echo "STOP: run 3-live detached via systemd-run (SSH drops during sleep):"
            echo "  systemd-run --unit=sys-sleep-3b /bin/bash $0 --stage 3-live --sec $SLEEP_SEC --wake $WAKE_PROFILE"
            echo "  (or pass --force-tty if on serial console)"
            exit 1
        fi

        [[ -w /sys/class/rtc/rtc0/wakealarm ]] || { echo "STOP: no RTC wakealarm"; exit 1; }

        # Warn about display state (gs-decon has no PM ops; active scanout can block MIF/SoC sleep)
        if [[ -r /sys/module/gs_decon/parameters/screen_off ]]; then
            decon_so=$(cat /sys/module/gs_decon/parameters/screen_off)
            echo "gs_decon.screen_off=$decon_so (recommend 2 + DPMS off before 3B)"
            if [[ "$decon_so" -lt 2 ]]; then
                echo "WARN: gs_decon.screen_off=$decon_so; active display scanout may block SYS_SLEEP or leave panel frozen after wake."
            fi
        fi

        # Configure wake mask profile
        case "$WAKE_PROFILE" in
            narrow)
                # WAKEUP_INT_EN (0x3944): bit 0 (RTC_ALARM) | bit 4 (EINT -> Power key gpa4-0)
                # WAKEUP2_INT_EN (0x3964): bit 4 (MAILBOX_APM2AP) | bit 18 (VGPIO2PMU_EINT -> s2mpg14-rtc!)
                # EINT_WAKEUP_MASK: only gpa4-0 (Power key, bit 18) unmasked; MASK2 all masked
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
                echo "STOP: unknown --wake profile '$WAKE_PROFILE' (use narrow|stock)"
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

        echo 1 > "$P_MOD/enable"
        echo 0 > "$P_MOD/dry_run"

        echo "Pre-sleep status:"
        cat /sys/kernel/debug/zumapro-sys-sleep/status
        kmsg "stage 3-live entering SYS_SLEEP profile=$WAKE_PROFILE sec=$SLEEP_SEC"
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
        dmesg | grep 'zumapro-sys-sleep:' | tail -n 30
        check_kernel_health
        ;;

    *)
        echo "Unknown stage: $STAGE (use 0, 1, 3-blocked, 3-dryrun, 3-live, pstore)" >&2
        exit 2
        ;;
esac

echo "=== Done: log saved to $LOG ==="
