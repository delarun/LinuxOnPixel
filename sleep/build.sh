#!/usr/bin/env bash
# Build everything in sleep/: the two test modules, the MCT v3 overlay on top
# of cpuidle-c1, and a vendor_kernel_boot with that DTB (mkbootimg arguments
# exactly as cpuidle/make-vkb.sh, which reproduces the flashed image byte for
# byte). Read-only on build/cache and cpuidle/; writes only sleep/.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
k=build/cache/ubuntu-mobile/kernel
O=$root/$k/out-stallion
S=$root/$k/sources
DTC=$O/scripts/dtc/dtc
FDTOVERLAY=$O/scripts/dtc/fdtoverlay
BASE=$O/stallion/stallion-overlaid.dtb
MKBOOTIMG=$root/$k/toolchain/mkbootimg/mkbootimg.py
RAMDISK=$root/build/usbroot/initramfs.cpio.lz4
out=$here/out
mkdir -p "$out"

# 1. modules (docker, as the project's kbuild)
cd "$root"
for m in mctprobe mct-v3; do
    docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:$PWD" -w "$PWD" \
        -e HOME="$PWD/build/home" linuxonpixel-kbuild bash -c "
        export PATH=\"\$PWD/$k/toolchain/clang-r596125/bin:\$PATH\"
        make -s -C $k/out-stallion M=\$PWD/sleep/$m ARCH=arm64 LLVM=1 W=1 modules"
done

# 2. overlays: the kernel's own .dtso preprocessing (as cpuidle/build.sh)
pp() { cpp -nostdinc -I "$S/include" -I "$S/arch/arm64/boot/dts" -undef -D__DTS__ \
        -x assembler-with-cpp -P -o "$2" "$1"; }
pp "$root/cpuidle/cpuidle-c1.dtso" "$out/cpuidle-c1.pp.dtso"
pp "$here/mct-v3-node.dtso" "$out/mct-v3-node.pp.dtso"
"$DTC" -@ -q -I dts -O dtb -o "$out/cpuidle-c1.dtbo" "$out/cpuidle-c1.pp.dtso"
"$DTC" -@ -q -I dts -O dtb -o "$out/mct-v3-node.dtbo" "$out/mct-v3-node.pp.dtso"
cp "$BASE" "$out/stallion-base.dtb"
"$FDTOVERLAY" -i "$out/stallion-base.dtb" -o "$out/stallion-c1-mctv3.dtb" \
    "$out/cpuidle-c1.dtbo" "$out/mct-v3-node.dtbo"
"$DTC" -q -I dtb -O dts -o "$out/stallion-c1-mctv3.dts" "$out/stallion-c1-mctv3.dtb"
# the c1 part must equal what is flashed now
"$FDTOVERLAY" -i "$out/stallion-base.dtb" -o "$out/stallion-c1.dtb" "$out/cpuidle-c1.dtbo"
cmp "$out/stallion-c1.dtb" "$root/cpuidle/out/stallion-cpuidle-c1.dtb"

# 3. vendor_kernel_boot (only the DTB differs from cpuidle's c1 image)
mk() {
    python3 -B -E -s "$MKBOOTIMG" --header_version 4 --pagesize 0x800 --vendor_cmdline '' \
        --dtb "$1" --ramdisk_type 1 --ramdisk_name '' --vendor_ramdisk_fragment "$RAMDISK" \
        --vendor_boot "$2"
}
mk "$out/stallion-c1.dtb" "$out/vkb-c1-check.img"
cmp "$out/vkb-c1-check.img" "$root/build/cpuidle-full/vendor_kernel_boot-c1.img"
rm "$out/vkb-c1-check.img"
mk "$out/stallion-c1-mctv3.dtb" "$out/vendor_kernel_boot-c1-mctv3.img"
cd "$out" && sha256sum ../mctprobe/mctprobe.ko ../mct-v3/zumapro-mct-v3.ko \
    stallion-c1-mctv3.dtb vendor_kernel_boot-c1-mctv3.img
