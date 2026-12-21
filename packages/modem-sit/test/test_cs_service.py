# SPDX-License-Identifier: MIT
"""sitd with [network] voice = cs, against a scripted client (the Mock
transport of test_service.py): readiness from GET_CS_REG_STATE, dial,
answer, hangup, touch tones, the call list as the calls' only source,
legacy SMS and USSD; and that voice = ims (the default) sends nothing new."""
import env  # noqa: F401  (paths and sys.path first)
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import MagicMock, Mock, patch

import cs
import paths
import service as app_service
from test_cs import call_list, record

REGISTERED = bytes([1, 0, 3]) + bytes(49)          # home, UMTS
SEARCHING = bytes([2, 0, 0]) + bytes(49)
EMPTY = bytes(4)


def ind(ident, payload=b''):
    return struct.pack('<BBHHH', 2, 0, ident, 8 + len(payload), 0) + payload


class Modem:
    """Answers by request ID; a list is consumed one answer at a time (the
    last one repeats). Every request is recorded as (ID, payload)."""
    def __init__(self, **answers):
        self.answers = {0x0700: REGISTERED, 0x0000: EMPTY, 0x0002: struct.pack('<I', 16)}
        self.answers.update(answers)
        self.sent = []

    def __call__(self, ident, payload=b'', timeout=8, **kwargs):
        self.sent.append((ident, payload))
        answer = self.answers.get(ident, b'')
        if isinstance(answer, list):
            answer = answer.pop(0) if len(answer) > 1 else answer[0]
        if isinstance(answer, BaseException):
            raise answer
        return answer

    def ids(self):
        return [i for i, _ in self.sent]


class CsServiceTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.paths = patch.object(paths, 'RUN', self.root)
        self.paths.start()
        conf = self.root / 'modem-sit.conf'
        conf.write_text('[network]\nvoice = cs\ncountry = ru\nims = no\n[audio]\ncard = none\n')
        self.db = app_service.database(self.root / 'db')
        self.client = Mock()
        self.client.next_indication.return_value = None
        self.modem = Modem()
        self.client.request.side_effect = self.modem
        with patch('builtins.print'):
            self.service = app_service.Service(self.client, self.db, paths.config(conf))
        self.service.audio_start = Mock()
        self.service.audio_stop = Mock(wraps=self.service.audio_stop)
        self.printed = patch('builtins.print')
        self.out = self.printed.start()

    def tearDown(self):
        self.printed.stop()
        self.db.close()
        self.paths.stop()
        self.temp.cleanup()

    def listed(self, *records, size=331):
        self.modem.answers[0x0000] = call_list(size, *records)

    def dial(self, number='8 (999) 123-45-67'):
        # Empty when checked before the dial, then listed dialing.
        self.modem.answers[0x0000] = [EMPTY, call_list(331, record(331, 2, 1, '79991234567'))]
        result = self.service.dispatch(dict(action='dial', number=number))
        return self.service.calls[result['call']]

    def sent(self, ident):
        return [p for i, p in self.modem.sent if i == ident]

    # ---- readiness and status ------------------------------------------

    def test_readiness_comes_from_cs_registration(self):
        self.modem.answers[0x0700] = SEARCHING
        with self.assertRaisesRegex(RuntimeError, 'not registered'):
            self.service.dispatch(dict(action='dial', number='+79991234567'))
        self.assertEqual(self.modem.ids(), [0x0700])            # nothing dialled
        self.modem.answers[0x0700] = REGISTERED
        self.service.ready(1)
        self.assertEqual(self.service.cs_net, dict(reg='home', rat='UMTS'))

    def test_status_publishes_cs_registration_beside_the_packet_one(self):
        self.service.cs_poll()
        modem = self.service.status()['modem']
        self.assertEqual((modem['voice'], modem['sms'], modem['ready'], modem['ims']), (True, True, True, 'unknown'))
        self.assertEqual((modem['voice_domain'], modem['cs_registration'], modem['cs_tech']), ('cs', 'home', 'UMTS'))
        # No packet registration: the CS network is the one shown.
        self.assertEqual((modem['registration'], modem['tech'], modem['state']), ('home', 'UMTS', 'registered'))
        self.service.net.update(reg='home', rat='EDGE')
        self.assertEqual(self.service.status()['modem']['tech'], 'EDGE')
        self.assertIsNone(self.service.status()['ussd'])

    def test_poll_reads_the_cs_registration_and_the_operator_on_it(self):
        self.modem.answers.update({0x0200: bytes(3), 0x0801: struct.pack('<I', 2),
                                   0x0701: bytes([2, 0, 0, 0]), 0x0702: bytes(0x77 - 12)})
        self.service.poll()
        self.assertEqual(self.modem.ids(), [0x0200, 0x0801, 0x0700, 0x0701, 0x0702])
        self.assertIn(('CS registration:', 'home (state 1), reject 0, RAT 3'),
                      [c.args for c in self.out.call_args_list])

    # ---- outgoing calls ------------------------------------------------

    def test_dial_sends_stocks_dial_and_takes_the_modems_index(self):
        call = self.dial()
        self.assertEqual(self.modem.ids(), [0x0700, 0x0000, 0x0001, 0x0000])
        self.assertEqual(self.modem.sent[2][1], cs.dial_payload('+79991234567'))
        self.assertEqual((call['number'], call['state'], call['modem_id']), ('+79991234567', 'dialing', 1))
        self.assertIsNone(self.service.pending)
        self.service.audio_start.assert_called_once()
        # The far end rings, then answers: each IND_CALL_STATE_CHANGED reads the list.
        for state, name in ((3, 'ringing-out'), (0, 'active')):
            self.listed(record(331, state, 1, '79991234567'))
            self.service.event(ind(0x0009))
            self.assertEqual(call['state'], name)
        self.assertEqual(json.loads((self.root / 'active.json').read_text())[0]['state'], 'active')

    def test_dial_refuses_short_codes_emergency_and_a_busy_modem(self):
        for number in ('112', '0611', '*100#'):
            with self.assertRaises(ValueError):
                self.service.dispatch(dict(action='dial', number=number))
        self.listed(record(331, 0, 4, '1'))
        with self.assertRaisesRegex(RuntimeError, 'already has a call'):
            self.service.dispatch(dict(action='dial', number='+79991234567'))
        self.modem.answers[0x0000] = bytes(5)
        with self.assertRaisesRegex(RuntimeError, 'unreadable'):
            self.service.dispatch(dict(action='dial', number='+79991234567'))
        self.assertNotIn(0x0001, self.modem.ids())

    def test_refused_and_uncertain_dial(self):
        self.modem.answers[0x0001] = app_service.ModemError(3, b'')
        with self.assertRaisesRegex(RuntimeError, 'rejected'):
            self.service.dispatch(dict(action='dial', number='+79991234567'))
        self.assertEqual(self.service.calls.popitem()[1]['state'], 'terminated')
        self.modem.answers[0x0001] = TimeoutError()
        with self.assertRaisesRegex(RuntimeError, 'uncertain'):
            self.service.dispatch(dict(action='dial', number='+79991234567'))
        self.assertIsNotNone(self.service.hangup_deadline)       # ownership kept

    def test_hangup_uses_single_mode_and_ends_on_the_list(self):
        call = self.dial()
        self.listed(record(331, 0, 1, '79991234567'))
        self.service.event(ind(0x0009))
        audio = MagicMock()
        self.service.audio = audio
        self.service.dispatch(dict(action='hangup', id=call['id']))
        self.assertEqual(self.sent(0x0008), [struct.pack('<II', 1, cs.HANGUP_SINGLE)])
        self.assertIsNotNone(self.service.hangup_deadline)
        self.modem.answers[0x0000] = EMPTY
        self.service.event(ind(0x0009))
        self.assertEqual((call['state'], call['reason']), ('terminated', 'terminated'))
        self.assertEqual(self.modem.ids()[-1], 0x0002)
        self.assertIsNone(self.service.hangup_deadline)
        audio.__exit__.assert_called_once()
        self.assertEqual(json.loads((self.root / 'active.json').read_text()), [])

    def test_busy_far_end_ends_the_call_as_refused(self):
        call = self.dial()
        self.modem.answers.update({0x0000: EMPTY, 0x0002: struct.pack('<I', 17)})
        self.service.event(ind(0x0009))
        self.assertEqual((call['state'], call['reason']), ('terminated', 'refused'))
        self.assertIn(('Call ended: cause', 17, ''), [c.args for c in self.out.call_args_list])

    def test_unreadable_list_changes_nothing(self):
        call = self.dial()
        self.modem.answers[0x0000] = bytes(7)
        self.service.event(ind(0x0009))
        self.assertEqual(call['state'], 'dialing')
        self.modem.answers[0x0000] = TimeoutError()
        self.service.event(ind(0x0009))
        self.assertEqual(call['state'], 'dialing')
        self.assertNotIn(0x0002, self.modem.ids())

    def test_an_acknowledged_dial_never_listed_ends(self):
        self.modem.answers[0x0000] = EMPTY
        result = self.service.dispatch(dict(action='dial', number='+79991234567'))
        call = self.service.calls[result['call']]
        self.assertEqual(call['state'], 'dialing')              # not yet: the list may lag
        self.service.pending_since -= cs_limit()
        self.modem.answers[0x0002] = struct.pack('<I', 34)
        self.service.next_call_poll = 0
        self.service.pump()
        self.assertEqual((call['state'], call['reason']), ('terminated', 'error'))
        self.assertIsNone(self.service.pending)

    def test_live_calls_are_polled_without_indications(self):
        call = self.dial()
        self.listed(record(331, 0, 1, '79991234567'))
        self.service.next_call_poll = 0
        self.service.pump()
        self.assertEqual(call['state'], 'active')
        count = len(self.modem.sent)
        self.service.pump()                                   # not due again yet
        self.assertEqual(len(self.modem.sent), count)

    def test_unconfirmed_hangup_still_ends_in_radio_off(self):
        call = self.dial()
        self.listed(record(331, 0, 1, '79991234567'))
        self.service.event(ind(0x0009))
        with patch.object(app_service, 'radio') as radio, \
             patch.object(app_service.cp, 'state', return_value=app_service.cp.ONLINE):
            self.service.dispatch(dict(action='hangup', id=call['id']))
            self.service.hangup_deadline = 0.001                 # the call is still listed
            self.service.next_call_poll = 0
            with self.assertRaises(app_service.UnconfirmedRelease):
                self.service.pump()
            radio.assert_called_once_with(False)
        self.assertEqual(self.service.live(), [call])

    def test_touch_tones_go_as_one_burst(self):
        call = self.dial()
        self.listed(record(331, 0, 1, '79991234567'))
        self.service.event(ind(0x0009))
        self.service.dispatch(dict(action='dtmf', id=call['id'], keys='12#'))
        self.assertEqual(self.sent(0x0003), [cs.dtmf_payload('12#')])

    # ---- incoming calls ------------------------------------------------

    def test_ring_lists_the_call_and_never_answers_it(self):
        self.listed(record(331, 4, 2, '12025550123', mt=1))
        self.service.event(ind(0x000a))
        call, = self.service.live()
        self.assertEqual((call['direction'], call['state'], call['number'], call['modem_id']),
                         ('incoming', 'ringing-in', '+12025550123', 2))
        self.assertEqual(self.modem.ids(), [0x0000])
        self.service.event(ind(0x0009))                        # the same call: no second one
        self.assertEqual(len(self.service.calls), 1)
        self.service.dispatch(dict(action='accept', id=call['id']))
        self.assertEqual(self.sent(0x0004), [b''])
        self.service.audio_start.assert_called_once()
        self.listed(record(331, 0, 2, '12025550123', mt=1))
        self.service.event(ind(0x0009))
        self.assertEqual(call['state'], 'active')

    def test_a_missed_call_ends_and_a_hidden_number_stays_hidden(self):
        self.listed(record(331, 4, 3, '12025550123', mt=1, presentation=1))
        self.service.event(ind(0x0010))
        call, = self.service.live()
        self.assertEqual(call['number'], '')
        self.modem.answers.update({0x0000: EMPTY, 0x0002: struct.pack('<I', 31)})
        self.service.event(ind(0x0009))
        self.assertEqual((call['state'], call['reason']), ('terminated', 'terminated'))
        self.assertNotIn(0x0004, self.modem.ids())

    def test_hanging_up_a_waiting_call_uses_stocks_multi_mode(self):
        self.listed(record(331, 0, 1, '79991234567'), record(331, 5, 2, '12025550123', mt=1))
        self.service.event(ind(0x0009))
        active, waiting = sorted(self.service.live(), key=lambda c: c['modem_id'])
        self.assertEqual(waiting['state'], 'waiting')
        with self.assertRaisesRegex(RuntimeError, 'not supported'):
            self.service.dispatch(dict(action='accept', id=waiting['id']))
        self.service.dispatch(dict(action='hangup', id=waiting['id']))
        self.assertIn((0x0008, struct.pack('<II', 2, cs.HANGUP_MULTI)), self.modem.sent)

    # ---- SMS and USSD --------------------------------------------------

    def test_sms_goes_as_send_sms_with_the_smsc(self):
        smsc = bytes([7, 0x91]) + bytes.fromhex('2120550521f3') + bytes(5)
        self.modem.answers.update({0x0108: smsc, 0x0100: bytes([7, 0, 0, 0, 0])})
        with patch.object(app_service, 'submit', wraps=app_service.submit) as submit:
            result = self.service.send_sms(dict(request_id='a' * 32, number='89991234567', text='Привет'))
        self.assertEqual(result['state'], 'sent')
        self.assertEqual(submit.call_args.args[0], '+79991234567')
        self.assertEqual(self.modem.ids(), [0x0700, 0x0108, 0x0100])
        tpdu = self.modem.sent[2][1][15:15 + self.modem.sent[2][1][14]]
        self.assertEqual(self.modem.sent[2][1], cs.send_sms_payload(smsc, tpdu))
        self.assertEqual(tpdu[2:10], bytes.fromhex('0b919799214365f7'))  # +79991234567
        self.modem.answers[0x0100] = app_service.ModemError(38, b'')
        self.assertEqual(self.service.send_sms(dict(request_id='b' * 32, number='+79991234567', text='x'))['state'],
                         'failed')
        self.modem.answers[0x0100] = b''
        self.assertEqual(self.service.send_sms(dict(request_id='c' * 32, number='+79991234567', text='x'))['state'],
                         'unknown')
        self.assertNotIn(0x0d1b, self.modem.ids())

    def test_ussd_request_answer_and_reply(self):
        with self.assertRaisesRegex(RuntimeError, 'No USSD session'):
            self.service.dispatch(dict(action='ussd', code='1', reply=True))
        self.assertEqual(self.service.dispatch(dict(action='ussd', code='*100#')), dict(sent=True))
        self.assertEqual(self.sent(0x0505), [cs.ussd_payload('*100#')])
        text = 'Меню: 1 баланс'.encode('utf-16-be')
        self.service.event(ind(0x0510, bytes([1, 0x48, len(text)]) + text))
        self.assertEqual(self.service.status()['ussd']['text'], 'Меню: 1 баланс')
        self.assertNotIn('ussd', self.service.status(public=True))
        self.service.dispatch(dict(action='ussd', code='1', reply=True))
        self.assertEqual(self.sent(0x0505)[-1], cs.ussd_payload('1', reply=True))
        self.assertIsNone(self.service.status()['ussd'])
        log = ' '.join(' '.join(map(str, c.args)) for c in self.out.call_args_list)
        self.assertNotIn('баланс', log)
        for bad in (dict(code=''), dict(code=5), dict(code='*100#', reply='yes'), dict(code='Баланс')):
            with self.assertRaises(ValueError):
                self.service.dispatch(dict(action='ussd', **bad))


