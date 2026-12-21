# SPDX-License-Identifier: MIT
"""Circuit-switched layouts (lib/cs.py), byte for byte from the layout notes
(re/sit-cs-layouts.md; offsets there include the 12-byte header, so a
request payload offset is the note's minus 0x0c, an indication's the
packet's own)."""
import env  # noqa: F401  (paths and sys.path first)
import struct
import unittest

import cs
import sit


def record(size, state, index, number, *, toa=0x91, mt=0, presentation=0, mpty=0, call_type=1):
    """One GET_CURRENT_CALLS record as the notes lay it out."""
    r = bytearray(size)
    r[0x00] = state
    struct.pack_into('<I', r, 0x01, index)
    struct.pack_into('<I', r, 0x05, toa)
    r[0x09], r[0x0a], r[0x0c] = mpty, mt, call_type
    digits = number.encode()
    r[0x0e] = len(digits)
    r[0x0f:0x0f + len(digits)] = digits
    struct.pack_into('<I', r, 0x61, presentation)
    r[0x65] = 4
    r[0x66:0x6a] = b'Name'                                    # never read
    if size >= 331:
        struct.pack_into('<I', r, 0x147, 2)                   # audio quality
    if size >= 364:
        r[0x14b] = 5
        r[0x14c:0x151] = b'55501'                             # forwarded number: never read
    return bytes(r)


def call_list(size, *records):
    return struct.pack('<I', len(records)) + b''.join(records)


class DialTests(unittest.TestCase):
    def test_the_notes_example_for_an_international_number(self):
        # "01 00 0c "+79991234567" <70 zero bytes> 10 01 00 00 00 00 00"
        expected = bytes([1, 0, 12]) + b'+79991234567' + bytes(70) + bytes([0x10, 1, 0, 0, 0, 0, 0])
        self.assertEqual(cs.dial_payload('+79991234567'), expected)
        self.assertEqual(12 + len(expected), 104)

    def test_national_number_clir_and_field_edges(self):
        payload = cs.dial_payload('0611', clir=1)
        self.assertEqual(payload[0x0e - 12], 4)
        self.assertEqual(payload[0x0f - 12:0x0f - 12 + 4], b'0611')
        self.assertEqual((payload[0x61 - 12], payload[0x62 - 12], payload[0x63 - 12]), (0x20, 1, 1))
        self.assertEqual(payload[0x64 - 12:], bytes(4))
        full = cs.dial_payload('1' * 82)
        self.assertEqual(full[0x0e - 12], 82)
        self.assertEqual(full[0x60 - 12], ord('1'))           # the field ends at 0x60
        for bad in ('', '1' * 83, '+7 999', 'abc'):
            with self.assertRaises(ValueError):
                cs.dial_payload(bad)
        with self.assertRaises(ValueError):
            cs.dial_payload('+79991234567', clir=3)


class CallControlTests(unittest.TestCase):
    def test_hangup_takes_stocks_mode_rule(self):
        self.assertEqual(cs.hangup_payload(7, 1), bytes.fromhex('07000000' '01000000'))
        self.assertEqual(cs.hangup_payload(2, 2), bytes.fromhex('02000000' '02000000'))
        self.assertEqual(12 + len(cs.hangup_payload(1, 1)), 20)

    def test_dtmf_burst_and_start(self):
        burst = cs.dtmf_payload('1#')
        self.assertEqual(12 + len(burst), 77)
        self.assertEqual(burst, bytes([2]) + b'1#' + bytes(62))
        self.assertEqual(cs.dtmf_payload('0' * 64)[0], 64)
        for bad in ('', '0' * 65, '1x'):
            with self.assertRaises(ValueError):
                cs.dtmf_payload(bad)
        self.assertEqual(cs.dtmf_start_payload('5'), bytes([0, 1, 0x35]))
        with self.assertRaises(ValueError):
            cs.dtmf_start_payload('55')

    def test_fail_cause_and_end_reason(self):
        self.assertEqual(cs.fail_cause(struct.pack('<I', 17)), 17)
        self.assertEqual(cs.fail_cause(b''), 0xffff)
        self.assertEqual([cs.end_reason(c) for c in (16, 31, 17, 19, 21, 34, 0xffff)],
                         ['terminated', 'terminated', 'refused', 'refused', 'refused', 'error', 'error'])


