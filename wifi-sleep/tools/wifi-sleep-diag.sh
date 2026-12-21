#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pixel 10a (stallion) Stage A Wi-Fi-in-sleep diagnostic and reversible test tool.
#
# Usage (run on the phone as root):
#   bash wifi-sleep-diag.sh --info
#       Read-only snapshot of BCM4383 PCIe capabilities (PMCSR, NoSoftRst, PME,
#       BAR0/BAR1 windows 0x80/0x84), brcmfmac debugfs features/fwcap, iw WoWLAN
#       support, power/wakeup, d3cold_allowed, and current sleep hooks.
#
#   bash wifi-sleep-diag.sh --test-stage-a [--sec 30] [--no-d3cold] [--wowlan]
#       Reversible single s2idle test with brcmfmac kept loaded:
#       temporarily enables /etc/omamobile/wifi-keep-across-sleep, optionally
#       sets d3cold_allowed=0 and/or enables iw wowlan (magic-packet disconnect
#       or any), runs one RTC-woken systemctl suspend, inspects dmesg for
#       "D3 ACK", "hot resume" vs "probing again", checks BAR0/BAR1 windows and
#       link association before/after, and restores every temporary change on EXIT.
#
# Safety:
#   - Refuses --test-stage-a if root is on NBD (/dev/nbd*) or UFS spm_lvl != 5.
#   - Never flashes images, never touches modem/Android partitions, never reboots.
set -euo pipefail

EP="0000:01:00.0"
RP="0000:00:00.0"
IFACE="wlp1s0"
MODE="info"
SLEEP_SEC=30
DISABLE_D3COLD=0
ENABLE_WOWLAN=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --info) MODE="info"; shift ;;
        --test-stage-a) MODE="test"; shift ;;
        --sec) SLEEP_SEC="$2"; shift 2 ;;
        --no-d3cold) DISABLE_D3COLD=1; shift ;;
        --wowlan) ENABLE_WOWLAN=1; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

detect_wifi_if() {
    if [[ -d "/sys/class/net/$IFACE" ]]; then
        return 0
    fi
    local cand
    cand=$(ls /sys/bus/pci/devices/"$EP"/net 2>/dev/null | head -n1 || true)
    [[ -n "$cand" ]] && IFACE="$cand"
}

detect_phy() {
    local p
    p=$(ls /sys/bus/pci/devices/"$EP"/ieee80211 2>/dev/null | head -n1 || true)
    echo "${p:-phy0}"
}

