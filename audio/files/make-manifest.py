#!/usr/bin/env python3
"""audio/stage-manifest.tsv: every staged path, its size and sha256, where it
came from and what it does on the Pixel 10a. Run by audio/build-stage:
  make-manifest.py PROJECT STAGE > stage-manifest.tsv
Origins are found by content (sha256 equal to a file of a source tree)."""
import hashlib
import os
import re
import sys
from pathlib import Path

PIN = 'c47c6621f1793e735e4f6627f407bcb9c1184b6a'
project, stage = Path(sys.argv[1]), Path(sys.argv[2])


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


by_hash = {}
pinned = project / 'build/cache/ubuntu-mobile/sources' / f'omamobile-{PIN}' / 'packages'
for pkg in ('omamobile-audio', 'omamobile-device-stallion'):
    for f in sorted((pinned / pkg).rglob('*')):
        if f.is_file() and not f.is_symlink() and '/test/' not in str(f):
            by_hash.setdefault(sha(f), f'omamobile@{PIN[:12]}:packages/{pkg}/{f.relative_to(pinned / pkg)}')
fw_origin = {
    'tas2572-1-1amp-reg.bin': 'linux-firmware ti/audio/tas257x/tas2572-1-1amp-reg.bin (Arch linux-firmware-ti '
                              '1:20261019-1, zstd -d; sha256 = pixelinux devices/stallion/audio/firmware.sha256); '
                              'licence LICENCE.ti-tspa, redistributable',
    'tas2572-2-1amp-reg.bin': 'linux-firmware ti/audio/tas257x/tas2572-2-1amp-reg.bin (same package, zstd -d, '
                              'same hash check); licence LICENCE.ti-tspa, redistributable',
    'LICENCE.ti-tspa': 'linux-firmware LICENCE.ti-tspa (Arch linux-firmware-ti 1:20261019-1)',
    'WHENCE.ti-tas257x': 'linux-firmware WHENCE, the ti-tas257x entry (Arch linux-firmware-whence)',
}
files = project / 'audio' / 'files'
for f in sorted(files.rglob('*')):
    if f.is_file():
        rel = f.relative_to(files)
        by_hash.setdefault(sha(f), fw_origin.get(f.name, f'audio/files/{rel} (LinuxOnPixel)'))
vendor = project / 'build/vendor-fw/out/usr/lib/firmware/updates/ti_sp_tuning-stallion.bin'
if vendor.exists():
    by_hash.setdefault(sha(vendor), 'Google factory image CP4A.261205.008.B4 vendor.img /firmware/ti_sp_tuning.bin '
                       '(via build/vendor-fw/out, tools/extract-vendor-firmware -d stallion). '
                       'Proprietary: never commit or publish')

# What each path does on stallion. First match wins.
ROLES = [
    (r'/firmware/updates/(Top|Bottom)-tas2572RCA1\.bin$', 'active: the amplifier register profile tas2781 requests (fixes the -22)'),
    (r'/firmware/updates/ti_sp_tuning-stallion\.bin$', 'opt-in: AoC speaker-protection tuning (already on the phone)'),
    (r'/conf\.d/aoc-snd-card/google,stallion-aoc-snd-card\.conf$', 'active: UCM entry for this card'),
    (r'/ucm2/Google/tegu/HiFi\.conf$', 'active: the HiFi verb the stallion entry includes'),
    (r'/56-omamobile-stallion-aoc\.conf$', 'active: WirePlumber rule, speaker ceiling -10 dB'),
    (r'/54-omamobile-no-voice-call-restore\.conf$|/omamobile-no-voice-call-restore\.lua$',
     'loaded, no effect here (acts on a "Voice Call" profile, which stallion has not)'),
    (r'/omamobile-stallion-speaker-tuning\.service$|/src/stallion-speaker-tuning\.c$|/build-speaker-tuning$',
     'opt-in: speaker tuning (needs /etc/omamobile/speaker-tuning-enable)'),
    (r'/linuxonpixel/audio/|linuxonpixel-stallion-audio-check|/LICENSE\.omamobile$', 'active: LinuxOnPixel helper'),
    (r'/licenses/', 'licence'),
    (r'google,tegu-|52-omamobile-tegu', 'inert: Pixel 9a card only'),
    (r'google,raven-|/Google/raven/|53-omamobile-raven', 'inert: Pixel 6 Pro card only'),
    (r'google,husky-|/Google/husky/|55-omamobile-husky', 'inert: Pixel 8 Pro card only'),
    (r'/Google/cheetah/|/conf\.d/aoc-snd-card/aoc-snd-card\.conf$|51-omamobile-aoc\.conf$',
     'inert: Pixel 7 Pro (card google,aoc-snd-card) only'),
    (r'60-omamobile-speaker-loudness\.conf$', 'inert: filter matches card google,aoc-snd-card (7 Pro) only'),
    (r'cs35l41|omamobile-audio\.conf$|speaker-protection|speaker-watch|earpiece|audio-mics|speaker_dsp|'
     r'speaker_response|verified-firmware|speaker-eq|speaker-orient|/etc/omamobile/speaker\.conf$',
     'inert: Pixel 7 Pro CS35L41 protection; nothing enabled'),
]


def role(path):
    for pattern, text in ROLES:
        if re.search(pattern, path):
            return text
    return '?'


print('path\ttype\tbytes\tsha256\tsource\ton stallion')
for p in sorted(stage.rglob('*')):
    rel = '/' + str(p.relative_to(stage))
    if p.is_symlink():
        print(f'{rel}\tsymlink\t-\t-\t-> {os.readlink(p)}\t{role(rel)}')
    elif p.is_file():
        h = sha(p)
        print(f'{rel}\tfile\t{p.stat().st_size}\t{h}\t{by_hash.get(h, "?")}\t{role(rel)}')
