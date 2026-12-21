#!/usr/bin/env bash
# Build the cpuidle overlays and apply them to the flashed base DTB.
# Read-only on build/cache; writes only cpuidle/out/.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
O=$root/build/cache/ubuntu-mobile/kernel/out-stallion
S=$root/build/cache/ubuntu-mobile/kernel/sources
DTC=$O/scripts/dtc/dtc
FDTOVERLAY=$O/scripts/dtc/fdtoverlay
BASE=$O/stallion/stallion-overlaid.dtb
out=$here/out
mkdir -p "$out"

for v in c1 full; do
    # The kernel's own preprocessing for .dtso (scripts/Makefile.dtbs: cpp -nostdinc
    # -I include -undef -D__DTS__ -x assembler-with-cpp).
    cpp -nostdinc -I "$S/include" -I "$S/arch/arm64/boot/dts" -undef -D__DTS__ \
        -x assembler-with-cpp -P -o "$out/cpuidle-$v.pp.dtso" "$here/cpuidle-$v.dtso"
    "$DTC" -@ -q -I dts -O dtb -o "$out/cpuidle-$v.dtbo" "$out/cpuidle-$v.pp.dtso"
    cp "$BASE" "$out/stallion-base.dtb"
    "$FDTOVERLAY" -i "$out/stallion-base.dtb" -o "$out/stallion-cpuidle-$v.dtb" "$out/cpuidle-$v.dtbo"
    "$DTC" -q -I dtb -O dts -o "$out/stallion-cpuidle-$v.dts" "$out/stallion-cpuidle-$v.dtb"
done
sha256sum "$BASE" "$out"/*.dtbo "$out"/stallion-cpuidle-*.dtb
