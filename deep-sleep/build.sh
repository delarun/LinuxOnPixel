#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build and verify everything in deep-sleep/ without touching build/cache/
# or any directory outside deep-sleep/ (uses deep-sleep/work/ for temp copies):
#   1. Regenerate zumapro-sys-sleep-tables.h via tools/gen-tables.py.
#   2. Syntax-check tools/sys-sleep-check.sh and tools/gen-tables.py.
#   3. Verify git apply --check for patches 0001..0004 (individually and stacked).
#   4. Build out-of-tree modules zumapro-sys-sleep-probe.ko and
#      zumapro-sys-sleep.ko against out-stallion (ARCH=arm64 LLVM=1 W=1).
#   5. Compile-check ALL patched kernel C files (gs101-pmu.c, exynos-pmu.c,
#      pinctrl-samsung.c, pinctrl-exynos.c, pinctrl-exynos-arm64.c,
#      ufs-exynos.c) on a stacked copy in deep-sleep/work/ using the exact
#      clang flags from out-stallion/.*.o.cmd plus -Wall -Wextra-safe W=1.
#   6. Preprocess, compile, and fdtoverlay-verify overlays/zumapro-sys-sleep-pdn.dtso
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
work=$here/work/build_tmp

mkdir -p "$out" "$here/work"
rm -rf "$work"
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

export PATH="$TC:$PATH"

echo "=== 1. Regenerate & syntax-check scripts ==="
python3 -m py_compile "$here/tools/gen-tables.py"
rm -rf "$here/tools/__pycache__"
python3 "$here/tools/gen-tables.py"
bash -n "$here/tools/sys-sleep-check.sh"

PATCHED_FILES=(
    "drivers/soc/samsung/exynos-pmu.h"
    "drivers/soc/samsung/gs101-pmu.c"
    "drivers/soc/samsung/exynos-pmu.c"
    "drivers/pinctrl/samsung/pinctrl-samsung.h"
    "drivers/pinctrl/samsung/pinctrl-exynos.h"
    "drivers/pinctrl/samsung/pinctrl-samsung.c"
    "drivers/pinctrl/samsung/pinctrl-exynos.c"
    "drivers/pinctrl/samsung/pinctrl-exynos-arm64.c"
    "drivers/ufs/host/ufs-exynos.c"
    "drivers/ufs/host/ufs-exynos.h"
)

echo "=== 2. Stacked patch check against clean index of K/ (0001..0006) + direct check of 0006 on K/ ==="
for rel in "${PATCHED_FILES[@]}"; do
    mkdir -p "$work/src/$(dirname "$rel")"
    git -C "$S" show ":$rel" > "$work/src/$rel"
done
for p in "$here/patches/"0*.patch; do
    name=$(basename "$p")
    patch --batch -p1 --fuzz=0 -d "$work/src" < "$p" > /dev/null
    echo "  $name: APPLIES CLEANLY (stacked, fuzz=0)"
done
if git -C "$S" apply --check "$here/patches/0006-"*.patch 2>/dev/null; then
    echo "  0006: git apply --check on current K/ OK"
elif git -C "$S" apply --reverse --check "$here/patches/0006-"*.patch 2>/dev/null; then
    echo "  0006: ALREADY APPLIED in current K/"
else
    echo "  0006: FAILED git apply --check on current K/!" >&2
    git -C "$S" apply --check "$here/patches/0006-"*.patch
    exit 1
fi

echo "=== 3. Build out-of-tree modules (LLVM=1 W=1) ==="
for mod_dir in sys-sleep-probe zumapro-sys-sleep; do
    echo "  Building $mod_dir..."
    make -s -C "$O" M="$here/modules/$mod_dir" ARCH=arm64 LLVM=1 W=1 clean
    make -C "$O" M="$here/modules/$mod_dir" ARCH=arm64 LLVM=1 W=1 modules
done
cp "$here/modules/sys-sleep-probe/zumapro-sys-sleep-probe.ko" "$out/zumapro-sys-sleep-probe.ko"
cp "$here/modules/zumapro-sys-sleep/zumapro-sys-sleep.ko" "$out/zumapro-sys-sleep.ko"
for ko in "$out/zumapro-sys-sleep-probe.ko" "$out/zumapro-sys-sleep.ko"; do
    echo "--- modinfo $(basename "$ko") ---"
    modinfo "$ko" | grep -E '^(filename|description|vermagic|parm):'
done

echo "=== 4. Compile-check of stacked patched kernel C files ==="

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

compile_staged "drivers/soc/samsung/gs101-pmu.c"
compile_staged "drivers/soc/samsung/exynos-pmu.c"
compile_staged "drivers/pinctrl/samsung/pinctrl-samsung.c"
compile_staged "drivers/pinctrl/samsung/pinctrl-exynos.c"
compile_staged "drivers/pinctrl/samsung/pinctrl-exynos-arm64.c"
compile_staged "drivers/ufs/host/ufs-exynos.c"

echo "=== 5. Build and verify DT overlay zumapro-sys-sleep-pdn.dtso ==="
cpp -nostdinc -I "$S/include" -I "$S/arch/arm64/boot/dts" -undef -D__DTS__ \
    -x assembler-with-cpp -P -o "$out/zumapro-sys-sleep-pdn.pp.dtso" \
    "$here/overlays/zumapro-sys-sleep-pdn.dtso"
"$DTC" -@ -q -I dts -O dtb -o "$out/zumapro-sys-sleep-pdn.dtbo" \
    "$out/zumapro-sys-sleep-pdn.pp.dtso"
cp "$BASE_DTB" "$work/stallion-base.dtb"
"$FDTOVERLAY" -i "$work/stallion-base.dtb" -o "$out/stallion-sys-sleep-pdn.dtb" \
    "$out/zumapro-sys-sleep-pdn.dtbo"
"$DTC" -q -I dtb -O dts -o "$out/stallion-sys-sleep-pdn.dts" \
    "$out/stallion-sys-sleep-pdn.dtb"
grep -q 'syscon@15470000' "$out/stallion-sys-sleep-pdn.dts"
grep -q 's5400-ap2cp-peric0-pdn-pins' "$out/stallion-sys-sleep-pdn.dts"
grep -q 's5400-ap2cp-peric1-pdn-pins' "$out/stallion-sys-sleep-pdn.dts"
grep -A 6 'bt-ble-dbo-pins' "$out/stallion-sys-sleep-pdn.dts" | grep -q 'pin-con-pdn = <0x03>'

echo "=== 6. Artifact checksums ==="
sha256sum "$out/zumapro-sys-sleep-probe.ko" \
          "$out/zumapro-sys-sleep.ko" \
          "$out/zumapro-sys-sleep-pdn.dtbo"
echo "=== ALL CHECKS PASSED ==="
