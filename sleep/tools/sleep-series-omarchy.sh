#!/bin/bash
# SPDX-License-Identifier: MIT
# LinuxOnPixel variant of omamobile device/stallion/bringup/sleep-series.sh
# (@c47c6621): Plasma Mobile instead of Omarchy's Hyprland (screen off/on
# through kscreen-doctor), the UFS node found by glob, two more refusals (the
# root on NBD; C2 present without the cpuidle sleep hook), the modem's link
# modules counted as "modem up", the log under /var/log/linuxonpixel.
# Everything else, the stops included, is the port's. See sleep/REPORT.md.
#   scp sleep/tools/sleep-series-plasma.sh phone:/run/sleep-series.sh
#   ssh phone 'systemd-run --unit=sleep-series -E N=1 -E S=30 bash /run/sleep-series.sh'
# Pixel 10a sleep series: N RTC-woken systemd sleeps of S seconds each, with
# the modem off for the boot and the phone on the charger. Run as root on the
# phone, detached from the SSH session that starts it: the laptop's SSH gives
# up within seconds of the phone going quiet (tools/phone-ssh's keepalive), and
# took a series run inside it down mid-sleep, before its cleanup ran.
#   tools/phone-ssh 'cat > /run/sleep-series.sh' < device/stallion/bringup/sleep-series.sh
#   tools/phone-ssh 'systemd-run --unit=sleep-series -E N=10 -E S=60 bash /run/sleep-series.sh'
#   tools/phone-ssh 'cat $(ls -t /var/log/omamobile/stallion-sleep-*.log | head -1)'
# The 9a's series (device/tegu/bringup/sleep-series.sh) without its debug
# switches, tracing and experiments: the 10a's kernel already carries the
# 9a's three sleep fixes (UFS pins at resume, the HSI0 USI clocks kept on,
# the modem's sleep guard). The screen goes off before each sleep and on
# after it (announce that to whoever holds the phone).
#
# Each sleep: an alarm S s ahead, `systemctl suspend -i` (logind runs the
# sleep hooks; this script's own block inhibitor keeps the shell's
# auto-sleep and anything else from sleeping in between, -i passes it),
# then W s awake. Records the sleep's length by the RTC (the 10a's
# monotonic clock runs through s2idle, so dmesg times are not its length),
# the wake IRQ, and counts of UFS errors, oopses and ext4 errors since a
# marker written to the kernel log before the sleep.
#
# Stops, leaving the phone as it found it: a stop file
# (/run/sleep-series.stop), the modem up, the cable out, another block
# inhibitor, a sleep that didn't happen, a wake that took more than twice
# its alarm, any UFS error line, oops or ext4 error. A wake with dead storage
# (UFS errors, the root read-only) is left as it is for the owner: this
# script never reboots.
set -u
N=${N:-1}; S=${S:-30}; W=${W:-20}
# DARK=1: the screen stays off between sleeps too (an overnight run in a
# dark room); it comes back on when the series ends.
DARK=${DARK:-0}
L=${L:-/var/log/linuxonpixel/sleep-$(date +%Y%m%d-%H%M%S).log}
U=$(ls -d /sys/devices/platform/soc*/13200000.ufs 2>/dev/null | head -1)
mkdir -p "$(dirname "$L")"
# The log file first; stdout (the journal under systemd-run) may be gone.
log() { echo "$*" >> "$L"; echo "$*" 2>/dev/null || true; }