class CallListTests(unittest.TestCase):
    def test_every_record_size(self):
        for size in cs.RECORD_SIZES:
            with self.subTest(size=size):
                payload = call_list(size,
                                    record(size, 0, 1, '79991234567', mpty=1),
                                    record(size, 5, 2, '12025550123', mt=1),
                                    record(size, 4, 3, '0611', toa=0x81, mt=1))
                self.assertEqual(len(payload), 4 + 3 * size)
                calls = cs.current_calls(payload)
                self.assertEqual([(c['state'], c['index'], c['mt'], c['mpty'], c['number']) for c in calls],
                                 [('active', 1, False, True, '+79991234567'),
                                  ('waiting', 2, True, False, '+12025550123'),
                                  ('ringing-in', 3, True, False, '0611')])
                self.assertEqual(calls[0]['type'], 1)

    def test_states_and_presentation(self):
        names = [cs.current_calls(call_list(327, record(327, s, 1, '1')))[0]['state'] for s in range(6)]
        self.assertEqual(names, ['active', 'held', 'dialing', 'ringing-out', 'ringing-in', 'waiting'])
        # Restricted (1) and payphone (3) blank the number, as stock does.
        for presentation, shown in ((0, '+1'), (1, ''), (2, '+1'), (3, '')):
            calls = cs.current_calls(call_list(331, record(331, 4, 1, '1', presentation=presentation)))
            self.assertEqual(calls[0]['number'], shown)
        with self.assertRaises(ValueError):
            cs.current_calls(call_list(331, record(331, 6, 1, '1')))

    def test_empty_list_and_bad_lengths(self):
        self.assertEqual(cs.current_calls(bytes(4)), [])
        for bad in (b'', bytes(3), bytes(4) + bytes(10), call_list(331, record(331, 0, 1, '1'))[:-1],
                    struct.pack('<I', 2) + record(331, 0, 1, '1')):
            with self.assertRaises(ValueError):
                cs.current_calls(bad)

    def test_at_most_nine_records_are_read(self):
        payload = call_list(327, *(record(327, 1, i, '1') for i in range(10)))
        self.assertEqual(len(cs.current_calls(payload)), 9)


class NetworkTests(unittest.TestCase):
    def test_cs_registration(self):
        payload = bytes([1, 0, 16]) + struct.pack('<H', 0x1234) + bytes(47)
        self.assertEqual(cs.cs_registration(payload), ('home', 1, 0, 16))
        self.assertEqual(cs.cs_registration(bytes([5, 0, 3]))[0], 'roaming')
        self.assertEqual(cs.cs_registration(bytes([13, 11, 0]))[0], 'denied')
        self.assertEqual(cs.cs_registration(bytes([20, 0, 0]))[0], 'unknown')
        with self.assertRaises(ValueError):
            cs.cs_registration(bytes(2))

    def test_network_types(self):
        self.assertEqual(cs.NETWORK_TYPES, {'gsm': 1, 'wcdma': 2, 'gsm-wcdma': 0, 'lte-gsm-wcdma': 9})
        self.assertEqual(12 + len(cs.network_type_payload(9)), 16)
        self.assertEqual(cs.network_type_payload(1), bytes([1, 0, 0, 0]))
        self.assertEqual(cs.network_type(bytes([9, 0, 0, 0])), 9)
        with self.assertRaises(ValueError):
            cs.network_type(bytes(3))


