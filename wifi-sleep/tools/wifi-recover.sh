#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Восстановление BCM4383 (Wi-Fi) на Pixel 10a (stallion / zumapro) БЕЗ перезагрузки,
# если чип застрял после сбоя D3/FLR ("FW failed to initialize" / AER CmpltAbrt).
#
# Два режима:
#   --soft (по умолчанию): выгружает brcmfmac_wcc/brcmfmac/pcie_gs201 (опускает
#          WL_REG_ON = gph3-4 и PERST# = gph3-0), выдерживает паузу 300 мс,
#          поднимает pcie_gs201 и загружает brcmfmac с pcie_srpwr=1 (поднимает
#          DMN1_ARMBP + DAR_POWERCTL + BAR_COHERENT перед FLR/загрузкой FW).
#          Bluetooth НЕ трогается.
#   --cold: полный холодный сброс комбо-чипа BCM4383 без перезагрузки телефона.
#          Из-за того что BCM4383 общий с BT, пока поднят BT_REG_ON (gpn8-0),
#          одно опускание WL_REG_ON не сбрасывает always-on PMU домен чипа.
#          Режим --cold на 300 мс разбиндивает сердев BT (/sys/bus/serial/drivers/hci_uart_bcm),
#          пока WL_REG_ON уже LOW, затем возвращает BT и Wi-Fi.
#
# Использование на телефоне (от root):
#   bash /run/wifi-recover.sh --soft [доп. параметры brcmfmac...]
#   bash /run/wifi-recover.sh --cold [доп. параметры brcmfmac...]
#
# Пример с патченым brcmfmac.ko в /run:
#   BRCM_KO=/run/brcmfmac.ko bash /run/wifi-recover.sh --soft pcie_hot_resume=1 pcie_set_host_cap=1 pcie_d3_clean=1
set -euo pipefail

mode="soft"
if [[ $# -gt 0 ]]; then
    case "$1" in
        --soft) mode="soft"; shift ;;
        --cold) mode="cold"; shift ;;
        -h|--help)
            sed -n '2,22p' "$0"
            exit 0
            ;;
    esac
fi

brcm_ko="${BRCM_KO:-}"
brcm_wcc_ko="${BRCM_WCC_KO:-}"
pcie_ko="${PCIE_GS201_KO:-}"
extra_args=("$@")

echo "=== BCM4383 recovery (mode=$mode) ==="

echo "[1/5] Unloading brcmfmac_wcc / brcmfmac..."
modprobe -r brcmfmac_wcc 2>/dev/null || rmmod brcmfmac_wcc 2>/dev/null || true
modprobe -r brcmfmac 2>/dev/null || rmmod brcmfmac 2>/dev/null || true

echo "[2/5] Unloading pcie_gs201 (drops PERST# gph3-0 and WL_REG_ON gph3-4)..."
modprobe -r pcie_gs201 2>/dev/null || rmmod pcie_gs201 2>/dev/null || true

bt_drv="/sys/bus/serial/drivers/hci_uart_bcm"
bt_devs=()
if [[ "$mode" == "cold" ]]; then
    echo "[3/5] Cold combo reset: temporarily unbinding hci_uart_bcm (drops BT_REG_ON gpn8-0)..."
    if [[ -d "$bt_drv" ]]; then
        for d in "$bt_drv"/serial*; do
            [[ -e "$d" ]] || continue
            devname=$(basename "$d")
            echo "  unbinding $devname"
            echo "$devname" > "$bt_drv/unbind"
            bt_devs+=("$devname")
        done
    else
        echo "  WARNING: $bt_drv not found (BT driver may be unloaded or built differently)"
    fi
    sleep 0.4
    for devname in "${bt_devs[@]}"; do
        echo "  rebinding $devname"
        echo "$devname" > "$bt_drv/bind"
    done
else
    echo "[3/5] Soft reset: keeping BT up, waiting 300 ms with WL_REG_ON LOW..."
    sleep 0.3
fi

echo "[4/5] Reloading pcie_gs201..."
if [[ -n "$pcie_ko" ]]; then
    insmod "$pcie_ko"
else
    modprobe pcie_gs201
fi
sleep 0.3

echo "[5/5] Reloading brcmfmac (with pcie_srpwr=1 if supported)..."
load_args=()
if [[ -n "$brcm_ko" ]]; then
    if modinfo "$brcm_ko" 2>/dev/null | grep -q '^parm:[[:space:]]*pcie_srpwr:'; then
        load_args+=(pcie_srpwr=1)
    fi
    load_args+=("${extra_args[@]}")
    insmod "$brcm_ko" "${load_args[@]}"
    if [[ -n "$brcm_wcc_ko" ]]; then
        insmod "$brcm_wcc_ko"
    else
        modprobe brcmfmac_wcc 2>/dev/null || true
    fi
else
    if modinfo brcmfmac 2>/dev/null | grep -q '^parm:[[:space:]]*pcie_srpwr:'; then
        load_args+=(pcie_srpwr=1)
    fi
    load_args+=("${extra_args[@]}")
    modprobe brcmfmac "${load_args[@]}"
    modprobe brcmfmac_wcc 2>/dev/null || true
fi

sleep 1.5
echo "=== Recovery result ==="
ip -brief link show | grep -E 'wlan|wlp' || echo "WARNING: no Wi-Fi netdev yet — check dmesg | tail -n 40"
dmesg | grep -E 'brcmfmac|gs201-pcie|0000:01:00.0' | tail -n 20 || true