def cs_limit():
    return app_service.CS_DIAL_LIMIT + 1


class ImsModeUnchangedTests(unittest.TestCase):
    """voice absent (ims): the CS indications are only counted, and dial,
    status and the allow-list are as before."""
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.paths = patch.object(paths, 'RUN', self.root)
        self.paths.start()
        self.db = app_service.database(self.root / 'db')
        self.client = Mock()
        self.client.next_indication.return_value = None
        self.service = app_service.Service(self.client, self.db, paths.config(self.root / 'none.conf'))

    def tearDown(self):
        self.db.close()
        self.paths.stop()
        self.temp.cleanup()

    def test_cs_indications_are_only_counted(self):
        for ident in (0x0009, 0x000a, 0x0010, 0x0510):
            self.service.event(ind(ident, bytes(3)))
        self.client.request.assert_not_called()
        self.assertFalse(self.service.calls)
        self.assertEqual(self.service.indication_counts['0009'], 1)

    def test_status_and_actions(self):
        self.assertEqual((self.service.voice, self.service.country), ('ims', 'us'))
        status = self.service.status()
        self.assertNotIn('ussd', status)
        self.assertFalse({'voice_domain', 'cs_registration', 'cs_tech'} & set(status['modem']))
        with self.assertRaisesRegex(RuntimeError, 'voice = cs'):
            self.service.dispatch(dict(action='ussd', code='*100#'))
        self.client.request.assert_not_called()

    def test_a_mistyped_voice_keeps_ims(self):
        conf = self.root / 'typo.conf'
        conf.write_text('[network]\nvoice = cs2\ncountry = de\n')
        with patch('builtins.print') as out:
            service = app_service.Service(self.client, self.db, paths.config(conf))
        self.assertEqual((service.voice, service.country), ('ims', 'us'))
        self.assertIn("isn't one of", ' '.join(str(a) for c in out.call_args_list for a in c.args))


if __name__ == '__main__':
    unittest.main()
