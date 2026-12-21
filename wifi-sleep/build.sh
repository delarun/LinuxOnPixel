#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build and verify everything in wifi-sleep/ without modifying build/cache/
# or any directory outside wifi-sleep/ (uses wifi-sleep/work/ for temp copies):
#   1. Syntax-check all shell scripts and python helpers.
#   2. Verify git apply --check for patches 0001..0004 (0001, 0002, 0004 directly
#      on K/, and stacked 0001..0003 on a clean copy of brcm80211).
#   3. Build patched brcmfmac.ko and brcmfmac-wcc.ko via M=.../brcm80211
#      (ARCH=arm64 LLVM=1 W=1), strip debug info with llvm-strip --strip-debug,
#      and verify vermagic and module parameters.
#   4. Build patched pcie-gs201.ko (Patch 0004 for SYS_SLEEP) on a clean copy
#      (ARCH=arm64 LLVM=1 W=1), strip debug info, and verify vermagic/params.
#   5. Build out-of-tree module wlan-host-wake.ko against out-stallion
#      (ARCH=arm64 LLVM=1 W=1), strip debug info, and verify vermagic.
#   6. Preprocess, compile, and fdtoverlay-verify both DT overlays
#      (stallion-wifi-sleep.dtso and stallion-wifi-wake-probe.dtso) onto a copy
#      of stallion-overlaid.dtb.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
k=$root/build/cache/ubuntu-mobile/kernel
S=$k/sources
O=$k/out-stallion
TC=$k/toolchain/clang-r596125/bin
DTC=$O/scripts/dtc/dtc
FDTOVERLAY=$O/scripts/dtc/fdtoverlay
BASE_DTB=$O/stallion/stallion-overlaid.dtb
out=$here/out
work=$here/work/build_tmp

mkdir -p "$out" "$here/work"
rm -rf "$work"
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

export PATH="$TC:$PATH"

echo "=== 1. Syntax-check scripts ==="
bash -n "$here/build.sh"
bash -n "$here/tools/wifi-sleep-diag.sh"
bash -n "$here/tools/wifi-wake-monitor.sh"
bash -n "$here/tools/wifi-recover.sh"
bash -n "$here/proposed/omamobile-stallion-wifi.wowlan"
python3 -m py_compile "$here/ref/fetch_ref.py"
rm -rf "$here/ref/__pycache__"
echo "  All scripts passed syntax checks."

echo "=== 2. git apply --check on K/ (individual 0001, 0002, 0004 & stacked 0001..0003) ==="
git -C "$S" apply --check "$here/patches/0001-"*.patch
git -C "$S" apply --check "$here/patches/0002-"*.patch
git -C "$S" apply --check "$here/patches/0004-"*.patch

mkdir -p "$work/tree/drivers/net/wireless/broadcom"
cp -a "$S/drivers/net/wireless/broadcom/brcm80211" \
      "$work/tree/drivers/net/wireless/broadcom/brcm80211"
mkdir -p "$work/tree/drivers/pci/controller/dwc"
cp -a "$S/drivers/pci/controller/dwc/pcie-gs201.c" \
      "$work/tree/drivers/pci/controller/dwc/pcie-gs201.c"

git -C "$work/tree" init -q
for p in "$here/patches/"0*.patch; do
    echo "  git apply --check + apply: $(basename "$p")"
    git -C "$work/tree" apply --check "$p"
    git -C "$work/tree" apply "$p"
done
echo "  git apply --check (individual + stacked 0001..0004) PASSED."

echo "=== 3. Build patched brcmfmac.ko & brcmfmac-wcc.ko (ARCH=arm64 LLVM=1 W=1) ==="
make -C "$O" M="$work/tree/drivers/net/wireless/broadcom/brcm80211" \
     ARCH=arm64 LLVM=1 W=1 -j"$(nproc)" modules

cp "$work/tree/drivers/net/wireless/broadcom/brcm80211/brcmfmac/brcmfmac.ko" \
   "$out/brcmfmac.ko"
cp "$work/tree/drivers/net/wireless/broadcom/brcm80211/brcmfmac/wcc/brcmfmac-wcc.ko" \
   "$out/brcmfmac-wcc.ko"
llvm-strip --strip-debug "$out/brcmfmac.ko" "$out/brcmfmac-wcc.ko"

