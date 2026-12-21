# SPDX-License-Identifier: MIT
"""The eSIM chip's (eUICC's) ISD-R over SIT, for lpac.

lpac (github.com/estkme-group/lpac, packages/lpac) does the SGP.22 side:
downloading, enabling, disabling and deleting profiles. With its "stdio" APDU
driver it writes one JSON request per line and reads one JSON reply per line;
omamobile-esim answers those requests here with three SIT requests, read from
the stock protocol library and confirmed on a Pixel 7 Pro
(device/cheetah/MODEM-SIT-RESEARCH.md section 3.2; offsets after the 12-byte
header, little endian):

  OPEN_SIM_CHANNEL 0x020d           u8 AID length, AID (16 bytes, zero padded)
    answer                          u32 channel, SW1, SW2, s16 length, select response
  TRANSMIT_SIM_APDU_CHANNEL 0x020f  u32 channel, CLA, INS, P1, P2, P3 (u32 each),
                                    u16 data length, data, then as many zero bytes
                                    again (stock sends 38 + twice the data length)
    answer                          SW1, SW2, s16 length, data
  CLOSE_SIM_CHANNEL 0x020e          u32 channel

The modem sends the class byte as given, so it must name the channel (a bare
0x80 is answered 6E00). lpac writes (CLA & 0xF0) | channel, which is the ISO
7816-4 form only for channels 1 to 3, so the class byte is rebuilt here for
the one channel this side opened (class_for).

Which stack: the eUICC is the embedded physical slot (0 on cheetah) whose
GET_SIM_STATUS carries an EID (its extension after the application records:
no-profile flag, physical slot, ATR, ICCID, then the EID's length). Without a
slot mapping it sits on the second stack (/dev/umts_ipc1); with sim_slot =
esim (#1207) it is on sitd's (/dev/umts_ipc0). Each stack has one owner at a
time, under the lock file its owner takes (ipc0.lock is sitd's), so this
never runs beside sitd on the same stack. ipc1.lock is held for the whole
lpac session: a slot mapping should not be sent while it is held.

Kept narrow on purpose: a channel only to the ISD-R; on it only STORE DATA
(INS E2, which carries every ES10 command) and GET RESPONSE (INS C0) in the
proprietary class; no SELECT, MANAGE CHANNEL, SIM_IO, PIN, NV or
subscription request. Only request names and status words are ever logged:
never an EID, ICCID or APDU payload.
"""
import fcntl
import json
import os
import select
import struct
import time

from paths import RUN, open_channel

GET_SIM_STATUS = 0x0200
OPEN_CHANNEL = 0x020d
CLOSE_CHANNEL = 0x020e
TRANSMIT_CHANNEL = 0x020f
ALLOWED = frozenset({GET_SIM_STATUS, OPEN_CHANNEL, CLOSE_CHANNEL, TRANSMIT_CHANNEL})
NAMES = {GET_SIM_STATUS: 'GET_SIM_STATUS', OPEN_CHANNEL: 'OPEN_SIM_CHANNEL',
         CLOSE_CHANNEL: 'CLOSE_SIM_CHANNEL', TRANSMIT_CHANNEL: 'TRANSMIT_SIM_APDU_CHANNEL'}

ISD_R = bytes.fromhex('A0000005591010FFFFFFFF8900000100')   # SGP.22 2.2.3
STORE_DATA, GET_RESPONSE = 0xE2, 0xC0

# The two SIT stacks, their devices and the lock files their owner holds
# (ipc0.lock is sitd's own, sit.Sit).
STACKS = {
    0: (os.environ.get('OMAMOBILE_SIT_DEVICE', '/dev/umts_ipc0'), 'ipc0.lock'),
    1: (os.environ.get('OMAMOBILE_SIT_DEVICE_ESIM', '/dev/umts_ipc1'), 'ipc1.lock'),
}
# The eUICC's physical slot (GET_SLOT_STATUS and GET_SIM_STATUS on cheetah:
# 0 the eUICC, 1 the tray). A removable eUICC card in the tray is used only
# when this names its slot.
EMBEDDED_SLOT = int(os.environ.get('OMAMOBILE_ESIM_PHYSICAL_SLOT', '0'))
DEBUG = os.environ.get('OMAMOBILE_ESIM_DEBUG') == '1'
TRANSMIT_TIMEOUT = 180
NUDGE_AFTER = 3     # seconds of silence before a TRANSMIT's link is nudged