modem_up() {
  systemctl is-active -q omamobile-modem omamobile-stallion-modem omamobile-stallion-modem-boot 2>/dev/null \
    || [ -d /sys/module/cpif ] || [ -d /sys/module/pcie_gs201_cp ] || [ -d /sys/module/shm_ipc ] \
    || systemd-inhibit --list --no-legend 2>/dev/null | grep -c '^omamobile-modem ' >/dev/null
}
on_charger() {
  local p
  for p in /sys/class/power_supply/*; do
    [ "$(cat "$p/type" 2>/dev/null)" = Battery ] && continue
    [ "$(cat "$p/online" 2>/dev/null)" = 1 ] && return 0
  done
  return 1
}

# Refusals first, before anything is changed.
tr '\0' '\n' < /proc/device-tree/compatible | grep -qx 'google,zumapro-stallion' \
  || { log "not a Pixel 10a: stop"; exit 1; }
modem_up && { log "the modem is up this boot: stop"; exit 1; }
on_charger || { log "not on the charger: stop"; exit 1; }
[ -e /sys/class/rtc/rtc0/wakealarm ] || { log "no RTC wake alarm (a kernel without the PMIC's interrupt): stop"; exit 1; }
[ "$S" -ge 30 ] || { log "S=$S: an alarm under 30 s can fire before logind's delay inhibitors let the sleep begin: stop"; exit 1; }
[ -n "$U" ] && [ "$(cat $U/spm_lvl)" = 5 ] || { log "UFS spm_lvl is $(cat $U/spm_lvl 2>/dev/null), not 5: stop"; exit 1; }
case "$(findmnt -n -o SOURCE /)" in /dev/nbd*) log "the root is on NBD over USB: a sleep takes it down: stop"; exit 1 ;; esac
if ls /sys/devices/system/cpu/cpu0/cpuidle/state1 >/dev/null 2>&1 &&
   [ ! -x /usr/lib/systemd/system-sleep/omamobile-stallion-cpuidle ] &&
   [ ! -x /etc/systemd/system-sleep/omamobile-stallion-cpuidle ]; then
  log "C2 is present but the cpuidle sleep hook is not installed (C2 in s2idle: the 9a's silent no-wake): stop"; exit 1
fi

user=$(ps -o user= -C Hyprland | head -1)
uid=$(id -u "$user" 2>/dev/null)
# disable: screen off, enable: on (KWin's DPMS through kscreen-doctor).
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
  [ -n "${INH:-}" ] && kill "$INH" 2>/dev/null
  rtcwake -m disable >/dev/null 2>&1
  echo "$cs_before" > /sys/module/printk/parameters/console_suspend
  dpms enable
  log "restored: console_suspend $(cat /sys/module/printk/parameters/console_suspend), alarm off, screen on"
}
trap restore EXIT
trap 'log "signal: stopping"; exit 1' HUP INT TERM
# Keep the console through the sleep, so a hang leaves its last lines in pstore.
echo N > /sys/module/printk/parameters/console_suspend

systemd-inhibit --what=sleep --who=sleep-series --mode=block \
  --why="only the series' own sleeps, each with an alarm" sleep infinity &
INH=$!
others() {
  busctl --json=short call org.freedesktop.login1 /org/freedesktop/login1 \
    org.freedesktop.login1.Manager ListInhibitors 2>/dev/null | python3 -c '
import json, sys
mine = sys.argv[1]
print(" ".join("%s(pid %s)" % (i[1], i[5]) for i in json.load(sys.stdin)["data"][0]
               if "sleep" in i[0].split(":") and i[3] == "block" and str(i[5]) != mine))' "$INH" \
    || echo "unreadable"
}

log "$(uname -r), N=$N S=$S W=$W DARK=$DARK, spm_lvl $(cat $U/spm_lvl), rpm_lvl $(cat $U/rpm_lvl), hooks: $(ls /usr/lib/systemd/system-sleep | tr '\n' ' ')"
log "before: suspend ok $(cat /sys/power/suspend_stats/success) fail $(cat /sys/power/suspend_stats/fail)"
sleep 1
for c in $(seq 1 "$N"); do
  [ -e /run/sleep-series.stop ] && { rm -f /run/sleep-series.stop; log "stop file: stopped after $((c - 1))"; break; }
  modem_up && { log "cycle $c: the modem is up: stop"; break; }
  on_charger || { log "cycle $c: the cable is out: stop"; break; }
  o=$(others); [ -z "$o" ] || { log "cycle $c: another block-mode sleep inhibitor ($o): stop"; break; }
  mark="sleep-series cycle $c $(date +%s)"
  echo "$mark" > /dev/kmsg
  dpms disable
  r0=$(cat /sys/class/rtc/rtc0/since_epoch)
  ok0=$(cat /sys/power/suspend_stats/success)
  rtcwake -m no -s "$S" >/dev/null || { log "cycle $c: rtcwake could not arm the alarm: stop"; break; }
  systemctl suspend -i
  for i in $(seq $((S * 4))); do [ "$(cat /sys/power/suspend_stats/success)" != "$ok0" ] && break; sleep 0.5; done
  r1=$(cat /sys/class/rtc/rtc0/since_epoch)
  sleep "$W"
  [ "$DARK" = 1 ] || dpms enable
  since=$(dmesg | sed -n "/$mark/,\$p")
  n() { printf '%s\n' "$since" | grep -cE "$1"; }
  ufs=$(n "link startup failed|Host init failed|ufshcd_wl_resume failed|I/O error")
  oops=$(n "Internal error|Oops|BUG:")
  ext4=$(n "EXT4-fs error|emergency_ro|Remounting filesystem read-only")
  log "cycle $c $(date +%T): asleep to woken $((r1 - r0)) s by the RTC, wake irq $(cat /sys/power/pm_wakeup_irq 2>/dev/null || echo -), ufs $ufs, oops $oops, ext4 $ext4, suspend ok $(cat /sys/power/suspend_stats/success) fail $(cat /sys/power/suspend_stats/fail)"
  [ "$(cat /sys/power/suspend_stats/success)" != "$ok0" ] || { log "cycle $c: no sleep happened (an inhibitor, a refusing driver?): stop"; printf '%s\n' "$since" | grep -iE "PM:|suspend|abort|fail" | tail -20 >> "$L"; break; }
  [ $((r1 - r0)) -le $((S * 2 + 15)) ] || { log "cycle $c: the wake took $((r1 - r0)) s for a $S s alarm: stop"; break; }
  [ "$ufs$oops$ext4" = 000 ] || { log "cycle $c: errors after the wake: stop"; printf '%s\n' "$since" | grep -E "ufs|Internal error|Oops|BUG:|EXT4" | head -40 >> "$L"; break; }
  sync
done
log "done: $L"
