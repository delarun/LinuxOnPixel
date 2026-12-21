#!/usr/bin/env bash
# Один шаг проверки этапа B с ПК: перезагружает brcmfmac на телефоне с заданными параметрами,
# делает один сон (wifi-sleep-diag.sh --test-stage-a) и печатает главное из журнала.
# Использование: wifi-sleep/tools/run-step.sh ИМЯ_ШАГА [СЕКУНД] [параметры modprobe…]
set -u
here=$(cd "$(dirname -- "$0")/../.." && pwd)
name=${1:?имя шага}; sec=${2:-30}; shift 2 || true
params="$*"
ssh() { "$here/tools/pixel-ssh" "$@"; }
timeout 30 "$here/tools/pixel-ssh" 'cat > /run/wifi-sleep-diag.sh' < "$here/wifi-sleep/tools/wifi-sleep-diag.sh"
timeout 90 "$here/tools/pixel-ssh" "sysctl -q -w kernel.sysrq=1 kernel.panic=10 kernel.panic_on_oops=1
  systemctl stop omamobile-stallion-modem-nosleep 2>/dev/null
  rmmod brcmfmac_wcc brcmfmac 2>/dev/null; modprobe brcmfmac $params || exit 1
  for i in \$(seq 20); do nmcli -t -f DEVICE,STATE dev | grep -q '^wlp1s0:connected' && break; sleep 1; done
  echo \"loaded: $params | \$(nmcli -t -f DEVICE,STATE dev | grep '^wlp1s0')\"
  systemd-run -q --unit=wifi-step --collect bash -c 'bash /run/wifi-sleep-diag.sh --test-stage-a --sec $sec > /var/log/linuxonpixel/wifi-step-$name.log 2>&1'"
sleep $((sec + 25))
for i in $(seq 10); do
  r=$(timeout 15 "$here/tools/pixel-ssh" "systemctl is-active wifi-step
    grep -E 'suspend_stats|pm_wakeup_irq|Not connected|Connected to' /var/log/linuxonpixel/wifi-step-$name.log | sed -E 's/([0-9a-f]{2}:){5}[0-9a-f]{2}/xx/g' | cut -c1-120
    grep -E 'resume step|resume check|hot resume|probing again|fw_crashed|D3 ACK|TRAP|AXI slave|bus is down|Timeout|hostready|host_cap|failed' /var/log/linuxonpixel/wifi-step-$name.log | cut -c1-230 | head -24
    sleep 8
    echo \"after: \$(nmcli -t -f DEVICE,STATE dev | grep '^wlp1s0') oops=\$(dmesg | grep -c -E 'Internal error|Oops|BUG:') ping=\$(ping -c 2 -W 2 -I wlp1s0 1.1.1.1 2>/dev/null | grep -o '[0-9] received')\"" 2>&1)
  case "$r" in inactive*|failed*) echo "$r"; exit 0;; esac
  sleep 8
done
echo "нет ответа от телефона: ${r:0:120}"