# GET_SIM_STATUS: three bytes, 63-byte application records, then the
# extension (sit_sim_get_sim_status_rsp_ext): no-profile flag, physical slot,
# ATR length and 33 bytes, ICCID length and 10 bytes, EID length and 16.
APP_RECORD = 63
EXT_EID_LENGTH = 3 + 33 + 1 + 10


class EsimError(RuntimeError):
    pass


class Busy(EsimError):
    pass


def euicc_status(payload):
    """(has an EID, physical slot, has a profile) from a GET_SIM_STATUS
    answer, or None when it has no extension. Reads only the no-profile flag,
    the physical slot and the EID length byte."""
    if len(payload) < 3 or payload[2] > 8:
        raise EsimError('unexpected SIM status layout')
    ext = payload[3 + payload[2] * APP_RECORD:]
    if len(ext) <= EXT_EID_LENGTH:
        return None
    return ext[EXT_EID_LENGTH] > 0, ext[1], ext[0] == 0


def split_apdu(apdu):
    """(cla, ins, p1, p2, p3, data) of the short APDUs lpac sends to the
    ISD-R: STORE DATA (header, Lc, data) or GET RESPONSE (header, Le)."""
    if len(apdu) < 5:
        raise EsimError('APDU too short')
    cla, ins, p1, p2, p3 = apdu[:5]
    if cla & 0x80 == 0:
        raise EsimError(f'class {cla:02X}: only the proprietary class lpac uses')
    if ins == STORE_DATA:
        if p3 == 0 or len(apdu) != 5 + p3:
            raise EsimError('STORE DATA length does not match Lc')
        return cla, ins, p1, p2, p3, bytes(apdu[5:])
    if ins == GET_RESPONSE:
        if len(apdu) != 5 or p1 or p2:
            raise EsimError('malformed GET RESPONSE')
        return cla, ins, p1, p2, p3, b''
    raise EsimError(f'instruction {ins:02X}: only STORE DATA and GET RESPONSE')


def class_for(cla, channel):
    """The proprietary class byte naming the channel (ISO 7816-4 5.4.1):
    channels 1-3 in bits 1-2, 4-19 as 0x40 | (channel - 4). Bits b3-b4
    (secure messaging) are always clear."""
    if 1 <= channel <= 3:
        return (cla & 0x80) | channel
    if 4 <= channel <= 19:
        return (cla & 0x80) | 0x40 | (channel - 4)
    raise EsimError('logical channel out of range')


def open_request(aid):
    return bytes([len(aid)]) + aid.ljust(16, b'\0')


def open_answer(payload):
    if len(payload) < 8:
        raise EsimError('short OPEN_SIM_CHANNEL answer')
    channel, sw1, sw2, _ = struct.unpack_from('<IBBh', payload)
    return channel, sw1, sw2


def transmit_request(channel, apdu):
    """lpac's channel bits are not trusted: (CLA & 0xF0) | channel is only
    ISO for channels 1-3. lpac's low nibble must still match the channel's."""
    cla, ins, p1, p2, p3, data = split_apdu(apdu)
    if cla & 0x0F != channel & 0x0F:
        raise EsimError('APDU names another channel')
    return (struct.pack('<IIIIIIH', channel, class_for(cla, channel), ins, p1, p2, p3, len(data))
            + data + bytes(len(data)))


def transmit_answer(payload):
    """The response APDU (data, then SW1 SW2) lpac expects."""
    if len(payload) < 4:
        raise EsimError('short TRANSMIT answer')
    sw1, sw2, length = struct.unpack_from('<BBh', payload)
    if length < 0 or 4 + length > len(payload):
        raise EsimError('bad TRANSMIT answer length')
    return payload[4:4 + length] + bytes([sw1, sw2])


