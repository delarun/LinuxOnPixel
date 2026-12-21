#!/bin/bash
# SPDX-License-Identifier: MIT
# Pixel 10a (stallion) attended s2idle test with the S5400 modem ONLINE.
# Adapted from upstream omamobile device/tegu/bringup/modem-sleep-series.sh
# and sleep/tools/sleep-series-plasma.sh for Arch + Plasma Mobile + CS voice.
#
# Safety preconditions enforced before touching anything:
#   - Pixel 10a (google,zumapro-stallion), root NOT on /dev/nbd*
#   - On charger, UFS spm_lvl=5, RTC wakealarm present, S >= 30 s
#   - If C2 (state1) exists, the cpuidle sleep hook MUST be installed
#   - Modem is ONLINE (omamobile-modem-cp state == ONLINE) and cp2ap_wakeup
#     IRQ is wake-enabled
#   - Console kept alive across suspend (console_suspend=N) for pstore
#   - Stops immediately on CP != ONLINE, UFS error, ext4 error, oops, or cable out
#   - Never reboots; restores console_suspend, screen DPMS and alarm on exit
#
# Usage (detached via systemd-run so SSH disconnect does not kill the test):
#   # 2 RTC cycles of 45 s (Step M1):
#   systemd-run --unit=modem-sleep-test -E N=2 -E S=45 bash /run/modem-sleep-test.sh
#   # Incoming call / SMS wake test (1 sleep of 180 s, owner calls/texts at ~30 s):
#   systemd-run --unit=modem-sleep-test -E N=1 -E S=180 -E WAIT_CALL=1 bash /run/modem-sleep-test.sh
#   # Progress:
#   cat "$(ls -t /var/log/linuxonpixel/modem-sleep-*.log | head -1)"
#   # Stop after current cycle:
#   touch /run/modem-sleep-test.stop
set -u

N=${N:-2}
S=${S:-45}
W=${W:-20}
WAIT_CALL=${WAIT_CALL:-0}
CHECK_DATA=${CHECK_DATA:-0}
PASS_INHIBIT=${PASS_INHIBIT:-0}   # 1: pass -i (ONLY if nosleep unit is still active; default 0 expects nosleep stopped!)
L=${L:-/var/log/linuxonpixel/modem-sleep-$(date +%Y%m%d-%H%M%S).log}
CP=/usr/lib/omamobile-vendor/omamobile-modem-cp
U=$(ls -d /sys/devices/platform/soc*/13200000.ufs 2>/dev/null | head -1)
mkdir -p "$(dirname "$L")"

log() { echo "$(date +%T) $*" >> "$L"; echo "$(date +%T) $*" 2>/dev/null || true; }

