# SPDX-License-Identifier: MIT
"""Saved, reversible radio settings; the originals are kept in RAM only."""
import struct

from cs import network_type, network_type_payload
from data_call import private_write
from paths import RUN

SAVED_USAGE = RUN / 'original-usage-setting.bin'
SAVED_NR = RUN / 'original-nr-mode.bin'


def nr_mode(client, restore=False):
    # SET_NR_MODE: one byte; GET_NR_MODE returns it. On this phone,
    # changing 3 to 0 returned NR (RAT 21) to LTE (RAT 14) and recovered
    # actual DNS/HTTPS traffic. Preserve the opaque original byte.
    current = client.request(0x0749)
    if len(current) != 1:
        raise RuntimeError('unexpected NR mode response')
    if restore:
        target = SAVED_NR.read_bytes()
        if len(target) != 1:
            raise RuntimeError('invalid saved NR mode')
    else:
        if SAVED_NR.exists():
            # An earlier start-up on this CP (sitd started again in the same
            # boot) already set mode 0 and kept the original: nothing to do.
            if current == b'\0':
                print('verified NR mode 0 (set by an earlier start-up this boot)', flush=True)
                return
            raise RuntimeError('NR experiment already active')
        private_write(SAVED_NR, current)
        target = b'\0'
    client.request(0x0748, target, timeout=30)
    if client.request(0x0749) != target:
        raise RuntimeError('NR mode did not reach requested value')
    if restore:
        SAVED_NR.unlink()
    print('verified NR mode', target[0], flush=True)


def usage_setting(client, restore=False):
    # Stock usage-setting handler accepts 1/2 unchanged; the builder sends
    # a u32. Android's UsageSetting defines voice=1, data=2.
    current = client.request(0x0957)
    valid = (struct.pack('<I', 1), struct.pack('<I', 2))
    if current not in valid:
        raise RuntimeError('unexpected usage setting')
    if restore:
        target = SAVED_USAGE.read_bytes()
        if target not in valid:
            raise RuntimeError('invalid saved usage setting')
    else:
        if SAVED_USAGE.exists():
            raise RuntimeError('usage experiment already active')
        private_write(SAVED_USAGE, current)
        target = valid[1]
    client.request(0x0956, target)
    if client.request(0x0957) != target:
        raise RuntimeError('usage setting did not reach requested value')
    if restore:
        SAVED_USAGE.unlink()
    print('verified usage setting', struct.unpack('<I', target)[0], flush=True)


def preferred_network_type(client, target):
    """SET_PREFERRED_NTW_TYPE (0x070a, u32) to target, verified with
    GET_PREFERRED_NTW_TYPE (0x070b); nothing is sent when the modem already
    has it. Codes only in the log. The original isn't kept for a restore:
    [network] rat names the wanted type at every start, and auto (the
    default) never touches it."""
    current = network_type(client.request(0x070b))
    if current == target:
        print('verified preferred network type', target, '(already set)', flush=True)
        return
    # Stock's NetworkService waits up to 30 s for this answer.
    client.request(0x070a, network_type_payload(target), timeout=30)
    if network_type(client.request(0x070b)) != target:
        raise RuntimeError('preferred network type did not reach requested value')
    print('verified preferred network type', target, f'(was {current})', flush=True)


# SIT RAT bitmaps for SET_ALLOW_NETWORK (0x074f), keyed by the preferred network
# type code (re/sit-cs-layouts.md, "0x074f SET_ALLOW_NETWORK"). On the Pixel 10a
# (S5400, December 2026 firmware) SET_PREFERRED_NTW_TYPE alone was accepted and
# read back as GSM-only, yet the modem still camped on LTE (2026-12-21), so the
# bitmap stock Android sends for setAllowedNetworkTypesBitmap is set as well.
ALLOWED_BITMAPS = {1: 0x206, 2: 0x178, 0: 0x37e, 9: 0x3fe}


def allowed_network_types(client, network_type_code):
    """SET_ALLOW_NETWORK (0x074f, u32 bitmap) for the given preferred network
    type, verified with GET_ALLOW_NETWORK (0x0750). Sent only when it differs."""
    target = ALLOWED_BITMAPS.get(network_type_code)
    if target is None:
        return
    current = network_type(client.request(0x0750))
    if current == target:
        print(f'verified allowed network bitmap 0x{target:x} (already set)', flush=True)
        return
    client.request(0x074f, network_type_payload(target), timeout=30)
    after = network_type(client.request(0x0750))
    if after != target:
        raise RuntimeError(f'allowed network bitmap is 0x{after:x}, wanted 0x{target:x}')
    print(f'verified allowed network bitmap 0x{target:x} (was 0x{current:x})', flush=True)
