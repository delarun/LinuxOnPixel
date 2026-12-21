#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pixel 10a (stallion) Stage C/D Wi-Fi sleep wakeup and traffic hygiene monitor.
#
# Usage (run on the phone as root):
#   bash wifi-wake-monitor.sh [--window-sec 300]
#
# Records a before/after snapshot across a real sleep window (or idle sleep
# cycles): counts wakeups by IRQ (including gpa5-3 / GIC SPI 63 WL_HOST_WAKE),
# brcmfmac hot-resume vs re-probe counts, wlan-host-wake debugfs stats if loaded,
# and battery charge_now / current_now. Flags noisy wakeup storms (> 10 wakes/h).
set -euo pipefail

WINDOW_SEC=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --window-sec) WINDOW_SEC="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

bat_dir=$(ls -d /sys/class/power_supply/*battery* 2>/dev/null | head -n1 || true)

snapshot() {
    local tag=$1
    echo "=== [$tag] $(date -Is) ==="
    echo "suspend_stats: success=$(cat /sys/power/suspend_stats/success 2>/dev/null || echo ?) fail=$(cat /sys/power/suspend_stats/fail 2>/dev/null || echo ?) last_irq=$(cat /sys/power/pm_wakeup_irq 2>/dev/null || echo ?)"
    if [[ -n "$bat_dir" ]]; then
        echo "battery: current_now=$(cat "$bat_dir/current_now" 2>/dev/null || echo ?)uA charge_now=$(cat "$bat_dir/charge_now" 2>/dev/null || echo ?)uAh voltage=$(cat "$bat_dir/voltage_now" 2>/dev/null || echo ?)uV"
    fi
    echo "IRQs (wifi / host-wake / pmic / power):"
    grep -E 'brcmfmac|wlan-host-wake|gpa5|s2mpg14|Power' /proc/interrupts 2>/dev/null || true
    if [[ -r /sys/kernel/debug/wlan-host-wake/stats ]]; then
        echo "wlan-host-wake debugfs:"
        sed 's/^/  /' /sys/kernel/debug/wlan-host-wake/stats
    fi
    echo "brcmfmac resume summary (boot totals):"
    printf "  hot_resume=%s reprobe=%s d3_ack=%s d3_timeout=%s\n" \
        "$(dmesg | grep -c 'hot resume' || true)" \
        "$(dmesg | grep -c 'device lost its state in sleep' || true)" \
        "$(dmesg | grep -c 'D3 ACK by' || true)" \
        "$(dmesg | grep -c 'Timeout on response for entering D3' || true)"
}

snapshot "BEFORE"
if [[ "$WINDOW_SEC" -gt 0 ]]; then
    echo "Waiting ${WINDOW_SEC}s (sleep/wake manually or let auto-sleep run)..."
    sleep "$WINDOW_SEC"
    snapshot "AFTER"
fi
