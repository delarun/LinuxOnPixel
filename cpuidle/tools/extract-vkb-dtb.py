#!/usr/bin/env python3
"""Extract the DTB section of an Android vendor_boot / vendor_kernel_boot v3/v4
image and split it into individual FDT blobs.

usage: extract-vkb-dtb.py IMAGE OUTDIR
"""
import os
import struct
import sys


def main():
    img, outdir = sys.argv[1], sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    with open(img, "rb") as f:
        data = f.read()
    if data[:8] != b"VNDRBOOT":
        sys.exit("not a vendor boot image")
    ver, page, kaddr, raddr, rsize = struct.unpack_from("<5I", data, 8)
    off = 8 + 20 + 2048  # cmdline
    tags_addr, = struct.unpack_from("<I", data, off); off += 4
    name = data[off:off + 16].rstrip(b"\0"); off += 16
    hdr_size, dtb_size = struct.unpack_from("<2I", data, off); off += 8
    dtb_addr, = struct.unpack_from("<Q", data, off); off += 8
    print(f"version={ver} page={page} ramdisk_size={rsize} name={name!r} "
          f"header_size={hdr_size} dtb_size={dtb_size} dtb_addr={dtb_addr:#x}")
    if ver >= 4:
        tsize, tnum, tesz, bcsize = struct.unpack_from("<4I", data, off)
        print(f"ramdisk_table size={tsize} entries={tnum} entry_size={tesz} bootconfig={bcsize}")

    def pages(n):
        return (n + page - 1) // page * page

    dtb_off = pages(hdr_size) + pages(rsize)
    blob = data[dtb_off:dtb_off + dtb_size]
    with open(os.path.join(outdir, "dtb-section.bin"), "wb") as f:
        f.write(blob)
    # split concatenated FDTs
    i, n = 0, 0
    while i + 8 <= len(blob):
        magic, total = struct.unpack_from(">2I", blob, i)
        if magic != 0xD00DFEED:
            print(f"stop at {i:#x}: magic {magic:#x}")
            break
        path = os.path.join(outdir, f"stock-{n}.dtb")
        with open(path, "wb") as f:
            f.write(blob[i:i + total])
        print(f"{path}: offset {i:#x} size {total}")
        i += total
        n += 1


if __name__ == "__main__":
    main()
