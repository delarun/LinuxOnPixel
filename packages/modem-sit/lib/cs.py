# SPDX-License-Identifier: MIT
"""Circuit-switched voice, SMS and USSD layouts ([network] voice = cs).

The layouts are the stock RIL's for the Exynos 5400 (Pixel 10a), recovered
by static analysis only: re/sit-cs-layouts.md in the LinuxOnPixel tree.
Offsets in the comments are absolute in the SIT message, as there (request
payloads start at 0x0c, indication payloads at 0x08). Every builder
zero-fills its whole buffer first, as stock's do. Values the document marks
as inferred or of unknown meaning are named constants below, each saying it
has not been confirmed on hardware.
"""
import struct

from sms_codec import ENC, pack7, unpack7

# ---- DIAL 0x0001 (len 104) -------------------------------------------------

DIAL_LEN = 104 - 12
# SIT call type 1: stock's "gsm voice", used for every non-CDMA RAT.
CALL_TYPE_VOICE = 1
NUMBER_FIELD = 82
# CLIR: 0 subscription default, 1 invocation (hide), 2 suppression (show).
CLIR_DEFAULT = 0


def dial_payload(destination, clir=CLIR_DEFAULT):
    """DIAL as stock's DialHandler builds it for a normal call: call type 1,
    emergency category 0, the number with its '+', TON 0x10 international
    or 0x20 national, NPI 1, CLIR, no UUS, the ECC routing flag 0."""
    digits = destination.encode('ascii')
    if not 1 <= len(digits) <= NUMBER_FIELD or not all(c in b'+0123456789*#' for c in digits):
        raise ValueError('invalid number for a circuit-switched call')
    if clir not in (0, 1, 2):
        raise ValueError('invalid CLIR mode')
    payload = bytearray(DIAL_LEN)
    payload[0] = CALL_TYPE_VOICE                      # 0x0c
    payload[1] = 0                                    # 0x0d emergency service category
    payload[2] = len(digits)                          # 0x0e
    payload[3:3 + len(digits)] = digits               # 0x0f..0x60
    payload[0x61 - 12] = 0x10 if digits[:1] == b'+' else 0x20
    payload[0x62 - 12] = 1                            # ISDN/E.164
    payload[0x63 - 12] = clir
    # 0x64..0x67 stay 0: UUS (never encoded by stock) and the ECC flag.
    return bytes(payload)


# ---- HANGUP 0x0008 (len 20) ------------------------------------------------

# Stock's HangupHandler uses mode 1 ("single", BuildHangup) when its call list
# holds exactly one call and mode 2 ("multi", BuildHangupMulti) otherwise.
# What mode 2 releases (only that call, or its whole group) is NOT verified
# on hardware (open question 3 of the layout notes).
HANGUP_SINGLE = 1
HANGUP_MULTI = 2


def hangup_payload(index, calls_listed):
    """HANGUP for the modem's call index, with stock's mode rule."""
    mode = HANGUP_SINGLE if calls_listed == 1 else HANGUP_MULTI
    return struct.pack('<II', index, mode)


# ---- DTMF 0x0003 (burst, len 77), DTMF_START 0x0005 (len 15) ---------------

DTMF_DIGITS = 64
# DTMF_START's first two payload bytes: stock always sends 0 and 1. Their
# meaning is NOT known and NOT verified on hardware (open question 6).
DTMF_START_FLAG = 0
DTMF_START_FIXED = 1


def dtmf_payload(keys):
    """DTMF (burst): length, then up to 64 ASCII digits."""
    data = keys.encode('ascii')
    if not 1 <= len(data) <= DTMF_DIGITS or not all(c in b'0123456789*#ABCD' for c in data):
        raise ValueError('invalid touch tones')
    return bytes([len(data)]) + data.ljust(DTMF_DIGITS, b'\0')


def dtmf_start_payload(key):
    """DTMF_START for one key (stopped with a bare DTMF_STOP, 0x0006)."""
    if len(key) != 1 or key not in '0123456789*#ABCD':
        raise ValueError('invalid touch tone')
    return bytes([DTMF_START_FLAG, DTMF_START_FIXED, ord(key)])


# ---- IND_CALL_PRESENT_IND 0x0010 / CALL_CONFIRM 0x000f --------------------

# Stock never enables the call-confirm feature (0x000e) and never sends
# CALL_CONFIRM on its own, so the modem is taken to confirm incoming calls
# itself (inferred, NOT verified on hardware). True would answer each 0x0010
# with a bare CALL_CONFIRM, the notes' low-confidence alternative.
CONFIRM_PRESENTED_CALLS = False

# ---- GET_CURRENT_CALLS 0x0000 response ------------------------------------

