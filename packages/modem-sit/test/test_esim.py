#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""omamobile-esim's bridge (lib/esim.py) against a fake modem with a made-up
eUICC on SIT's unix-socket form; no modem, radio or eSIM access."""
import env  # noqa: F401  (paths and sys.path first)
import json
import os
import socket
import struct
import subprocess
import sys
import textwrap
import threading
import unittest

os.environ['OMAMOBILE_SIT_DEVICE_ESIM'] = 'unix:' + os.path.join(env.TMP, 'ipc1')
import esim  # noqa: E402

ISD_R = esim.ISD_R.hex().upper()
EID = b'\xee' * 16          # made up; must never reach a log
ICCID = b'\xdd' * 10
TRAY, EMBEDDED = 1, 0


def sim_status(euicc, profile=False, slot=None):
    """GET_SIM_STATUS as the 7 Pro answers: no application, then the
    extension (no-profile flag, physical slot, ATR, ICCID, EID)."""
    slot = (EMBEDDED if euicc else TRAY) if slot is None else slot
    ext = bytes([0 if profile else 1, slot, 27]) + b'\x3b' * 27 + bytes(6)
    ext += (bytes([10]) + ICCID) if profile else bytes(11)
    ext += (bytes([16]) + EID) if euicc else bytes(17)
    return bytes([1 if euicc else 0, 3 if euicc else 0, 0]) + ext + bytes(80 - 12 - 3 - len(ext))


class FakeModem(threading.Thread):
    """One SIT stack: answers GET_SIM_STATUS and, for the eUICC, the three
    channel requests; records every request it got."""

    def __init__(self, path, euicc, indications=0, channel=1, open_sw=b'\x90\x00', slot=None):
        super().__init__(daemon=True)
        self.euicc = euicc
        self.slot = slot
        self.indications = indications
        self.channel = channel
        self.open_sw = open_sw
        self.hold_transmits = 0     # answers held back until the next request (the idle link)
        self.held = []
        self.requests = []
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        if os.path.exists(path):
            os.unlink(path)
        self.server.bind(path)
        self.server.listen(1)
        self.start()

    def answer(self, conn, ident, token, payload, error=0):
        conn.send(struct.pack('<BBHHIBB', 1, 0, ident, 12 + len(payload), token, error, 0) + payload)

    def transmit(self, body):
        channel, cla, ins, _, _, p3, n = struct.unpack_from('<IIIIIIH', body)
        data = body[26:26 + n]
        if channel != self.channel or cla != esim.class_for(0x80, self.channel):
            return b'\x6e\x00' + struct.pack('<h', 0)
        if ins == 0xE2 and data == bytes.fromhex('BF2D00'):        # GetProfilesInfo, empty
            return b'\x90\x00' + struct.pack('<h', 5) + bytes.fromhex('BF2D02A000')
        if ins == 0xE2 and data == bytes.fromhex('BF3E035C015A'):  # GetEID: long, in two parts
            return b'\x61\x0a' + struct.pack('<h', 11) + bytes.fromhex('BF3E125A10') + EID[:6]
        if ins == 0xC0 and p3 == 10:
            return b'\x90\x00' + struct.pack('<h', 10) + EID[6:]
        return b'\x6a\x80' + struct.pack('<h', 0)

    def run(self):
        while True:     # one owner after another, as on the phone
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            self.serve(conn)

    def serve(self, conn):
        with conn:
            while True:
                try:
                    packet = conn.recv(65536)
                except OSError:
                    return
                if not packet:
                    return
                _, _, ident, length, token = struct.unpack_from('<BBHHI', packet)
                body = packet[12:length]
                self.requests.append((ident, body))
                for held in self.held:      # any AP->CP message wakes the link
                    conn.send(held)
                self.held = []
                if ident == esim.TRANSMIT_CHANNEL and self.euicc and self.hold_transmits:
                    self.hold_transmits -= 1
                    reply = self.transmit(body)
                    self.held.append(struct.pack('<BBHHIBB', 1, 0, ident, 12 + len(reply), token, 0, 0) + reply)
                    continue
                for i in range(self.indications):   # noise the bridge must skip
                    conn.send(struct.pack('<BBHHH', 2, 0, 0x0742, 8, i))
                if ident == esim.GET_SIM_STATUS:
                    self.answer(conn, ident, token, sim_status(self.euicc, slot=self.slot))
                elif ident == esim.OPEN_CHANNEL and self.euicc:
                    sw = self.open_sw if body[1:17] == esim.ISD_R else b'\x6a\x82'
                    self.answer(conn, ident, token, struct.pack('<I', self.channel) + sw + struct.pack('<h', 2) + b'\x6f\x00')
                elif ident == esim.TRANSMIT_CHANNEL and self.euicc:
                    self.answer(conn, ident, token, self.transmit(body))
                elif ident == esim.CLOSE_CHANNEL and self.euicc:
                    self.answer(conn, ident, token, b'')
                else:
                    self.answer(conn, ident, token, b'', error=2)

    def stop(self):
        self.server.close()