print_info() {
    detect_wifi_if
    local phy
    phy=$(detect_phy)

    echo "=== 1. Kernel & Wi-Fi identity ==="
    uname -a
    echo "iface=$IFACE phy=$phy"
    lsmod | grep -E '^(brcmfmac|pcie_gs201|phy_zuma_pcie|wlan_host_wake)' || true

    echo ""
    echo "=== 2. PCIe Root Port ($RP) & Endpoint ($EP) PM capabilities ==="
    if command -v lspci >/dev/null 2>&1; then
        lspci -vvv -s "$RP" 2>/dev/null | grep -E '^[0-9a-f]{2}:|Capabilities:.*Power Management|Flags:|Status:|LnkCap:|LnkSta:' || true
        echo "---"
        lspci -vvv -s "$EP" 2>/dev/null | grep -E '^[0-9a-f]{2}:|Capabilities:.*Power Management|Flags:|Status:|LnkCap:|LnkSta:' || true
    else
        echo "lspci not installed"
    fi

    echo ""
    echo "=== 3. Broadcom vendor BAR windows & PMCSR (setpci) ==="
    if command -v setpci >/dev/null 2>&1; then
        printf "BAR0_WIN(0x80)=0x%s BAR1_WIN(0x84)=0x%s PMCSR(0x4c)=0x%s\n" \
            "$(setpci -s "$EP" 80.l 2>/dev/null || echo err)" \
            "$(setpci -s "$EP" 84.l 2>/dev/null || echo err)" \
            "$(setpci -s "$EP" 4c.w 2>/dev/null || echo err)"
    else
        echo "setpci not installed"
    fi

    echo ""
    echo "=== 4. PCI sysfs PM & wakeup state ==="
    for d in "$RP" "$EP"; do
        for f in power/wakeup power/control d3cold_allowed power_state; do
            if [[ -r "/sys/bus/pci/devices/$d/$f" ]]; then
                echo "  $d/$f = $(cat "/sys/bus/pci/devices/$d/$f")"
            fi
        done
    done

    echo ""
    echo "=== 5. brcmfmac debugfs features & fwcap ==="
    if [[ -r "/sys/kernel/debug/brcmfmac/$EP/features" ]]; then
        cat "/sys/kernel/debug/brcmfmac/$EP/features"
    else
        echo "  /sys/kernel/debug/brcmfmac/$EP/features not readable (mount debugfs or run as root)"
    fi
    if [[ -r "/sys/kernel/debug/brcmfmac/$EP/fwcap" ]]; then
        echo "--- fwcap (wowl/pm/arp/nd/apf/pktfilter subset) ---"
        grep -iE 'wowl|arp|ndoe|apf|pkt|pm|dtim|keep|offload|mbss|sae' "/sys/kernel/debug/brcmfmac/$EP/fwcap" || true
    fi

    echo ""
    echo "=== 6. iw WoWLAN & link status ==="
    if command -v iw >/dev/null 2>&1; then
        iw "$phy" info 2>/dev/null | grep -A 20 -i 'WoWLAN' || echo "  (no WoWLAN block advertised by wiphy)"
        echo "--- iw $phy wowlan show ---"
        iw "$phy" wowlan show 2>/dev/null || true
        echo "--- iw dev $IFACE link ---"
        iw dev "$IFACE" link 2>/dev/null || true
        echo "--- iw dev $IFACE get power_save ---"
        iw dev "$IFACE" get power_save 2>/dev/null || true
    fi

    echo ""
    echo "=== 7. brcmfmac parameters & sleep hook ==="
    for p in /sys/module/brcmfmac/parameters/*; do
        [[ -r "$p" ]] && echo "  $(basename "$p") = $(cat "$p")"
    done
    echo "  wifi-keep-across-sleep: $( [[ -e /etc/omamobile/wifi-keep-across-sleep ]] && echo PRESENT || echo ABSENT )"
    ls -la /usr/lib/systemd/system-sleep/ 2>/dev/null || true
    grep -E 'gpa5|brcmf|pcie|s2mpg14|Power' /proc/interrupts 2>/dev/null || true
}

run_stage_a() {
    detect_wifi_if
    local phy
    phy=$(detect_phy)

    local root_src
    root_src=$(findmnt -n -o SOURCE / 2>/dev/null || true)
    if [[ "$root_src" == /dev/nbd* ]]; then
        echo "STOP: root is on NBD ($root_src); do not run suspend tests over NBD." >&2
        exit 1
    fi
    local ufs_spm
    ufs_spm=$(cat /sys/devices/platform/soc/13200000.ufs/spm_lvl 2>/dev/null || echo "?")
    if [[ "$ufs_spm" != "5" ]]; then
        echo "STOP: UFS spm_lvl is '$ufs_spm' (expected 5)." >&2
        exit 1
    fi
    if [[ ! -w /sys/class/rtc/rtc0/wakealarm ]]; then
        echo "STOP: /sys/class/rtc/rtc0/wakealarm not writable." >&2
        exit 1
    fi

    had_keep=0
    [[ -e /etc/omamobile/wifi-keep-across-sleep ]] && had_keep=1
    old_ep_d3cold="" old_rp_d3cold="" old_ep_wake="" old_rp_wake=""
    old_ep_d3cold=$(cat "/sys/bus/pci/devices/$EP/d3cold_allowed" 2>/dev/null || echo "")
    old_rp_d3cold=$(cat "/sys/bus/pci/devices/$RP/d3cold_allowed" 2>/dev/null || echo "")
    old_ep_wake=$(cat "/sys/bus/pci/devices/$EP/power/wakeup" 2>/dev/null || echo "")
    old_rp_wake=$(cat "/sys/bus/pci/devices/$RP/power/wakeup" 2>/dev/null || echo "")

    cleanup() {
        echo "=== Restoring Stage A temporary settings ==="
        if [[ $had_keep -eq 0 ]]; then
            rm -f /etc/omamobile/wifi-keep-across-sleep
        fi
        [[ -n "$old_ep_d3cold" ]] && echo "$old_ep_d3cold" > "/sys/bus/pci/devices/$EP/d3cold_allowed" 2>/dev/null || true
        [[ -n "$old_rp_d3cold" ]] && echo "$old_rp_d3cold" > "/sys/bus/pci/devices/$RP/d3cold_allowed" 2>/dev/null || true
        [[ -n "$old_ep_wake" ]] && echo "$old_ep_wake" > "/sys/bus/pci/devices/$EP/power/wakeup" 2>/dev/null || true
        [[ -n "$old_rp_wake" ]] && echo "$old_rp_wake" > "/sys/bus/pci/devices/$RP/power/wakeup" 2>/dev/null || true
        if [[ $ENABLE_WOWLAN -eq 1 ]] && command -v iw >/dev/null 2>&1; then
            iw "$phy" wowlan disable 2>/dev/null || true
        fi
    }
    trap cleanup EXIT

    mkdir -p /etc/omamobile
    : > /etc/omamobile/wifi-keep-across-sleep
    rm -f /run/omamobile/wifi-unload-across-sleep

    if [[ $DISABLE_D3COLD -eq 1 ]]; then
        echo 0 > "/sys/bus/pci/devices/$EP/d3cold_allowed" 2>/dev/null || true
        echo 0 > "/sys/bus/pci/devices/$RP/d3cold_allowed" 2>/dev/null || true
    fi
    if [[ $ENABLE_WOWLAN -eq 1 ]]; then
        echo enabled > "/sys/bus/pci/devices/$EP/power/wakeup" 2>/dev/null || true
        echo enabled > "/sys/bus/pci/devices/$RP/power/wakeup" 2>/dev/null || true
        if ! iw "$phy" wowlan enable any 2>/dev/null; then
            iw "$phy" wowlan enable magic-packet disconnect 2>/dev/null || \
                echo "NOTE: iw wowlan enable failed (wiphy probably has no wowlan support on stock kernel)"
        fi
    fi

    echo "=== Pre-sleep snapshot ==="
    iw dev "$IFACE" link 2>/dev/null | head -n 5 || true
    if command -v setpci >/dev/null 2>&1; then
        printf "PRE BAR0_WIN=0x%s BAR1_WIN=0x%s PMCSR=0x%s\n" \
            "$(setpci -s "$EP" 80.l)" "$(setpci -s "$EP" 84.l)" "$(setpci -s "$EP" 4c.w)"
    fi
    local ok_before fail_before marker
    ok_before=$(cat /sys/power/suspend_stats/success)
    fail_before=$(cat /sys/power/suspend_stats/fail)
    marker="WIFI_STAGE_A_$(date +%s)"
    echo "$marker" > /dev/kmsg || true

    echo "Arming RTC wakealarm for +${SLEEP_SEC}s and suspending (s2idle)..."
    rtcwake -m no -s "$SLEEP_SEC"
    systemctl suspend

    # Ждём, пока сон действительно состоится: logind начинает его с задержкой (хуки, delay-блокировки),
    # иначе снимок «после» и откат настроек случались бы ещё до засыпания (исправлено 21.12.2026).
    local waited=0
    while [[ $(cat /sys/power/suspend_stats/success) == "$ok_before" && $(cat /sys/power/suspend_stats/fail) == "$fail_before" && $waited -lt $((SLEEP_SEC * 2 + 60)) ]]; do
        sleep 0.5; waited=$((waited + 1))
    done
    sleep 3
    echo "=== Post-sleep snapshot ==="
    echo "suspend_stats: success $(cat /sys/power/suspend_stats/success) (was $ok_before), fail $(cat /sys/power/suspend_stats/fail) (was $fail_before)"
    echo "pm_wakeup_irq: $(cat /sys/power/pm_wakeup_irq 2>/dev/null || echo '?')"
    if command -v setpci >/dev/null 2>&1; then
        printf "POST BAR0_WIN=0x%s BAR1_WIN=0x%s PMCSR=0x%s\n" \
            "$(setpci -s "$EP" 80.l)" "$(setpci -s "$EP" 84.l)" "$(setpci -s "$EP" 4c.w)"
    fi
    iw dev "$IFACE" link 2>/dev/null | head -n 5 || true

    echo "=== Kernel log since marker ==="
    dmesg | awk -v m="$marker" 'found{print} index($0,m){found=1}' | \
        grep -iE 'brcmf|0000:01:00|D3|resume check|hot resume|probing again|wow|oob host-wake|wakeup|PM: suspend|ufs|ext4|Oops|BUG' || true
}

case "$MODE" in
    info) print_info ;;
    test) run_stage_a ;;
esac