on_charger() {
  local p
  for p in /sys/class/power_supply/*; do
    [ "$(cat "$p/type" 2>/dev/null)" = Battery ] && continue
    [ "$(cat "$p/online" 2>/dev/null)" = 1 ] && return 0
  done
  return 1
}

screen_sit() {
  python3 - "$1" <<'PY' 2>&1 | tail -1
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.settimeout(10)
s.connect('/run/omamobile-sit/socket')
req = {'action': 'screen-state', 'on': sys.argv[1] == 'on'}
if sys.argv[1] == 'off':
    req['hold'] = 15
s.sendall(json.dumps(req).encode() + b'\n')
print(s.recv(4096).decode(errors='replace').strip()[:140])
PY
}

idle_link() {
  local t0=$SECONDS recent last
  while ((SECONDS - t0 < 60)); do
    recent=$(journalctl -b -k --no-pager --since "-5 s" | grep -cE "gs201-pcie-cp .*(link up|link down)")
    last=$(journalctl -b -k --no-pager -n 400 | grep -E "gs201-pcie-cp .*(link up|link down)" | tail -1)
    if [[ $recent == 0 ]] && printf '%s\n' "$last" | grep -c "link down" >/dev/null; then
      echo "idle after $((SECONDS - t0)) s"
      return 0
    fi
    sleep 1
  done
  echo "not idle in 60 s"
  return 1
}

cpif_snap() {
  local c=/sys/devices/platform/cpif
  [[ -r $c/legacy_queues ]] || { echo "no cpif sysfs"; return; }
  echo "$(grep -oE '(cp2ap_wakeup|ap2cp_wakeup|pcie_powered_on|reserve_doorbell):[0-9]+' "$c/legacy_queues" | paste -sd' ')" \
    "msg $(awk '/mif_cp2ap_msg/ {s=0; for (i=2;i<=9;i++) s+=$i; print s}' /proc/interrupts)"
}

# Preconditions before touching any state.
tr '\0' '\n' < /proc/device-tree/compatible | grep -qx 'google,zumapro-stallion' \
  || { log "not a Pixel 10a: stop"; exit 1; }
case "$(findmnt -n -o SOURCE /)" in
  /dev/nbd*) log "root is on NBD over USB: sleep kills root: stop"; exit 1 ;;
esac
on_charger || { log "not on charger: stop"; exit 1; }
[ -e /sys/class/rtc/rtc0/wakealarm ] || { log "no RTC wakealarm: stop"; exit 1; }
[ "$S" -ge 30 ] || { log "S=$S < 30 s: stop"; exit 1; }
[ -n "$U" ] && [ "$(cat "$U/spm_lvl")" = 5 ] || { log "UFS spm_lvl != 5: stop"; exit 1; }
if [ -d /sys/devices/system/cpu/cpu0/cpuidle/state1 ] &&
   [ ! -x /usr/lib/systemd/system-sleep/omamobile-stallion-cpuidle ] &&
   [ ! -x /etc/systemd/system-sleep/omamobile-stallion-cpuidle ]; then
  log "C2 present without cpuidle sleep hook (9a silent no-wake): stop"; exit 1
fi
[ "$("$CP" state 2>&1 | tail -1)" = "ONLINE" ] || { log "CP is not ONLINE: stop"; exit 1; }

cp2ap_irq=$(awk '/cp2ap_wakeup/ {sub(/:$/, "", $1); print $1; exit}' /proc/interrupts)
if [ -z "$cp2ap_irq" ] || [ "$(cat "/sys/kernel/irq/$cp2ap_irq/wakeup" 2>/dev/null)" != "enabled" ]; then
  log "cp2ap_wakeup IRQ (${cp2ap_irq:-missing}) is NOT wake-enabled: stop"; exit 1
fi

user=$(ps -o user= -C Hyprland | head -1)
uid=$(id -u "$user" 2>/dev/null)
dpms() {
  # Omarchy/Hyprland variant (21.12.2026): the display is switched the way omamobile-keys does it.
  [ -n "$uid" ] || return 0
  local a=enable sig; [ "$1" = disable ] && a=disable
  sig=$(ls /run/user/$uid/hypr/ 2>/dev/null | head -1)
  runuser -u "$user" -- env XDG_RUNTIME_DIR=/run/user/$uid HYPRLAND_INSTANCE_SIGNATURE="$sig" \
    hyprctl dispatch "hl.dsp.dpms({ action = \"$a\" })" >/dev/null 2>&1
}

cs_before=$(cat /sys/module/printk/parameters/console_suspend)
restore() {
  rtcwake -m disable >/dev/null 2>&1
  echo "$cs_before" > /sys/module/printk/parameters/console_suspend
  [ -S /run/omamobile-sit/socket ] && screen_sit on >/dev/null 2>&1 || true
  dpms enable
  log "restored: console_suspend $(cat /sys/module/printk/parameters/console_suspend), alarm off, screen on"
}
trap restore EXIT
trap 'log "signal: stopping"; exit 1' HUP INT TERM
echo N > /sys/module/printk/parameters/console_suspend

log "start: $(uname -r), N=$N S=$S W=$W WAIT_CALL=$WAIT_CALL, cp2ap_wakeup irq=$cp2ap_irq (wakeup=$(cat /sys/kernel/irq/$cp2ap_irq/wakeup))"
log "hooks: $(ls /usr/lib/systemd/system-sleep 2>/dev/null | tr '\n' ' ')"
log "inhibitors: $(systemd-inhibit --list --no-legend 2>/dev/null | tr '\n' ';' | cut -c1-240)"
log "before: cpif $(cpif_snap); suspend ok $(cat /sys/power/suspend_stats/success) fail $(cat /sys/power/suspend_stats/fail)"

for c in $(seq 1 "$N"); do
  [ -e /run/modem-sleep-test.stop ] && { rm -f /run/modem-sleep-test.stop; log "stop file: done after $((c - 1))"; break; }
  on_charger || { log "cycle $c: cable out: stop"; break; }
  [ "$("$CP" state 2>&1 | tail -1)" = "ONLINE" ] || { log "cycle $c: CP not ONLINE: stop"; break; }

  mark="modem-sleep-test cycle $c $(date +%s)"
  echo "$mark" > /dev/kmsg
  dpms disable
  if [ -S /run/omamobile-sit/socket ]; then
    log "cycle $c: sit screen off -> $(screen_sit off); link: $(idle_link)"
  else
    log "cycle $c: sitd socket absent; link: $(idle_link)"
  fi
  log "cycle $c before: cpif $(cpif_snap)"

  ok0=$(cat /sys/power/suspend_stats/success)
  f0=$(cat /sys/power/suspend_stats/fail)
  r0=$(cat /sys/class/rtc/rtc0/since_epoch)
  rtcwake -m no -s "$S" >/dev/null || { log "cycle $c: rtcwake failed: stop"; break; }

  if [ "$PASS_INHIBIT" = 1 ]; then
    systemctl suspend -i
  else
    systemctl suspend
  fi

  for _ in $(seq $((S * 4 + 40))); do
    [[ $(cat /sys/power/suspend_stats/success) != "$ok0" || $(cat /sys/power/suspend_stats/fail) != "$f0" ]] && break
    sleep 0.5
  done
  r1=$(cat /sys/class/rtc/rtc0/since_epoch)
  rtcwake -m disable >/dev/null 2>&1
  dpms enable
  [ -S /run/omamobile-sit/socket ] && log "cycle $c: sit screen on -> $(screen_sit on)"

  sleep "$W"
  since=$(dmesg | sed -n "/$mark/,\$p")
  cnt() { printf '%s\n' "$since" | grep -cE "$1"; }
  ufs=$(cnt "link startup failed|Host init failed|ufshcd_wl_resume failed|I/O error, dev|ufshcd_err_handler")
  oops=$(cnt "Internal error:|Unable to handle kernel|Oops|BUG: ")
  ext4=$(cnt "EXT4-fs error|emergency_ro|Remounting filesystem read-only")
  pci_bad=$(cnt "Unable to change power state|Link Active not set|Can't set D0|BME is not set")
  irq=$(cat /sys/power/pm_wakeup_irq 2>/dev/null || echo -)
  irq_name=$(awk -v n="$irq" '$1 == n":" {print $NF}' /proc/interrupts 2>/dev/null)

  if [ "$(cat /sys/power/suspend_stats/success)" != "$ok0" ]; then
    res="ENTERED $((r1 - r0)) s, wake irq ${irq} (${irq_name:-unknown})"
  elif [ "$(cat /sys/power/suspend_stats/fail)" != "$f0" ]; then
    res="REFUSED (fail=$(cat /sys/power/suspend_stats/fail))"
  else
    res="NO CHANGE in suspend_stats (inhibited?)"
  fi

  log "cycle $c: $res | ufs=$ufs oops=$oops ext4=$ext4 pci_bad=$pci_bad | cp=$("$CP" state 2>&1 | tail -1) | cpif $(cpif_snap)"
  if [ "$CHECK_DATA" = 1 ] && ip link show rmnet0 >/dev/null 2>&1; then
    log "cycle $c data: rmnet0 ping $(ping -c 3 -W 3 -I rmnet0 1.1.1.1 2>&1 | grep -o '[0-9]* received' || echo fail)"
  fi
  if [ "$WAIT_CALL" = 1 ] && [ -S /run/omamobile-sit/socket ]; then
    log "cycle $c sitd recent: $(journalctl -b -u omamobile-sitd --since "-$((S + W + 15)) s" --no-pager -o cat | grep -E 'Incoming call|SMS|Screen|poll failed|Data-call' | tail -6 | tr '\n' ';')"
  fi

  [ "$ufs$oops$ext4" = 000 ] || { log "cycle $c: kernel/storage errors: stop"; printf '%s\n' "$since" | grep -E "ufs|Internal error|Oops|BUG:|EXT4" | head -30 >> "$L"; break; }
  [ "$pci_bad" = 0 ] || { log "cycle $c: PCIe resume errors: stop"; printf '%s\n' "$since" | grep -E "power state|Link Active|set D0|BME" | head -20 >> "$L"; break; }
  [ "$("$CP" state 2>&1 | tail -1)" = "ONLINE" ] || { log "cycle $c: CP left ONLINE: stop"; break; }
  sync
done
log "done: $L"