def lpac_class(channel):
    """What lpac's libeuicc writes: (0x80 & 0xF0) | (channel & 0x0F)."""
    return 0x80 | (channel & 0x0F)


class EsimTests(unittest.TestCase):
    def setUp(self):
        self.logged = []
        self.tray = FakeModem(os.environ['OMAMOBILE_SIT_DEVICE'][5:], euicc=False)
        self.chip = FakeModem(os.environ['OMAMOBILE_SIT_DEVICE_ESIM'][5:], euicc=True, indications=3)

    def tearDown(self):
        self.tray.stop()
        self.chip.stop()

    def bridge(self):
        return esim.Bridge(lambda: esim.find_euicc(log=self.logged.append), self.logged.append)

    def call(self, bridge, func, param=None):
        return json.loads(bridge.handle({'func': func, 'param': param}))['payload']

    def sent(self, modem):
        return [i for i, _ in modem.requests]

    def test_finds_the_euicc_and_reads_through_the_isd_r(self):
        b = self.bridge()
        self.assertEqual(self.call(b, 'connect'), {'ecode': 0})
        self.assertEqual(self.call(b, 'logic_channel_open', ISD_R), {'ecode': 1})
        self.assertEqual(self.call(b, 'transmit', '81E2910003BF2D00'),
                         {'ecode': 0, 'data': 'BF2D02A0009000'})
        # 61xx goes back to lpac, which sends GET RESPONSE itself
        self.assertEqual(self.call(b, 'transmit', '81E2910006BF3E035C015A')['data'][-4:], '610A')
        self.assertEqual(self.call(b, 'transmit', '81C000000A')['data'], EID[6:].hex().upper() + '9000')
        self.assertEqual(self.call(b, 'logic_channel_close', '01'), {'ecode': 0})
        self.assertEqual(self.call(b, 'disconnect'), {'ecode': 0})
        self.assertEqual(self.sent(self.chip), [0x0200, 0x020d, 0x020f, 0x020f, 0x020f, 0x020e])
        # stock's TRANSMIT form: the data, then as many zero bytes again
        body = self.chip.requests[2][1]
        self.assertEqual(body, struct.pack('<IIIIIIH', 1, 0x81, 0xE2, 0x91, 0, 3, 3) + bytes.fromhex('BF2D00') + bytes(3))
        self.assertEqual(self.chip.requests[1][1], bytes([16]) + esim.ISD_R)
        self.assertEqual(self.sent(self.tray), [])   # stack 1 answered first

    def test_channels_above_three_get_the_iso_class_byte(self):
        for channel, wire in ((4, 0xC0), (5, 0xC1), (7, 0xC3), (19, 0xCF)):
            with self.subTest(channel=channel):
                self.chip.stop()
                self.chip = FakeModem(os.environ['OMAMOBILE_SIT_DEVICE_ESIM'][5:], euicc=True, channel=channel)
                b = self.bridge()
                self.call(b, 'connect')
                self.assertEqual(self.call(b, 'logic_channel_open', ISD_R), {'ecode': channel})
                apdu = f'{lpac_class(channel):02X}E2910003BF2D00'
                self.assertEqual(self.call(b, 'transmit', apdu), {'ecode': 0, 'data': 'BF2D02A0009000'})
                self.assertEqual(struct.unpack_from('<II', self.chip.requests[2][1]), (channel, wire))
                b.close()

    def test_a_held_answer_is_fetched_by_a_status_nudge(self):
        self.chip.hold_transmits = 1
        saved = esim.NUDGE_AFTER
        esim.NUDGE_AFTER = 0.2
        try:
            b = self.bridge()
            self.call(b, 'connect')
            self.call(b, 'logic_channel_open', ISD_R)
            self.assertEqual(self.call(b, 'transmit', '81E2910003BF2D00'),
                             {'ecode': 0, 'data': 'BF2D02A0009000'})
            # the nudge is a read-only GET_SIM_STATUS; its own answer is ignored
            self.assertEqual(self.sent(self.chip), [0x0200, 0x020d, 0x020f, 0x0200])
            self.assertEqual(self.call(b, 'transmit', '81E2910003BF2D00'),
                             {'ecode': 0, 'data': 'BF2D02A0009000'})
            b.close()
        finally:
            esim.NUDGE_AFTER = saved

    def test_a_failed_open_closes_what_the_modem_handed_out(self):
        self.chip.open_sw = b'\x6a\x88'
        b = self.bridge()
        self.call(b, 'connect')
        self.assertEqual(self.call(b, 'logic_channel_open', ISD_R), {'ecode': -1})
        self.assertEqual(self.sent(self.chip), [0x0200, 0x020d, 0x020e])
        b.close()

    def test_61xx_on_the_select_is_an_open_channel(self):
        self.chip.open_sw = b'\x61\x20'
        b = self.bridge()
        self.call(b, 'connect')
        self.assertEqual(self.call(b, 'logic_channel_open', ISD_R), {'ecode': 1})
        b.close()

    def test_tray_stack_only_asked_for_its_status(self):
        self.chip.euicc = False
        with self.assertRaisesRegex(esim.EsimError, 'no eUICC'):
            esim.find_euicc(log=self.logged.append)
        self.assertEqual(self.sent(self.tray), [0x0200])

    def test_a_removable_euicc_in_the_tray_is_not_used(self):
        self.chip.slot = TRAY
        with self.assertRaisesRegex(esim.EsimError, 'no eUICC'):
            esim.find_euicc(log=self.logged.append)
        self.assertIn('removable eUICC', '\n'.join(self.logged))
        self.assertEqual(self.sent(self.chip), [0x0200])

    def test_only_the_isd_r_opens(self):
        b = self.bridge()
        self.call(b, 'connect')
        self.assertEqual(self.call(b, 'logic_channel_open', 'A0000000871002FF49FF0589'), {'ecode': -1})
        self.assertNotIn(0x020d, self.sent(self.chip))
        b.close()

    def test_refuses_apdus_outside_store_data_and_get_response(self):
        b = self.bridge()
        self.call(b, 'connect')
        self.call(b, 'logic_channel_open', ISD_R)
        for apdu in ('01A4040010' + ISD_R,     # SELECT
                     '8170000001',             # MANAGE CHANNEL, proprietary class
                     '01E2910003BF2D00',       # STORE DATA in the interindustry class
                     '82E2910003BF2D00',       # a channel not opened here
                     '81E2910004BF2D00',       # Lc longer than the data
                     '81C0010000'):            # GET RESPONSE with P1
            with self.subTest(apdu=apdu):
                self.assertEqual(self.call(b, 'transmit', apdu), {'ecode': -1})
        self.assertEqual(self.sent(self.chip), [0x0200, 0x020d])
        b.close()
        self.assertEqual(self.chip.requests[-1][0], 0x020e)   # left open: closed on the way out

    def test_busy_stacks_say_who_holds_them(self):
        held = esim.Stack(1)
        try:
            with self.assertRaisesRegex(esim.Busy, 'another omamobile-esim'):
                esim.find_euicc(log=self.logged.append)
        finally:
            held.close()
        self.chip.euicc = False
        held = esim.Stack(0)
        try:
            with self.assertRaisesRegex(esim.Busy, 'stop it first.*reboot afterwards'):
                esim.find_euicc(log=self.logged.append)
        finally:
            held.close()

    def test_nothing_identifying_is_logged(self):
        b = self.bridge()
        self.call(b, 'connect')
        self.call(b, 'logic_channel_open', ISD_R)
        self.call(b, 'transmit', '81E2910006BF3E035C015A')
        self.call(b, 'transmit', '81C000000A')
        b.close()
        text = '\n'.join(self.logged).lower()
        self.assertTrue(text)
        self.assertNotIn('ee' * 4, text)
        self.assertNotIn('dd' * 4, text)

    def test_euicc_status_reads_flag_slot_and_length_only(self):
        self.assertEqual(esim.euicc_status(sim_status(True)), (True, EMBEDDED, False))
        self.assertEqual(esim.euicc_status(sim_status(True, profile=True)), (True, EMBEDDED, True))
        self.assertEqual(esim.euicc_status(sim_status(False)), (False, TRAY, False))
        self.assertIsNone(esim.euicc_status(bytes(3)))
        with self.assertRaises(esim.EsimError):
            esim.euicc_status(bytes([0, 0, 9]))