# Record sizes by protocol version: v1.1, v1.2 (+ audio quality), v1.6
# (+ forwarded number). The version is chosen by the total length.
RECORD_SIZES = (327, 331, 364)
# Stock's parser reads at most this many records.
MAX_CALLS = 9
# Record state, Android's RIL_CallState, as sitd names call states.
CALL_STATES = {0: 'active', 1: 'held', 2: 'dialing', 3: 'ringing-out', 4: 'ringing-in', 5: 'waiting'}
# Number presentation: 0 allowed, 1 restricted, 2 unknown, 3 payphone.
# Stock blanks the number for anything but 0 and 2.
SHOWN = (0, 2)


def current_calls(payload):
    """The call list: one dict per record (state, index, mt, mpty, type,
    number). The caller's name, UUS and the forwarded number are not read.
    Raises ValueError for a length that fits no record size, as stock's
    HasValidLength refuses it."""
    if len(payload) < 4:
        raise ValueError('short call list')
    count = struct.unpack_from('<I', payload)[0]
    # Strict, as stock's HasValidLength: a list read wrongly as empty would
    # end calls that are still up.
    if count == 0:
        if len(payload) != 4:
            raise ValueError('call list length fits no record size')
        return []
    size = next((s for s in RECORD_SIZES if len(payload) == 4 + count * s), None)
    if size is None:
        raise ValueError('call list length fits no record size')
    calls = []
    for i in range(min(count, MAX_CALLS)):
        r = payload[4 + i * size:4 + (i + 1) * size]
        state, index, toa = struct.unpack_from('<BII', r)
        if state not in CALL_STATES:
            raise ValueError('unknown call state')
        length = min(r[0x0e], NUMBER_FIELD)
        digits = r[0x0f:0x0f + length].split(b'\0', 1)[0].decode('ascii', 'replace')
        presentation = struct.unpack_from('<I', r, 0x61)[0]
        if presentation not in SHOWN:
            digits = ''
        elif toa == 0x91 and digits and not digits.startswith('+'):
            digits = '+' + digits
        calls.append(dict(state=CALL_STATES[state], index=index, mpty=r[0x09] == 1, mt=r[0x0a] == 1,
                          type=r[0x0c], number=digits))
    return calls


# ---- GET_LAST_CALL_FAIL_CAUSE 0x0002 response ------------------------------

CAUSE_UNSPECIFIED = 0xffff
# 3GPP TS 24.008 cause numbers: normal clearing, and the far end's refusals
# (busy, no answer, rejected).
CAUSE_NORMAL = (16, 31)
CAUSE_REFUSED = (17, 18, 19, 21)


def fail_cause(payload):
    """u32 at 0x0c; stock reports 0xffff (unspecified) with no payload."""
    return struct.unpack_from('<I', payload)[0] if len(payload) >= 4 else CAUSE_UNSPECIFIED


def end_reason(cause):
    """sitd's call end reason: 'terminated' for normal clearing, 'refused'
    when the far end was busy, didn't answer or rejected the call (the
    D-Bus side shows it as refused-or-busy for an outgoing call), else
    'error'."""
    if cause in CAUSE_NORMAL:
        return 'terminated'
    if cause in CAUSE_REFUSED:
        return 'refused'
    return 'error'


# ---- GET_CS_REG_STATE 0x0700 response --------------------------------------

# Android's RegState: the stock adapter passes 1-5, 10, 12-14, 20 and 50
# through and reads everything else as 0; 10-14 are the emergency-only forms.
REG_STATES = {0: 'not-registered', 1: 'home', 2: 'searching', 3: 'denied', 5: 'roaming',
              10: 'not-registered', 12: 'searching', 13: 'denied'}


def cs_registration(payload):
    """(state name, reg state, reject cause, RAT) from 0x0c, 0x0d, 0x0e."""
    if len(payload) < 3:
        raise ValueError('short CS registration state')
    return REG_STATES.get(payload[0], 'unknown'), payload[0], payload[1], payload[2]


# ---- SET/GET_PREFERRED_NTW_TYPE 0x070a / 0x070b ----------------------------

# [network] rat -> the SIT value (Android's legacy preferred network type;
# stock maps 0-12 through unchanged). gsm-wcdma is Android's
# NETWORK_MODE_WCDMA_PREF (0), GSM and WCDMA with WCDMA preferred. That the
# modem honours these as Android names them (and that this request, not
# SET_ALLOW_NETWORK 0x074f, is what restricts the RATs on this firmware) is
# NOT verified on hardware.
NETWORK_TYPES = {'gsm': 1, 'wcdma': 2, 'gsm-wcdma': 0, 'lte-gsm-wcdma': 9}
RATS = ('auto',) + tuple(NETWORK_TYPES)


def network_type_payload(value):
    return struct.pack('<I', value)


def network_type(payload):
    if len(payload) < 4:
        raise ValueError('short preferred network type')
    return struct.unpack_from('<I', payload)[0]


# ---- SEND_USSD 0x0505 (len 197) / IND_ON_USSD 0x0510 -----------------------

