# SPDX-License-Identifier: MIT
import env  # noqa: F401  (paths and sys.path first)
import struct
import tempfile
from pathlib import Path
import unittest
from unittest.mock import patch
import radio_settings


class NrModeTests(unittest.TestCase):
    def test_a_second_start_up_this_boot_accepts_mode_0_already_set(self):
        class Client:
            sent = []
            def request(self, ident, payload=b'', **kwargs):
                self.sent.append(ident)
                return b'\0' if ident == 0x0749 else b''
        with tempfile.TemporaryDirectory() as directory:
            saved = Path(directory)/'nr'
            saved.write_bytes(b'\3')
            with patch.object(radio_settings, 'SAVED_NR', saved):
                client = Client()
                radio_settings.nr_mode(client)
                self.assertEqual(client.sent, [0x0749])     # read only, no SET_NR_MODE
                self.assertEqual(saved.read_bytes(), b'\3')  # the original is kept

    def test_saved_original_survives_failure_and_restores_exactly(self):
        class Client:
            value = b'\3'
            fail = True
            def request(self, ident, payload=b'', **kwargs):
                if ident == 0x0749:
                    return self.value
                if self.fail:
                    raise TimeoutError('unknown result')
                self.value = payload
                return b''
        with tempfile.TemporaryDirectory() as directory:
            saved = Path(directory)/'nr'
            with patch.object(radio_settings, 'SAVED_NR', saved):
                client = Client()
                with self.assertRaises(TimeoutError):
                    radio_settings.nr_mode(client)
                self.assertEqual(saved.read_bytes(), b'\3')
                with self.assertRaises(RuntimeError):
                    radio_settings.nr_mode(client)
                client.value = b'\0'
                client.fail = False
                radio_settings.nr_mode(client, restore=True)
                self.assertEqual(client.value, b'\3')
                self.assertFalse(saved.exists())


class PreferredNetworkTypeTests(unittest.TestCase):
    class Client:
        def __init__(self, value, accept=True):
            self.value, self.accept, self.sent = value, accept, []

        def request(self, ident, payload=b'', **kwargs):
            self.sent.append((ident, payload, kwargs.get('timeout')))
            if ident == 0x070a and self.accept:
                self.value = struct.unpack('<I', payload)[0]
            return struct.pack('<I', self.value) if ident == 0x070b else b''

    def test_set_and_read_back(self):
        client = self.Client(9)
        with patch('builtins.print'):
            radio_settings.preferred_network_type(client, 0)
        self.assertEqual(client.sent, [(0x070b, b'', None), (0x070a, bytes(4), 30), (0x070b, b'', None)])

    def test_already_set_sends_only_the_read(self):
        client = self.Client(1)
        with patch('builtins.print'):
            radio_settings.preferred_network_type(client, 1)
        self.assertEqual([i for i, _, _ in client.sent], [0x070b])

    def test_a_value_that_does_not_stick_is_an_error(self):
        with self.assertRaisesRegex(RuntimeError, 'did not reach'):
            radio_settings.preferred_network_type(self.Client(9, accept=False), 1)