class CommandTests(unittest.TestCase):
    """bin/omamobile-esim with a stand-in lpac that speaks the stdio driver."""

    FAKE_LPAC = textwrap.dedent('''\
        import json, sys
        def ask(func, param=None):
            print(json.dumps({"type": "apdu", "payload": {"func": func, "param": param}}), flush=True)
            return json.loads(sys.stdin.readline())["payload"]
        assert ask("connect")["ecode"] == 0
        ch = ask("logic_channel_open", "%s")["ecode"]
        if "preview" in sys.argv:
            print(json.dumps({"type": "progress", "payload": {"code": 0, "message": "preview", "data": "y/n"}}), flush=True)
            answer = sys.stdin.read(1)
        else:
            answer = None
        r = ask("transmit", "8%%dE2910003BF2D00" %% ch)
        ask("logic_channel_close", "%%02X" %% ch)
        ask("disconnect")
        print(json.dumps({"type": "lpa", "payload": {"code": 0, "message": "success", "data": [r["data"], answer]}}))
    ''' % ISD_R)

    def run_command(self, *args):
        tray = FakeModem(os.environ['OMAMOBILE_SIT_DEVICE'][5:], euicc=False)
        chip = FakeModem(os.environ['OMAMOBILE_SIT_DEVICE_ESIM'][5:], euicc=True)
        try:
            lpac = os.path.join(env.TMP, 'lpac')
            with open(lpac, 'w') as f:
                f.write('#!' + sys.executable + '\n' + self.FAKE_LPAC)
            os.chmod(lpac, 0o755)
            cmd = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'bin', 'omamobile-esim')
            # a new session has no controlling terminal: the preview's answer is no
            r = subprocess.run([sys.executable, cmd, *args], capture_output=True, text=True,
                               env=dict(os.environ, OMAMOBILE_LPAC=lpac), timeout=30, start_new_session=True)
            return r, [i for i, _ in chip.requests]
        finally:
            tray.stop()
            chip.stop()

    def test_runs_lpac_and_prints_only_its_results(self):
        r, sent = self.run_command('profile', 'list')
        self.assertEqual(r.returncode, 0, r.stderr)
        out = [json.loads(line) for line in r.stdout.splitlines()]
        self.assertEqual(out, [{'type': 'lpa', 'payload': {'code': 0, 'message': 'success',
                                                            'data': ['BF2D02A0009000', None]}}])
        self.assertEqual(sent, [0x0200, 0x020d, 0x020f, 0x020e])

    def test_preview_answer_is_one_character_and_no_without_a_terminal(self):
        r, sent = self.run_command('profile', 'download', 'preview')
        self.assertEqual(r.returncode, 0, r.stderr)
        out = [json.loads(line) for line in r.stdout.splitlines()]
        self.assertEqual(out[0]['payload']['message'], 'preview')
        self.assertEqual(out[-1]['payload']['data'], ['BF2D02A0009000', 'n'])
        self.assertEqual(sent, [0x0200, 0x020d, 0x020f, 0x020e])

    def test_delete_and_purge_need_a_terminal_yes(self):
        for args in (('profile', 'delete', '8900000000000000000F'), ('chip', 'purge', 'yes')):
            r, sent = self.run_command(*args)
            self.assertEqual(r.returncode, 1, args)
            self.assertIn('not confirmed', r.stderr)
            self.assertEqual(r.stdout, '')
            self.assertEqual(sent, [], 'lpac never started, the modem was not asked')


