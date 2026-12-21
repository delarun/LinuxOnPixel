#!/usr/bin/env python3
"""stage-manifest.tsv for modem/build-stage: every staged file, its size and
sha256, and where it came from. Run by build-stage:
  make-manifest.py PROJECT STAGE OPTIONAL WORK
Origins are found by content: a staged file whose sha256 equals a file in a
package's source tree is that file; one that matches none but shares a name
with one is a changed copy (build-stage says how). The vendor chroots are
one line each: their own MANIFEST lists every file."""
import hashlib
import os
import sys
from pathlib import Path

PIN = 'c47c6621f1793e735e4f6627f407bcb9c1184b6a'
project, stage, optional, work = (Path(a) for a in sys.argv[1:5])
pkgsrc = work / 'pkgsrc'


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def origin_name(pkg, rel):
    if pkg == 'modem-sit':
        return f'packages/modem-sit/{rel} (our fork of omamobile-modem-sit @84262924)'
    return f'omamobile@{PIN[:12]}:packages/{pkg}/{rel}'


by_hash, by_name = {}, {}
pinned = project / 'build/cache/ubuntu-mobile/sources' / f'omamobile-{PIN}' / 'packages'
sources = [(n, pinned / n) for n in ('omamobile-modem', 'omamobile-mmd', 'omamobile-gnss',
                                     'omamobile-device-stallion')]
sources.append(('modem-sit', project / 'packages' / 'modem-sit'))
for pkg, pkgdir in sources:
    for f in pkgdir.rglob('*'):
        if f.is_file() and not f.is_symlink() and '/test/' not in str(f):
            rel = f.relative_to(pkgdir)
            by_hash.setdefault(sha(f), []).append((pkg, origin_name(pkg, rel)))
            by_name.setdefault(f.name, origin_name(pkg, rel))
ours = project / 'modem' / 'files'
for f in ours.rglob('*'):
    if f.is_file():
        by_hash.setdefault(sha(f), []).append(('linuxonpixel', f'modem/files/{f.relative_to(ours)} (LinuxOnPixel)'))
built = {
    'omamobile-fp-shim.so': f'built: omamobile@{PIN[:12]}:fingerprint/shim/omamobile-fp-shim.c via '
                            'packages/omamobile-gnss/bionic/Makefile, clang-r596125, AOSP bionic android16-release',
    'libcom.android.tethering.connectivity_native.so': f'built: omamobile@{PIN[:12]}:packages/omamobile-gnss/'
                                                        'bionic/stubs/connectivity_native_stub.c (same build)',
    'libomamobile-sitril-gps.so': f'built: omamobile@{PIN[:12]}:packages/omamobile-gnss/bionic/stubs/'
                                  'sitril_gps_stub.c (same build)',
}
changed = {
    'modem-sit.conf': 'changed copy of packages/modem-sit/etc/omamobile/modem-sit.conf: ims = no, '
                      'ims_pcscf_from_isim = no, voice = cs, rat = lte-gsm-wcdma, country = ru, card = auto',
    'bridge.py': f'changed copy of omamobile@{PIN[:12]}:packages/omamobile-mmd/lib/bridge.py: '
                 "Model 'Exynos Modem 5400' (as upstream/pixelinux/scripts/setup-pixel-telephony:15)",
}
vendor_roots = {'usr/lib/omamobile-vendor/modem/root', 'usr/lib/omamobile-vendor/modem-svc/root'}

print('tree\tpath\ttype\tbytes\tsha256\torigin')
for label, top in (('stage', stage), ('stage-optional', optional)):
    for dirpath, dirnames, filenames in os.walk(top):
        d = Path(dirpath)
        rel_d = d.relative_to(top).as_posix()
        if rel_d in vendor_roots:
            n = sum(len(fs) for _, _, fs in os.walk(d))
            size = sum((Path(r) / x).lstat().st_size for r, _, fs in os.walk(d) for x in fs)
            src = (d.parent / 'SOURCE').read_text().strip()
            print(f'{label}\t/{rel_d}/\tdir\t{size}\t-\tGoogle factory image ({src}) via omamobile@{PIN[:12]}:'
                  f'tools/extract-vendor-chroot -p {d.parent.name} -d stallion: {n} files, listed with sha256 '
                  f'in /{d.parent.relative_to(top).as_posix()}/MANIFEST. Proprietary: never commit or publish')
            dirnames[:] = []
            continue
        for name in sorted(filenames):
            f = d / name
            rel = f.relative_to(top).as_posix()
            if f.is_symlink():
                print(f'{label}\t/{rel}\tsymlink\t-\t-\t-> {os.readlink(f)}')
                continue
            h = sha(f)
            if name in ('MANIFEST', 'SOURCE', 'STUBS') and '/omamobile-vendor/' in '/' + rel:
                o = 'tools/extract-vendor-chroot output'
            elif name in built:
                o = built[name]
            elif h in by_hash:
                cands = by_hash[h]
                o = next((c for pkg, c in cands if pkg in rel), cands[0][1])
            elif name in changed:
                o = changed[name]
            elif name in by_name:
                o = 'CHANGED? differs from ' + by_name[name]
            else:
                o = 'UNKNOWN'
            print(f'{label}\t/{rel}\tfile\t{f.stat().st_size}\t{h}\t{o}')
