#!/bin/bash
# LinuxOnPixel: один проход по пути «глубокого» сна (mem_sleep=deep) с модулем zumapro-sys-sleep.
# Режимы: blocked (enable=0: модуль должен отказать в syscore_suspend, ожидается EPERM)
#         dryrun  (enable=1 dry_run=1: модуль читает регистры save_sleep и отменяет сон до PSCI).
# Страховки: будильник RTC на 40 с (если сон вдруг состоится), console_suspend=N, возврат mem_sleep=s2idle.
# Запуск на телефоне отвязанно: systemd-run --unit=deep-path-test bash deep-path-test.sh blocked
set -u
mode=${1:?blocked|dryrun}
L=/var/log/linuxonpixel/deep-path-$mode-$(date +%H%M%S).log
log() { echo "$(date +%T) $*" >> "$L"; echo "deep-path-test: $*" > /dev/kmsg; }
P=/sys/module/zumapro_sys_sleep/parameters
case $mode in
  blocked) echo N > $P/enable; echo Y > $P/dry_run ;;
  dryrun)  echo Y > $P/dry_run; echo Y > $P/enable ;;
  *) echo "unknown mode"; exit 2 ;;
esac
cs=$(cat /sys/module/printk/parameters/console_suspend)
echo N > /sys/module/printk/parameters/console_suspend
ok0=$(cat /sys/power/suspend_stats/success); f0=$(cat /sys/power/suspend_stats/fail)
log "start $mode: enable=$(cat $P/enable) dry_run=$(cat $P/dry_run) ok=$ok0 fail=$f0"
rtcwake -m no -s 40 >/dev/null 2>&1
sync
echo deep > /sys/power/mem_sleep
echo mem > /sys/power/state 2>>"$L"; rc=$?
echo s2idle > /sys/power/mem_sleep
echo N > $P/enable; echo Y > $P/dry_run
rtcwake -m disable >/dev/null 2>&1
echo "$cs" > /sys/module/printk/parameters/console_suspend
log "rc=$rc ok=$(cat /sys/power/suspend_stats/success) fail=$(cat /sys/power/suspend_stats/fail) last_failed_dev=$(cat /sys/power/suspend_stats/last_failed_dev 2>/dev/null) last_failed_step=$(cat /sys/power/suspend_stats/last_failed_step 2>/dev/null) mem_sleep=$(cat /sys/power/mem_sleep) online=$(cat /sys/devices/system/cpu/online)"
grep -E "stats:|last_wake" /sys/kernel/debug/zumapro-sys-sleep/status >> "$L"
