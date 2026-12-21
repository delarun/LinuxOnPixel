#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build and verify everything in wifi-sleep/ without modifying build/cache/
# or any directory outside wifi-sleep/ (uses wifi-sleep/work/ for temp copies):
#   1. Syntax-check all shell scripts and python helpers.
#   2. Verify git apply --check for patches 0001..0003 on K/ (stacked).
#   3. Compile-check ALL patched brcmfmac C files (pcie.c, cfg80211.c, common.c)
#      on a stacked copy in wifi-sleep/work/ using exact clang flags from
#      out-stallion/drivers/net/wireless/broadcom/brcm80211/brcmfmac/.*.o.cmd.
#   4. Build out-of-tree module wlan-host-wake.ko against out-stallion
#      (ARCH=arm64 LLVM=1 W=1) and check vermagic.
#   5. Preprocess, compile, and fdtoverlay-verify both DT overlays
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
bash -n "$here/proposed/omamobile-stallion-wifi.wowlan"
python3 -m py_compile "$here/ref/fetch_ref.py"
rm -rf "$here/ref/__pycache__"
echo "  All scripts passed syntax checks."

echo "=== 2. git apply --check on K/ (individual 0001, 0002 & stacked 0001..0003) ==="
git -C "$S" apply --check "$here/patches/0001-"*.patch
git -C "$S" apply --check "$here/patches/0002-"*.patch
git -C "$S" apply --check "$here/patches/0001-"*.patch \
                          "$here/patches/0002-"*.patch \
                          "$here/patches/0003-"*.patch
echo "  git apply --check PASSED."

echo "=== 3. Stacked patch apply + compile-check of patched brcmfmac C files ==="
PATCHED_FILES=(
    "drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c"
    "drivers/net/wireless/broadcom/brcm80211/brcmfmac/cfg80211.h"
    "drivers/net/wireless/broadcom/brcm80211/brcmfmac/cfg80211.c"
    "drivers/net/wireless/broadcom/brcm80211/brcmfmac/common.h"
    "drivers/net/wireless/broadcom/brcm80211/brcmfmac/common.c"
)
for rel in "${PATCHED_FILES[@]}"; do
    mkdir -p "$work/src/$(dirname "$rel")"
    cp "$S/$rel" "$work/src/$rel"
done

for p in "$here/patches/"0*.patch; do
    echo "  Applying stacked $(basename "$p")..."
    patch --batch -p1 --fuzz=0 -d "$work/src" < "$p"
done

compile_staged() {
    local rel=$1
    local base dir cmdfile cmd
    base=$(basename "$rel")
    dir=$(dirname "$rel")
    cmdfile="$O/$dir/.${base%.c}.o.cmd"
    mkdir -p "$work/obj/$dir"
    cmd=$(sed -n '1s/^savedcmd_[^ ]* := //p' "$cmdfile")
    cmd=${cmd%%;*}
    cmd=$(python3 - "$cmd" "$S/$rel" "$work/src/$rel" "$work/src/$dir" "$work/obj/$dir/${base%.c}.o" <<'PY'
import re, sys
cmd, old_src, new_src, new_inc_dir, new_obj = sys.argv[1:6]
cmd = cmd.replace(old_src, new_src)
cmd = re.sub(r'-o\s+\S+', '-o ' + new_obj, cmd, count=1)
cmd = re.sub(r'-Wp,-MMD,\S+', '', cmd)
# Ensure patched local headers in $work/src/$dir are searched before $S/$dir
cmd = cmd.replace(' -I', f' -I{new_inc_dir} -I', 1)
print(cmd)
PY
)
    (cd "$O" && eval "$cmd")
    echo "  OK compiled patched $rel -> $(basename "$work/obj/$dir/${base%.c}.o")"
}

compile_staged "drivers/net/wireless/broadcom/brcm80211/brcmfmac/common.c"
compile_staged "drivers/net/wireless/broadcom/brcm80211/brcmfmac/cfg80211.c"
compile_staged "drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c"

echo "=== 4. Build out-of-tree module wlan-host-wake.ko (LLVM=1 W=1) ==="
make -s -C "$O" M="$here/modules/wlan-host-wake" ARCH=arm64 LLVM=1 W=1 clean
make -C "$O" M="$here/modules/wlan-host-wake" ARCH=arm64 LLVM=1 W=1 modules
cp "$here/modules/wlan-host-wake/wlan-host-wake.ko" "$out/wlan-host-wake.ko"
echo "--- modinfo wlan-host-wake.ko ---"
modinfo "$out/wlan-host-wake.ko" | grep -E '^(filename|description|vermagic|parm):'

echo "=== 5. Build and fdtoverlay-verify DT overlays ==="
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

echo "=== 6. Artifact checksums ==="
sha256sum "$out/wlan-host-wake.ko" \
          "$out/stallion-wifi-sleep.dtbo" \
          "$out/stallion-wifi-wake-probe.dtbo"
echo "=== ALL CHECKS PASSED ==="