ls -lh "$out/brcmfmac.ko" "$out/brcmfmac-wcc.ko"
echo "--- modinfo brcmfmac.ko ---"
modinfo "$out/brcmfmac.ko" | grep -E '^(filename|vermagic|parm):'
echo "--- modinfo brcmfmac-wcc.ko ---"
modinfo "$out/brcmfmac-wcc.ko" | grep -E '^(filename|vermagic|depends):'

echo "=== 4. Build patched pcie-gs201.ko (ARCH=arm64 LLVM=1 W=1) ==="
mkdir -p "$work/pcie_build"
cp "$work/tree/drivers/pci/controller/dwc/pcie-gs201.c" "$work/pcie_build/"
cat > "$work/pcie_build/Kbuild" <<EOF
obj-m := pcie-gs201.o
ccflags-y += -I$S/drivers/pci/controller/dwc -I$S/drivers/pci
EOF
make -C "$O" M="$work/pcie_build" ARCH=arm64 LLVM=1 W=1 -j"$(nproc)" modules
cp "$work/pcie_build/pcie-gs201.ko" "$out/pcie-gs201.ko"
llvm-strip --strip-debug "$out/pcie-gs201.ko"

ls -lh "$out/pcie-gs201.ko"
echo "--- modinfo pcie-gs201.ko ---"
modinfo "$out/pcie-gs201.ko" | grep -E '^(filename|description|vermagic|parm):'

echo "=== 5. Build out-of-tree module wlan-host-wake.ko (LLVM=1 W=1) ==="
make -s -C "$O" M="$here/modules/wlan-host-wake" ARCH=arm64 LLVM=1 W=1 clean
make -C "$O" M="$here/modules/wlan-host-wake" ARCH=arm64 LLVM=1 W=1 modules
cp "$here/modules/wlan-host-wake/wlan-host-wake.ko" "$out/wlan-host-wake.ko"
llvm-strip --strip-debug "$out/wlan-host-wake.ko"
echo "--- modinfo wlan-host-wake.ko ---"
modinfo "$out/wlan-host-wake.ko" | grep -E '^(filename|description|vermagic|parm):'

echo "=== 6. Build and fdtoverlay-verify DT overlays ==="
build_overlay() {
    local name=$1
    local pp="$out/${name}.pp.dtso"
    local dtbo="$out/${name}.dtbo"
    local merged="$out/stallion-${name}.dtb"
    local dts="$out/stallion-${name}.dts"

    cpp -nostdinc -I "$S/include" -I "$S/arch/arm64/boot/dts" -undef -D__DTS__ \
        -x assembler-with-cpp -P -o "$pp" "$here/overlays/${name}.dtso"
    "$DTC" -@ -q -I dts -O dtb -o "$dtbo" "$pp"
    cp "$BASE_DTB" "$work/stallion-base.dtb"
    "$FDTOVERLAY" -i "$work/stallion-base.dtb" -o "$merged" "$dtbo"
    "$DTC" -q -I dtb -O dts -o "$dts" "$merged"
    echo "  OK built & overlaid $name -> $(basename "$dtbo")"
}

build_overlay "stallion-wifi-sleep"
grep -q 'wlan-host-wake-pins' "$out/stallion-stallion-wifi-sleep.dts"
grep -q 'wlan-reg-on-pins' "$out/stallion-stallion-wifi-sleep.dts"
grep -q 'interrupt-names = "host-wake"' "$out/stallion-stallion-wifi-sleep.dts"
grep -A 6 'wlan-reg-on-pins' "$out/stallion-stallion-wifi-sleep.dts" | grep -q 'pin-con-pdn = <0x03>'

build_overlay "stallion-wifi-wake-probe"
grep -q 'linuxonpixel,wlan-host-wake' "$out/stallion-stallion-wifi-wake-probe.dts"
grep -q 'wlan-host-wake-pins' "$out/stallion-stallion-wifi-wake-probe.dts"
grep -A 6 'wlan-reg-on-pins' "$out/stallion-stallion-wifi-wake-probe.dts" | grep -q 'pin-con-pdn = <0x03>'

echo "=== 7. Artifact checksums ==="
sha256sum "$out/brcmfmac.ko" \
          "$out/brcmfmac-wcc.ko" \
          "$out/pcie-gs201.ko" \
          "$out/wlan-host-wake.ko" \
          "$out/stallion-wifi-sleep.dtbo" \
          "$out/stallion-wifi-wake-probe.dtbo"
echo "=== ALL CHECKS PASSED ==="