class Stack:
    """One SIT stack, owned exclusively while open."""

    BUSY = {0: 'SIM stack 0 is in use by omamobile-sitd',
            1: 'the eSIM stack is in use (another omamobile-esim?)'}

    def __init__(self, number, log=lambda _m: None):
        device, lock_name = STACKS[number]
        self.number = number
        self.log = log
        os.makedirs(RUN, mode=0o700, exist_ok=True)
        self.lock = os.open(os.path.join(RUN, lock_name), os.O_CREAT | os.O_RDWR | os.O_CLOEXEC, 0o600)
        try:
            fcntl.flock(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            os.close(self.lock)
            raise Busy(self.BUSY[number]) from None
        try:
            self.fd = open_channel(device)
        except BaseException:
            os.close(self.lock)
            raise
        self.token = int.from_bytes(os.urandom(4), 'little') & 0x7fffffff
        self.buffer = bytearray()
        self.channels = set()

    def close(self):
        for channel in sorted(self.channels):
            try:
                self.close_channel(channel)
            except (EsimError, OSError) as error:
                self.log(f'eSIM: channel {channel} is still open on the modem: {error}')
        os.close(self.fd)
        os.close(self.lock)

    def _packet(self, deadline):
        while True:
            if len(self.buffer) >= 6:
                kind, _, _, length = struct.unpack_from('<BBHH', self.buffer)
                if kind not in (1, 2) or not (8 if kind == 2 else 12) <= length <= 32768:
                    raise EsimError('invalid SIT framing')
                if len(self.buffer) >= length:
                    packet = bytes(self.buffer[:length])
                    del self.buffer[:length]
                    return packet
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            ready, _, _ = select.select([self.fd], [], [], remaining)
            if not ready:
                return None
            try:
                chunk = os.read(self.fd, 65536)
            except BlockingIOError:
                continue
            if not chunk:
                raise EsimError('SIT channel closed')
            self.buffer.extend(chunk)
            if len(self.buffer) > 65536:
                raise EsimError('SIT receive limit exceeded')

    def _send(self, ident, payload):
        if ident not in ALLOWED:
            raise EsimError('request outside the eSIM allow-list')
        self.token = (self.token + 1) & 0xffffffff
        data = struct.pack('<BBHHIBB', 0, 0, ident, 12 + len(payload), self.token, 0, 0) + payload
        if os.write(self.fd, data) != len(data):
            raise EsimError('short SIT write')
        return self.token, len(data)

    def request(self, ident, payload=b'', timeout=10, nudge=False):
        start = time.monotonic()
        token, length = self._send(ident, payload)
        deadline = start + timeout
        while True:
            packet = self._packet(min(deadline, time.monotonic() + NUDGE_AFTER) if nudge else deadline)
            if packet is None and nudge and time.monotonic() < deadline:
                # During a profile load the modem held a TRANSMIT answer (180 s
                # and more) until the AP sent it something else, with no
                # cp2ap_wakeup and nothing in the FMT ring meanwhile; the next
                # message brought it at once (NOTES 2026-12-07; cause unknown).
                # A read-only status request is that message.
                self.debug(f'{NAMES[ident]}: silent for {time.monotonic() - start:.1f} s, nudging the link')
                self._send(GET_SIM_STATUS, b'')
                continue
            if packet is None:
                self.debug(f'{NAMES[ident]} len {length}: no answer after {time.monotonic() - start:.1f} s')
                raise EsimError(f'{NAMES[ident]}: no answer')
            kind, _, message, _ = struct.unpack_from('<BBHH', packet)
            if kind == 2:
                self.debug(f'indication 0x{message:04x} len {len(packet)}')
                continue    # this stack's indications are sitd's business, not ours
            if message == ident and struct.unpack_from('<I', packet, 6)[0] == token:
                self.debug(f'{NAMES[ident]} len {length}: error {packet[10]}, answer len {len(packet)}, '
                           f'{(time.monotonic() - start) * 1000:.0f} ms')
                if packet[10]:
                    raise EsimError(f'{NAMES[ident]}: modem error {packet[10]}')
                return packet[12:]
            self.debug(f'stray answer 0x{message:04x} len {len(packet)} error {packet[10]}')

    def debug(self, message):
        """OMAMOBILE_ESIM_DEBUG=1: request names, lengths, modem errors and
        timings; never a payload."""
        if DEBUG:
            self.log('eSIM debug: ' + message)

    def euicc(self):
        return euicc_status(self.request(GET_SIM_STATUS))

    def open_channel(self, aid):
        if bytes(aid) != ISD_R:
            raise EsimError('a channel opens only to the ISD-R')
        if self.channels:
            raise EsimError('the ISD-R is already open')
        channel, sw1, sw2 = open_answer(self.request(OPEN_CHANNEL, open_request(ISD_R)))
        self.log(f'eSIM: {NAMES[OPEN_CHANNEL]} -> {sw1:02X}{sw2:02X}')
        # 61xx: the select worked and its FCI waits (a T=0 card).
        if ((sw1, sw2) != (0x90, 0x00) and sw1 != 0x61) or not 1 <= channel <= 19:
            if 1 <= channel <= 19:
                try:   # the modem may hold it even though the select failed
                    self.request(CLOSE_CHANNEL, struct.pack('<I', channel))
                except (EsimError, OSError) as error:
                    self.log(f'eSIM: closing the failed channel {channel}: {error}')
            raise EsimError(f'the ISD-R did not open (SW {sw1:02X}{sw2:02X})')
        self.channels.add(channel)
        return channel

    def close_channel(self, channel):
        if channel not in self.channels:
            raise EsimError('channel not opened here')
        self.request(CLOSE_CHANNEL, struct.pack('<I', channel))
        self.channels.discard(channel)

    def transmit(self, apdu):
        if len(self.channels) != 1:
            raise EsimError('no ISD-R channel open')
        channel = next(iter(self.channels))
        if DEBUG and len(apdu) >= 5:
            self.debug(f'APDU INS {apdu[1]:02X} P1 {apdu[2]:02X} P2 {apdu[3]:02X} P3 {apdu[4]}')
        # A profile load's STORE DATA can keep the eUICC busy for more than 30 s
        # (an ISD-P being created: one answered after over 30 s on the 7 Pro).
        answer = transmit_answer(self.request(TRANSMIT_CHANNEL, transmit_request(channel, apdu),
                                              timeout=TRANSMIT_TIMEOUT, nudge=True))
        self.debug(f'  SW {answer[-2]:02X}{answer[-1]:02X}, {len(answer) - 2} bytes')
        return answer


def find_euicc(stacks=(1, 0), log=lambda _m: None, factory=Stack):
    """The open Stack whose card is the embedded eUICC, the second stack
    first. Busy when the stack it may be on can't be taken."""
    busy = {}
    for number in stacks:
        try:
            stack = factory(number, log)
        except Busy as error:
            busy[number] = error
            continue
        try:
            status = stack.euicc()
        except EsimError as error:
            log(f'eSIM: stack {number}: {error}')
            status = None
        if status and status[0]:
            if status[1] == EMBEDDED_SLOT:
                log(f'eSIM: the eUICC is on SIM stack {number}')
                return stack
            log(f'eSIM: stack {number} has a removable eUICC in physical slot {status[1]}; '
                'set OMAMOBILE_ESIM_PHYSICAL_SLOT to use it')
        stack.close()
    if 1 in busy:
        raise busy[1]
    if 0 in busy:
        raise Busy('the eUICC is not on the eSIM stack, and SIM stack 0 is in use by omamobile-sitd '
                   '(sim_slot = esim?): stop it first (systemctl stop omamobile-sitd). sitd does '
                   'not start again on the same modem boot: reboot afterwards to get service back')
    raise EsimError('no eUICC found on either SIM stack')


def reply(ecode, data=None):
    payload = {'ecode': ecode}
    if data is not None:
        payload['data'] = data.hex().upper()
    return json.dumps({'type': 'apdu', 'payload': payload}) + '\n'


class Bridge:
    """Answers lpac's stdio-driver requests, one JSON line each."""

    def __init__(self, connect, log=lambda _m: None):
        self.connect = connect      # () -> Stack
        self.log = log
        self.stack = None

    def close(self):
        if self.stack is not None:
            stack, self.stack = self.stack, None
            stack.close()

    def handle(self, request):
        func = request.get('func')
        try:
            param = bytes.fromhex(request.get('param') or '')
            if func == 'connect':
                if self.stack is None:
                    self.stack = self.connect()
                return reply(0)
            if func == 'disconnect':
                self.close()
                return reply(0)
            if self.stack is None:
                raise EsimError('not connected')
            if func == 'logic_channel_open':
                return reply(self.stack.open_channel(param))
            if func == 'logic_channel_close':
                if len(param) != 1:
                    raise EsimError('bad channel parameter')
                self.stack.close_channel(param[0])
                return reply(0)
            if func == 'transmit':
                return reply(0, self.stack.transmit(param))
            raise EsimError(f'unknown request {func!r}')
        except (EsimError, OSError, ValueError) as error:
            self.log(f'eSIM: {func}: {error}')
            return reply(-1)