USSD_DATA = 182
# CBS DCS 0x0f: GSM 7-bit default alphabet, language unspecified (stock's
# BuildSendUssd).
USSD_DCS = 0x0f
# TS 23.038 6.1.2.3.1: when the packed text leaves 7 spare bits, they carry
# CR so the receiver doesn't read an '@'. Whether stock's packing_gsm7bit
# does this is NOT verified (it isn't visible in the layout notes).
USSD_CR_PAD = True
# IND_ON_USSD status, taken as Android's USSD mode (the stock table maps
# 1..5 onto themselves). Names are from Android, NOT verified on hardware.
USSD_STATUS = {0: 'notify', 1: 'request', 2: 'released', 3: 'local-client', 4: 'not-supported',
               5: 'timeout'}


def ussd_payload(text, *, reply=False):
    """SEND_USSD with GSM 7-bit packed text: 0x0c 0 for a new request or 1
    for a reply in a session the network keeps open (an IND_ON_USSD with
    status 1), 0x0d DCS 0x0f, 0x0e data length in bytes, 0x0f data."""
    if not isinstance(text, str) or not text or any(c not in ENC for c in text):
        raise ValueError('USSD text must be GSM 7-bit characters')
    septets = [v for c in text for v in ENC[c]]
    if USSD_CR_PAD and len(septets) % 8 == 7:
        septets.append(0x0d)
    _, data = pack7(septets)
    if len(data) > USSD_DATA:
        raise ValueError('USSD text too long')
    payload = bytearray(197 - 12)
    payload[0:3] = bytes([1 if reply else 0, USSD_DCS, len(data)])
    payload[3:3 + len(data)] = data
    return bytes(payload)


def ussd_text(dcs, data):
    """USSD text by its CBS data coding scheme (TS 23.038 section 5)."""
    group = dcs >> 4
    if group in (0x4, 0x5, 0x6, 0x7, 0x9):
        if dcs & 0x20:
            raise ValueError('compressed USSD text')
        alphabet = (dcs >> 2) & 3
    elif dcs == 0x11:
        # UCS2 preceded by a two-octet language indication.
        return data[2:].decode('utf-16-be', 'replace')
    elif group == 0xf:
        alphabet = 1 if dcs & 4 else 0
    elif group in (0x0, 0x1, 0x2, 0x3):
        alphabet = 0
    else:
        raise ValueError('unsupported USSD coding')
    if alphabet == 2:
        return data.decode('utf-16-be', 'replace')
    if alphabet == 1:
        return data.decode('latin-1')
    count = len(data) * 8 // 7
    text = unpack7(data, count)
    # 7 spare bits at the end hold CR when the sender pads as TS 23.038 asks.
    if count % 8 == 0 and text.endswith('\r'):
        text = text[:-1]
    return text


def ussd_indication(packet):
    """IND_ON_USSD: dict(status, dcs, text). 0x08 status, 0x09 DCS,
    0x0a length (stock ignores one above 182), 0x0b data."""
    if len(packet) < 11 or struct.unpack_from('<H', packet, 2)[0] != 0x0510:
        raise ValueError('short or incorrect USSD indication')
    status, dcs, length = packet[8:11]
    if length > USSD_DATA or len(packet) < 11 + length:
        raise ValueError('truncated USSD indication')
    return dict(status=USSD_STATUS.get(status, f'unknown {status}'), dcs=dcs,
                text=ussd_text(dcs, bytes(packet[11:11 + length])) if length else '')


# ---- SEND_SMS 0x0100 (len 271) ---------------------------------------------

SEND_SMS_LEN = 271 - 12
TPDU_FIELD = 244
# 0x0c "domain": stock copies the property vendor.radio.smsdomain (0-3,
# default 0). What the values select is NOT verified; 0 is stock's default.
SMS_DOMAIN = 0
# The response's payload starts with the message reference (0x0c); the rest
# of its layout is of medium confidence. Shorter than this, the outcome is
# treated as unknown. NOT verified on hardware.
SEND_SMS_RESPONSE = 1


def send_sms_payload(smsc, tpdu):
    """SEND_SMS: 0x0c domain, 0x0d SMSC length, 0x0e SMSC (12 bytes, as
    GET_SMSC_ADDR's 13-byte answer carries length and address), 0x1a TPDU
    length, 0x1b TPDU (up to 244 bytes)."""
    if len(smsc) != 13 or not 1 <= smsc[0] <= 12:
        raise ValueError('invalid SMSC address')
    if not 1 <= len(tpdu) <= TPDU_FIELD:
        raise ValueError('invalid TPDU length')
    payload = bytearray(SEND_SMS_LEN)
    payload[0] = SMS_DOMAIN
    payload[1:14] = smsc
    payload[14] = len(tpdu)
    payload[15:15 + len(tpdu)] = tpdu
    return bytes(payload)
