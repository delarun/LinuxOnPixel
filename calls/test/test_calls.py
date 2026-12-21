# SPDX-License-Identifier: MIT
"""Offline tests of calls/files (no D-Bus, no phone):
  cd calls/test && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest test_calls
"""
import os
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'files'))
import call_screen  # noqa: E402
import callaudio_bridge  # noqa: E402
from call_screen import Policy  # noqa: E402

CALL = call_screen.MM_CALL


class InCallTests(unittest.TestCase):
    def objects(self, *states):
        objects = {'/org/freedesktop/ModemManager1/Modem/0': {'org.freedesktop.ModemManager1.Modem': {}}}
        for i, state in enumerate(states):
            objects[f'/org/freedesktop/ModemManager1/Call/{i}'] = {CALL: {'State': state}}
        return objects

    def test_states(self):
        self.assertFalse(call_screen.in_call(self.objects()))
        for state in (1, 2, 4, 5):           # dialing, ringing out, active, held
            self.assertTrue(call_screen.in_call(self.objects(state)), state)
        for state in (0, 3, 6, 7):           # unknown, ringing in, waiting, terminated
            self.assertFalse(call_screen.in_call(self.objects(state)), state)
        # A call waiting beside an active one: still in a call.
        self.assertTrue(call_screen.in_call(self.objects(6, 4)))


class PolicyTests(unittest.TestCase):
    def policy(self, has_sensor=True, display_ok=True):
        self.events = []

        def claim():
            self.events.append('claim')
            return has_sensor

        def display(on):
            self.events.append('on' if on else 'off')
            return display_ok
        return Policy(claim, lambda: self.events.append('release'), display)

    def test_sensor_claimed_only_during_a_call(self):
        p = self.policy()
        p.proximity(True)                     # no call: ignored, nothing claimed
        self.assertEqual(self.events, [])
        p.calls(True)
        p.calls(True)                         # no second claim
        p.calls(False)
        self.assertEqual(self.events, ['claim', 'release'])
        self.assertFalse(p.claimed)

    def test_near_off_far_on(self):
        p = self.policy()
        p.calls(True)
        p.proximity(False)
        p.proximity(True)
        p.proximity(True)                     # no repeat
        p.proximity(False)
        p.proximity(True)
        p.calls(False)                        # dark at hang-up: on again, then release
        self.assertEqual(self.events, ['claim', 'off', 'on', 'off', 'on', 'release'])
        self.assertFalse(p.blanked)

    def test_first_reading_near_blanks(self):
        p = self.policy()
        p.calls(True)
        p.proximity(True)
        self.assertEqual(self.events, ['claim', 'off'])

    def test_display_never_left_off_on_stop(self):
        p = self.policy()
        p.calls(True)
        p.proximity(True)
        p.stop()                              # SIGTERM path
        self.assertEqual(self.events[-2:], ['on', 'release'])
        p.stop()                              # idempotent
        self.assertEqual(self.events[-2:], ['on', 'release'])

    def test_a_failed_off_is_not_remembered_as_ours(self):
        p = self.policy(display_ok=False)
        p.calls(True)
        p.proximity(True)
        self.assertFalse(p.blanked)
        p.proximity(False)
        self.assertEqual(self.events, ['claim', 'off'])  # nothing to turn back on

    def test_no_sensor_no_display_changes(self):
        p = self.policy(has_sensor=False)
        with patch('builtins.print'):
            p.calls(True)
        p.proximity(True)
        p.calls(False)
        self.assertEqual(self.events, ['claim'])


class DpmsTests(unittest.TestCase):
    def test_dry_run_and_missing_tool(self):
        with patch('builtins.print'):
            self.assertTrue(call_screen.kscreen_dpms(False, dry_run=True))
            with patch.object(call_screen.shutil, 'which', return_value=None):
                self.assertFalse(call_screen.kscreen_dpms(True))

    def test_command(self):
        with patch.object(call_screen.shutil, 'which', return_value='/usr/bin/kscreen-doctor'), \
             patch.object(call_screen.subprocess, 'run') as run:
            run.return_value.returncode = 0
            self.assertTrue(call_screen.kscreen_dpms(False))
            self.assertEqual(run.call_args.args[0], ['kscreen-doctor', '--dpms', 'off'])
            run.return_value.returncode = 1
            run.return_value.stderr = 'no wayland'
            with patch('builtins.print'):
                self.assertFalse(call_screen.kscreen_dpms(True))


class BridgeTests(unittest.TestCase):
    def bridge(self, status=None, refuse=False):
        self.requests = []

        def request(action, **args):
            self.requests.append((action, args))
            if refuse and action == 'audio':
                raise RuntimeError('Speakerphone routing is not configured yet')
            return {'audio': status} if action == 'status' else {}
        return callaudio_bridge.Bridge(request)

    def test_speaker_and_mute_go_to_sitd(self):
        b = self.bridge()
        self.assertTrue(b.enable_speaker(True))
        self.assertTrue(b.enable_speaker(False))
        self.assertTrue(b.mute_mic(True))
        self.assertEqual(self.requests, [('audio', dict(what='speaker', value='on')),
                                         ('audio', dict(what='speaker', value='off')),
                                         ('audio', dict(what='mute', value='on'))])

    def test_refusals_answer_false(self):
        b = self.bridge(refuse=True)
        with patch('builtins.print'):
            self.assertFalse(b.enable_speaker(True))
            self.assertFalse(b.mute_mic(False))

    def test_states_follow_sitd(self):
        self.assertEqual(self.bridge(dict(running=False)).speaker_state(), 255)
        self.assertEqual(self.bridge(dict(running=True, speaker=True)).speaker_state(), 1)
        self.assertEqual(self.bridge(dict(running=True, speaker=False)).speaker_state(), 0)
        self.assertEqual(self.bridge(dict(running=True, mute=True)).mic_state(), 0)
        self.assertEqual(self.bridge(dict(running=True, mute=False)).mic_state(), 1)

    def test_modes(self):
        b = self.bridge()
        self.assertTrue(b.select_mode(1))
        self.assertEqual(b.mode, 1)
        with self.assertRaises(ValueError):
            b.select_mode(7)
        self.assertEqual(self.requests, [])   # sitd routes calls itself


if __name__ == '__main__':
    unittest.main()
