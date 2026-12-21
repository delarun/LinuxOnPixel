#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build and verify everything in sleep-modem/ without touching build/cache/
# or any other directory outside sleep-modem/ (and /tmp for scratch copies):
#   1. Syntax check shell & Python files in stage/, proposed/, tools/.
#   2. Check proposed/omamobile-stallion-modem-up.patch against modem/stage.
#   3. Check git apply --check for kernel patches 0001 and 0002 on kernel/sources.
#   4. Build out-of-tree module zumapro-mif-sleep.ko against out-stallion (LLVM=1 W=1).
#   5. Compile patched copies of phy-zuma-pcie.c, pcie-gs201-cp.c and gs101-pmu.c
#      in a temporary staging tree (without modifying build/cache/ubuntu-mobile/kernel/sources).
#   6. Preprocess and compile overlays/modem-pdn-pins.dtso and apply with fdtoverlay
#      onto a copy of stallion-overlaid.dtb.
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
mkdir -p "$out"

export PATH="$TC:$PATH"

echo "=== 1. Syntax checks ==="
bash -n "$here/tools/modem-sleep-test.sh"
python3 -m py_compile "$here/stage/usr/lib/linuxonpixel/call-inhibit.py"
rm -rf "$here/stage/usr/lib/linuxonpixel/__pycache__"

echo "=== 2. Check userspace patch ==="
tmp_u=$(mktemp -d)
trap 'rm -rf "$tmp_u"' EXIT
mkdir -p "$tmp_u/usr/bin"
cp "$root/modem/stage/usr/bin/omamobile-stallion-modem-up" "$tmp_u/usr/bin/"
patch --dry-run --fuzz=0 -p1 -d "$tmp_u" < "$here/proposed/omamobile-stallion-modem-up.patch"
patch --fuzz=0 -p1 -d "$tmp_u" < "$here/proposed/omamobile-stallion-modem-up.patch"
bash -n "$tmp_u/usr/bin/omamobile-stallion-modem-up"

echo "=== 3. git apply --check for kernel patches ==="
for p in "$here/patches/"*.patch; do
    echo "Checking $(basename "$p")..."
    git -C "$S" apply --check "$p"
done

echo "=== 4. Build zumapro-mif-sleep.ko ==="
make -s -C "$O" M="$here/mif-sleep" ARCH=arm64 LLVM=1 W=1 modules
cp "$here/mif-sleep/zumapro-mif-sleep.ko" "$out/zumapro-mif-sleep.ko"
modinfo "$out/zumapro-mif-sleep.ko" | grep -E '^(filename|description|vermagic|parm):'

echo "=== 5. Compile-check patched kernel C files on temp copies ==="
# Extract exact clang command lines from out-stallion .*.o.cmd and compile
# patched copies into $tmp_u without modifying $S or $O.
compile_patched() {
    local rel=$1 patch_file=$2
    local base=$(basename "$rel")
    local dir=$(dirname "$rel")
    local cmdfile="$O/$dir/.${base%.c}.o.cmd"
    mkdir -p "$tmp_u/src/$dir" "$tmp_u/obj/$dir"
    cp "$S/$rel" "$tmp_u/src/$rel"
    patch --batch -p1 --fuzz=0 -d "$tmp_u/src" < "$patch_file"
    local cmd
    cmd=$(sed -n '1s/^savedcmd_[^ ]* := //p' "$cmdfile")
    cmd=${cmd%%;*}
    cmd=$(python3 - "$cmd" "$S/$rel" "$tmp_u/src/$rel" "$dir/${base%.c}.o" "$tmp_u/obj/$dir/${base%.c}.o" <<'PY'
import re, sys
cmd, old_src, new_src, old_obj, new_obj = sys.argv[1:6]
cmd = cmd.replace(old_src, new_src)
cmd = re.sub(r'-o\s+\S+', '-o ' + new_obj, cmd, count=1)
cmd = re.sub(r'-Wp,-MMD,\S+', '', cmd)
print(cmd)
PY
)
    (cd "$O" && eval "$cmd")
    echo "OK compiled patched $rel -> $(basename "$tmp_u/obj/$dir/${base%.c}.o")"
}

# Split 0001 per file for isolated compilation check
python3 - "$here/patches/0001-phy-pcie-zumapro-switch-PHY-clock-to-oscillator-befo.patch" "$tmp_u" <<'PY'
import sys
txt = open(sys.argv[1]).read()
parts = txt.split("diff --git ")
for i, p in enumerate(parts[1:], 1):
    open(f"{sys.argv[2]}/p1_{i}.patch", "w").write("diff --git " + p)
PY
compile_patched "drivers/pci/controller/dwc/pcie-gs201-cp.c" "$tmp_u/p1_1.patch"
compile_patched "drivers/phy/samsung/phy-zuma-pcie.c" "$tmp_u/p1_2.patch"
compile_patched "drivers/soc/samsung/gs101-pmu.c" "$here/patches/0002-soc-samsung-gs101-pmu-expose-zuma-CPU_INFORM-and-wak.patch"

echo "=== 6. Build and verify DT overlay modem-pdn-pins.dtso ==="
cpp -nostdinc -I "$S/include" -I "$S/arch/arm64/boot/dts" -undef -D__DTS__ \
    -x assembler-with-cpp -P -o "$out/modem-pdn-pins.pp.dtso" "$here/overlays/modem-pdn-pins.dtso"
"$DTC" -@ -q -I dts -O dtb -o "$out/modem-pdn-pins.dtbo" "$out/modem-pdn-pins.pp.dtso"
cp "$BASE_DTB" "$out/stallion-base.dtb"
"$FDTOVERLAY" -i "$out/stallion-base.dtb" -o "$out/stallion-modem-pdn.dtb" "$out/modem-pdn-pins.dtbo"
"$DTC" -q -I dtb -O dts -o "$out/stallion-modem-pdn.dts" "$out/stallion-modem-pdn.dtb"
grep -c 's5400-ap2cp-peric0-pdn-pins' "$out/stallion-modem-pdn.dts" >/dev/null
grep -c 's5400-ap2cp-peric1-pdn-pins' "$out/stallion-modem-pdn.dts" >/dev/null
rm -f "$out/stallion-base.dtb"

echo "=== Done ==="
sha256sum "$out/zumapro-mif-sleep.ko" "$out/modem-pdn-pins.dtbo"
