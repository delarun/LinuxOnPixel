#!/usr/bin/env bash
# Rebuild vendor_kernel_boot.img with a cpuidle DTB, everything else exactly as
# the flashed build/usbroot/vendor_kernel_boot.img (same usbroot initramfs, same
# mkbootimg arguments as omamobile-boot-images). First rebuilds the flashed image
# from the original DTB and requires a byte-identical result, so the only
# difference in the new images is the DTB.
# Run cpuidle/build.sh first. Writes only cpuidle/out/.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
O=$root/build/cache/ubuntu-mobile/kernel/out-stallion
MKBOOTIMG=$root/build/cache/ubuntu-mobile/kernel/toolchain/mkbootimg/mkbootimg.py
RAMDISK=$root/build/usbroot/initramfs.cpio.lz4
FLASHED=$root/build/usbroot/vendor_kernel_boot.img
out=$here/out

mk() { # $1 dtb, $2 output
    python3 -B -E -s "$MKBOOTIMG" --header_version 4 --pagesize 0x800 --vendor_cmdline '' \
        --dtb "$1" --ramdisk_type 1 --ramdisk_name '' --vendor_ramdisk_fragment "$RAMDISK" \
        --vendor_boot "$2"
}

mk "$O/stallion/stallion-overlaid.dtb" "$out/vendor_kernel_boot-rebuilt-original.img"
cmp "$out/vendor_kernel_boot-rebuilt-original.img" "$FLASHED"
echo "reproducible: the rebuilt original equals $FLASHED"
rm "$out/vendor_kernel_boot-rebuilt-original.img"
for v in c1 full; do
    mk "$out/stallion-cpuidle-$v.dtb" "$out/vendor_kernel_boot-cpuidle-$v.img"
done
(cd "$out" && sha256sum vendor_kernel_boot-cpuidle-*.img "$FLASHED")