class GuardTests(unittest.TestCase):
    """The parts of bin/omamobile-esim that keep lpac in its place."""

    @classmethod
    def setUpClass(cls):
        import importlib.machinery
        import importlib.util
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'bin', 'omamobile-esim')
        loader = importlib.machinery.SourceFileLoader('omamobile_esim_cli', path)
        spec = importlib.util.spec_from_loader(loader.name, loader)
        cls.cli = importlib.util.module_from_spec(spec)
        loader.exec_module(cls.cli)

    def test_tls_checks_are_always_on_against_the_gsma_ci(self):
        store = self.cli.trust_store()
        self.assertTrue(store and store.endswith('gsma-ci.pem'))
        with open(store) as f:
            self.assertEqual(f.read().count('BEGIN CERTIFICATE'), 1)
        env = self.cli.lpac_env({'LPAC_HTTP_SSL_VERIFY': '0', 'LPAC_HTTP': 'other',
                                 'LPAC_APDU': 'pcsc', 'LPAC_HTTP_TRUST_STORE': '/tmp/x.pem'}, store)
        self.assertEqual((env['LPAC_APDU'], env['LPAC_HTTP'], env['LPAC_HTTP_SSL_VERIFY'],
                          env['LPAC_HTTP_TRUST_STORE']), ('stdio', 'curl', '1', store))

    def test_lpac_drops_root(self):
        drop = self.cli.DROP
        self.assertEqual(drop[0], '/usr/bin/setpriv')
        for flag in ('--reuid=nobody', '--regid=nobody', '--clear-groups', '--no-new-privs',
                     '--inh-caps=-all', '--bounding-set=-all'):
            self.assertIn(flag, drop)
        self.assertEqual(drop[-1], '--')
        self.assertEqual(self.cli.LPAC, '/usr/bin/lpac')

    def test_a_terminal_answer_is_read(self):
        import pty
        for typed, want in ((b'yes\n', (True, 'y')), (b'no\n', (False, 'n')), (b'y\n', (False, 'y'))):
            pid, fd = pty.fork()
            if pid == 0:
                ok = self.cli.confirm('Delete?')
                preview = self.cli.ask_preview()
                os.write(1, ('\nRESULT %s %s\n' % (ok, preview)).encode())
                os._exit(0)
            out = b''
            try:
                while b'RESULT' not in out:
                    chunk = os.read(fd, 1024)
                    if not chunk:
                        break
                    out += chunk
                    if out.endswith(b'go on: ') or out.endswith(b'[y/N] '):
                        os.write(fd, typed)
            except OSError:
                pass
            os.waitpid(pid, 0)
            os.close(fd)
            self.assertIn(('RESULT %s %s' % want).encode(), out, typed)

    def test_only_removals_ask(self):
        d = self.cli.destructive
        self.assertTrue(d(['profile', 'delete', 'x']))
        self.assertTrue(d(['chip', 'purge', 'yes']))
        for args in (['profile', 'delete'], ['chip', 'purge'], ['chip', 'purge', 'no'],
                     ['profile', 'list'], ['profile', 'disable', 'x', '1'], ['chip', 'info']):
            self.assertIsNone(d(args), args)


if __name__ == '__main__':
    unittest.main()