class UssdTests(unittest.TestCase):
    def test_send_ussd_layout(self):
        payload = cs.ussd_payload('*100#')
        self.assertEqual(12 + len(payload), 197)
        # "*100#" packed (TS 23.038): AA 18 0C 36 02.
        self.assertEqual(payload[:8], bytes([0, 0x0f, 5]) + bytes.fromhex('aa180c3602'))
        self.assertEqual(payload[8:], bytes(197 - 12 - 8))
        self.assertEqual(cs.ussd_payload('1', reply=True)[:4], bytes([1, 0x0f, 1, 0x31]))

    def test_seven_spare_bits_carry_cr(self):
        data = cs.ussd_payload('*100*1#')[3:10]                # 7 characters: 7 bytes
        self.assertEqual(cs.ussd_payload('*100*1#')[2], 7)
        self.assertEqual(int.from_bytes(data, 'little') >> 49, 0x0d)
        self.assertEqual(cs.ussd_text(0x0f, data), '*100*1#')

    def test_refusals(self):
        for bad in ('', 'Баланс', 'x' * 209):
            with self.assertRaises(ValueError):
                cs.ussd_payload(bad)

    def indication(self, status, dcs, data):
        return struct.pack('<BBHHH', 2, 0, 0x0510, 11 + len(data), 0) + bytes([status, dcs, len(data)]) + data

    def test_indication_codings(self):
        text = 'Баланс: 100 р.'
        self.assertEqual(cs.ussd_indication(self.indication(0, 0x48, text.encode('utf-16-be'))),
                         dict(status='notify', dcs=0x48, text=text))
        gsm = cs.ussd_payload('Balance 5')[3:3 + cs.ussd_payload('Balance 5')[2]]
        self.assertEqual(cs.ussd_indication(self.indication(1, 0x0f, gsm))['text'], 'Balance 5')
        self.assertEqual(cs.ussd_indication(self.indication(1, 0x0f, gsm))['status'], 'request')
        self.assertEqual(cs.ussd_indication(self.indication(2, 0x11, b'\x00\x00' + 'Да'.encode('utf-16-be')))['text'],
                         'Да')
        self.assertEqual(cs.ussd_indication(self.indication(0, 0x44, b'ok'))['text'], 'ok')
        self.assertEqual(cs.ussd_indication(self.indication(9, 0x0f, b''))['status'], 'unknown 9')
        for bad in (self.indication(0, 0x0f, b'abc')[:-1], self.indication(0, 0x0f, bytes(183)),
                    struct.pack('<BBHHH', 2, 0, 0x0d21, 11, 0) + bytes(3)):
            with self.assertRaises(ValueError):
                cs.ussd_indication(bad)
        with self.assertRaises(ValueError):
            cs.ussd_text(0x60, b'x')                           # compressed


class SendSmsTests(unittest.TestCase):
    SMSC = bytes([7, 0x91]) + bytes.fromhex('2120550521f3') + bytes(5)

    def test_layout(self):
        tpdu = bytes.fromhex('01000b917299551090f9000005e8329bfd06')
        payload = cs.send_sms_payload(self.SMSC, tpdu)
        self.assertEqual(12 + len(payload), 271)
        self.assertEqual(payload[0x0c - 12], 0)                     # domain
        self.assertEqual(payload[0x0d - 12:0x1a - 12], self.SMSC)   # length + 12-byte SMSC
        self.assertEqual(payload[0x1a - 12], len(tpdu))
        self.assertEqual(payload[0x1b - 12:0x1b - 12 + len(tpdu)], tpdu)
        self.assertEqual(payload[0x1b - 12 + len(tpdu):], bytes(244 - len(tpdu)))

    def test_refusals(self):
        for smsc, tpdu in ((bytes(13), b'\x01'), (self.SMSC[:12], b'\x01'), (self.SMSC, b''),
                           (self.SMSC, bytes(245))):
            with self.assertRaises(ValueError):
                cs.send_sms_payload(smsc, tpdu)


class AllowListTests(unittest.TestCase):
    CS = (0x0001, 0x0004, 0x0008, 0x0003, 0x0002, 0x0505)

    def test_cs_requests_need_an_owner_opened_for_them(self):
        for ident in self.CS:
            with self.assertRaises(ValueError):
                sit.check(ident, sms=True, calls=True)          # an IMS-mode sitd
            sit.check(ident, sms=True, calls=True, cs=True)
            with self.assertRaises(ValueError):
                sit.check(ident, sms=True, cs=True)              # calls not allowed
        sit.check(0x0100, sms=True, cs=True)
        with self.assertRaises(ValueError):
            sit.check(0x0100, calls=True, cs=True)
        # Read-only requests start-up and polls use stay on the allow-list.
        # 0x074f (allowed RAT bitmap) joined them on 2026-12-21: the S5400 ignored 0x070a alone.
        for ident in (0x0000, 0x0700, 0x070a, 0x070b, 0x074f, 0x0750):
            sit.check(ident)
        # Nothing CS is denied, nor anything unused let through.
        self.assertFalse(sit.DENIED & (sit.CS_CALLS | sit.CS_SMS))
        for ident in (0x0005, 0x0006, 0x000e, 0x000f, 0x0101, 0x0506):
            with self.assertRaises(ValueError):
                sit.check(ident, sms=True, calls=True, cs=True)


if __name__ == '__main__':
    unittest.main()
