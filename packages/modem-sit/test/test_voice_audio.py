# SPDX-License-Identifier: MIT
import env  # (paths and sys.path first; env.TMP for scratch files)
import os
import shutil
import tempfile
import unittest
from unittest.mock import patch
import paths
import voice_audio
from voice_audio import VoiceAudio

STATUS = os.path.join(tempfile.mkdtemp(dir=env.TMP), 'speaker-protection')


class AudioCleanupTests(unittest.TestCase):
    def setUp(self):
        with open(STATUS, 'w') as f:
            f.write('ok: stage media, protection firmware with factory calibration, digital/analog 737/6\n')
        patcher = patch.object(voice_audio, 'PROTECTION', voice_audio.Path(STATUS))
        patcher.start()
        self.addCleanup(patcher.stop)

    def fixture(self, fail_params=False, levels=None):
        class Alsa:
            opened = 0
            closed = []
            def snd_pcm_open(self, pointer, *args):
                self.opened += 1
                pointer._obj.value = self.opened
                return 0
            def snd_pcm_set_params(self, pcm, *args):
                return -5 if fail_params and pcm.value == 2 else 0
            def snd_pcm_prepare(self, pcm):
                return 0
            def snd_pcm_state(self, pcm):
                return 2
            def snd_pcm_start(self, pcm):
                return 0
            def snd_pcm_drop(self, pcm):
                return 0
            def snd_pcm_close(self, pcm):
                self.closed.append(pcm.value)
                return 0
        audio = VoiceAudio.__new__(VoiceAudio)
        audio.saved = []
        audio.pcms = []
        audio.mic_boost_db = 0
        audio.alsa = Alsa()
        changed = []
        def mixer(action, name, value=None):
            if action == 'cget':
                return '  : values=%s\n' % (levels or {}).get(name, '0')
            changed.append((name, value))
            return ''
        audio.mixer = mixer
        return audio, changed

    def test_partial_open_failure_closes_both_pcms_and_restores_all_routes(self):
        audio, changed = self.fixture(fail_params=True)
        with self.assertRaisesRegex(RuntimeError, 'params failed'):
            audio.__enter__()
        self.assertEqual(audio.alsa.closed, [2, 1])
        self.assertEqual(changed[10:], [(name, '0') for name, _ in reversed(changed[:10])])
        self.assertFalse(audio.saved)
        self.assertFalse(audio.pcms)

    def test_body_failure_still_restores_routes(self):
        audio, changed = self.fixture()
        with self.assertRaisesRegex(RuntimeError, 'call failed'):
            with audio:
                raise RuntimeError('call failed')
        self.assertEqual(audio.alsa.closed, [2, 1])
        self.assertEqual(len(changed), 20)

    def test_microphone_boost_is_bounded_and_restored(self):
        audio, changed = self.fixture()
        audio.mic_boost_db = 6
        with audio:
            self.assertIn(('MIC HW Gain At High Power Mode (cB)', '190'), changed)
        self.assertIn(('MIC HW Gain At High Power Mode (cB)', '0'), changed[10:])
        with self.assertRaises(ValueError):
            VoiceAudio(mic_boost_db=12)


class CallAudioCeilingTests(AudioCleanupTests):
    def refused(self, audio, changed, reason):
        with self.assertRaisesRegex(RuntimeError, reason):
            audio.__enter__()
        self.assertEqual(changed, [])           # not one control written
        self.assertEqual(audio.alsa.opened, 0)  # no PCM opened

    def test_media_stage_top_amplifier_above_the_earpiece_ceiling(self):
        # The media stage's default (analog 10 on both) is too loud at the ear.
        audio, changed = self.fixture(levels={'Top Analog PCM Volume': '10'})
        self.refused(audio, changed, 'Top Analog PCM Volume is above 6')

    def test_levels_above_the_media_stage(self):
        for name, value in (('Bottom Analog PCM Volume', '17'), ('Top Digital PCM Volume', '817'),
                            ('Bottom Digital PCM Volume', '737,817')):
            audio, changed = self.fixture(levels={name: value})
            self.refused(audio, changed, name + ' is above')

    def test_protection_must_run_at_media_or_c8(self):
        for line in ('', 'muted: no calibration', 'ok: stage c9, ...', 'MUTE FAILED: x'):
            with open(STATUS, 'w') as f:
                f.write(line)
            audio, changed = self.fixture()
            self.refused(audio, changed, 'speaker protection is not running')
        os.unlink(STATUS)
        audio, changed = self.fixture()
        self.refused(audio, changed, 'speaker protection is not running')

    def test_earpiece_mode_is_accepted_in_any_stage(self):
        with open(STATUS, 'w') as f:
            f.write('ok: stage c9, mode earpiece: Top 657/6 through PCM Source ASP, DRE on; Bottom muted (Digital PCM Volume 0); x\n')
        audio, changed = self.fixture(levels={'Top Analog PCM Volume': '6', 'Top Digital PCM Volume': '657',
                                              'Bottom Digital PCM Volume': '0', 'Bottom Analog PCM Volume': '17'})
        audio.check_levels()          # the bottom's analog gain doesn't matter: it is muted

    def test_earpiece_mode_needs_the_bottom_muted_and_the_top_at_the_earpiece_level(self):
        for name, value in (('Bottom Digital PCM Volume', '1'), ('Top Analog PCM Volume', '7'),
                            ('Top Digital PCM Volume', '738')):
            with open(STATUS, 'w') as f:
                f.write('ok: stage media, mode earpiece: Top 657/6 ...; Bottom muted (Digital PCM Volume 0); x\n')
            levels = {'Top Analog PCM Volume': '6', 'Top Digital PCM Volume': '657', 'Bottom Digital PCM Volume': '0'}
            levels[name] = value
            audio, changed = self.fixture(levels=levels)
            self.refused(audio, changed, name + ' is above')

    def test_earpiece_mode_switched_on_before_the_route_and_off_after(self):
        calls = []
        def run(args, **kwargs):
            mode = args[-1].replace('omamobile-earpiece@', '').replace('.service', '')
            calls.append(['earpiece', mode])
            with open(STATUS, 'w') as f:
                f.write('ok: stage media, mode earpiece: Top 657/6; Bottom muted (Digital PCM Volume 0); x\n'
                        if mode == 'on' else 'ok: stage media, protection firmware\n')
            class R:
                returncode = 0
                stdout = stderr = ''
            return R()
        audio, changed = self.fixture(levels={'Top Analog PCM Volume': '6', 'Top Digital PCM Volume': '657',
                                              'Bottom Digital PCM Volume': '0'})
        audio.earpiece_cmd = '/usr/bin/omamobile-speaker-protection'
        with patch.object(voice_audio.subprocess, 'run', run):
            with audio:
                self.assertEqual(calls, [['earpiece', 'on']])
        self.assertEqual(calls, [['earpiece', 'on'], ['earpiece', 'off']])

    def test_earpiece_mode_refused_switches_it_back_off(self):
        calls = []
        def run(args, **kwargs):
            mode = args[-1].replace('omamobile-earpiece@', '').replace('.service', '')
            calls.append(['earpiece', mode])
            class R:
                returncode = 1 if mode == 'on' else 0
                stdout = 'omamobile-speaker: refused: protection not running\n'
                stderr = ''
            return R()
        audio, changed = self.fixture()
        audio.earpiece_cmd = '/usr/bin/omamobile-speaker-protection'
        with patch.object(voice_audio.subprocess, 'run', run):
            with self.assertRaisesRegex(RuntimeError, 'earpiece mode on failed'):
                audio.__enter__()
        self.assertEqual(changed, [])
        self.assertEqual(audio.alsa.opened, 0)

    def test_unreadable_level_refuses(self):
        audio, changed = self.fixture(levels={'Top Analog PCM Volume': ''})
        self.refused(audio, changed, 'cannot read')


class CallAudioDefaultTests(unittest.TestCase):
    PACKAGED = os.path.join(os.path.dirname(__file__), '..', 'etc', 'omamobile', 'modem-sit.conf')

    def device_defaults(self, text):
        directory = tempfile.mkdtemp(dir=env.TMP)
        if text is not None:
            with open(os.path.join(directory, '50-device.conf'), 'w') as f:
                f.write(text)
        return patch.object(paths, 'DEVICE_DEFAULTS', paths.Path(directory))

    def test_no_call_audio_by_default(self):
        # No device package defaults (any phone but a verified one): no route.
        with self.device_defaults(None):
            self.assertEqual(paths.config('/nonexistent')['audio']['card'], 'none')
            self.assertEqual(paths.config(self.PACKAGED)['audio']['card'], 'none')
        self.assertIsNone(voice_audio.aoc_card('none'))

    def test_the_packaged_config_leaves_the_card_to_the_device(self):
        # A fresh install's /etc file must not override the device package's
        # default: an explicit "card = none" there gave the 7 Pro silent calls.
        with self.device_defaults('[audio]\ncard = auto\n'):
            self.assertEqual(paths.config(self.PACKAGED)['audio']['card'], 'auto')

    def test_a_broken_device_file_is_skipped(self):
        for text in ('[audio\ncard = auto\n', 'card = auto\n'):
            with self.device_defaults(text):
                self.assertEqual(paths.config(self.PACKAGED)['audio']['card'], 'none')

    def test_device_defaults_set_only_audio(self):
        with self.device_defaults('[network]\napn = example\n[audio]\ncard = auto\n'):
            settings = paths.config(self.PACKAGED)
            self.assertEqual(settings['audio']['card'], 'auto')
            self.assertEqual(settings['network']['apn'], 'auto')

    def test_a_typed_card_wins_over_the_device_default(self):
        conf = os.path.join(tempfile.mkdtemp(dir=env.TMP), 'modem-sit.conf')
        with open(conf, 'w') as f:
            f.write('[audio]\ncard = none\n')
        with self.device_defaults('[audio]\ncard = auto\n'):
            self.assertEqual(paths.config(conf)['audio']['card'], 'none')

    def test_the_7_pro_ships_auto(self):
        shipped = os.path.join(os.path.dirname(__file__), '..', '..', 'omamobile-device-cheetah', 'vendor',
                               'omamobile', 'modem-sit.conf.d', '50-cheetah.conf')
        if not os.path.exists(shipped):
            self.skipTest('not in the repository (a copy of this package alone)')
        directory = tempfile.mkdtemp(dir=env.TMP)
        shutil.copy(shipped, directory)
        with patch.object(paths, 'DEVICE_DEFAULTS', paths.Path(directory)):
            self.assertEqual(paths.config(self.PACKAGED)['audio']['card'], 'auto')
            # MODEM-PLAN M6: the 7 Pro follows the screen by default.
            self.assertTrue(paths.config(self.PACKAGED)['control'].getboolean('follow_screen'))

    def test_follow_screen_is_off_without_a_device_default(self):
        with self.device_defaults(None):
            self.assertFalse(paths.config(self.PACKAGED)['control'].getboolean('follow_screen'))

    def test_a_device_may_turn_follow_screen_on_but_not_set_the_group(self):
        with self.device_defaults('[control]\nfollow_screen = yes\ngroup = users\n'):
            settings = paths.config(self.PACKAGED)
            self.assertTrue(settings['control'].getboolean('follow_screen'))
            self.assertEqual(settings['control']['group'], 'wheel')

    def test_the_owners_follow_screen_wins_over_the_device(self):
        conf = os.path.join(tempfile.mkdtemp(dir=env.TMP), 'modem-sit.conf')
        with open(conf, 'w') as f:
            f.write('[control]\nfollow_screen = no\n')
        with self.device_defaults('[control]\nfollow_screen = yes\n'):
            self.assertFalse(paths.config(conf)['control'].getboolean('follow_screen'))

    def test_no_aoc_card_routes_nothing(self):
        with patch.object(voice_audio, 'Path') as fake:
            fake.return_value.read_text.return_value = ' 0 [Headset        ]: USB-Audio - Headset\n'
            self.assertIsNone(voice_audio.aoc_card('auto'))

    def test_tegu_detection_uses_the_selected_card_and_exact_name(self):
        cards = (' 0 [Headset ]: USB-Audio - Headset\n'
                 ' 3 [aocsndcard ]: aoc-snd-card - google,tegu-aoc-snd-card\n')
        with patch.object(voice_audio.Path, 'read_text', return_value=cards):
            self.assertEqual(voice_audio.aoc_card('auto'), 3)
            self.assertTrue(voice_audio.is_tegu_card(3))
            self.assertFalse(voice_audio.is_tegu_card(0))
        with patch.object(voice_audio.Path, 'read_text', return_value=cards.replace('tegu', 'cheetah')):
            self.assertFalse(voice_audio.is_tegu_card(3))
        with patch.object(voice_audio.Path, 'read_text', side_effect=OSError):
            self.assertFalse(voice_audio.is_tegu_card(3))

    def test_the_pixel_10a_card_takes_the_9a_route(self):
        # Same TAS2572 pair and UCM verb (omamobile-audio's stallion conf).
        cards = ' 3 [aocsndcard ]: aoc-snd-card - google,stallion-aoc-snd-card\n'
        with patch.object(voice_audio.Path, 'read_text', return_value=cards):
            self.assertEqual(voice_audio.aoc_card('auto'), 3)
            self.assertTrue(voice_audio.is_tegu_card(3))
        # Only the exact card names: a lookalike stays on the earpiece route.
        with patch.object(voice_audio.Path, 'read_text', return_value=cards.replace('stallion', 'stallion2')):
            self.assertFalse(voice_audio.is_tegu_card(3))


class TeguAudioTests(unittest.TestCase):
    def fixture(self, *, mismatch=None, unreadable=None, fail_params=False,
                fail_start=False, fail_close=False, fail_mixer=None, fail_mute=False):
        controls = {name: '0' for name, _ in voice_audio.TEGU_ROUTE}
        controls.update({'BUILDIN MIC ID CAPTURE LIST': '0,1,-1,-1',
                         'Top Speaker Digital Volume': '220',
                         'Bottom Speaker Digital Volume': '210'})
        original = dict(controls)
        events = []

        class Alsa:
            def __init__(self):
                self.opened = 0
                self.closed = []
                self.states = {}
                self.params = {}

            def snd_pcm_open(self, pointer, device, direction, mode):
                self.opened += 1
                pointer._obj.value = self.opened
                events.append(('open', device, direction))
                self.states[self.opened] = 0
                self.params[self.opened] = {}
                return 0

            def snd_pcm_hw_params_malloc(self, pointer):
                pointer._obj.value = 100
                return 0

            def snd_pcm_hw_params_free(self, pointer):
                events.append(('free_params', pointer.value))

            def snd_pcm_hw_params_any(self, pcm, params):
                return 0

            def __getattr__(self, name):
                if not name.startswith('snd_pcm_hw_params_set_'):
                    raise AttributeError(name)
                def setter(pcm, params, value, *direction):
                    self.params[pcm.value][name.removeprefix('snd_pcm_hw_params_set_')] = (value, direction)
                    return 0
                return setter

            def snd_pcm_hw_params(self, pcm, params):
                if fail_params and pcm.value == 2:
                    return -5
                # ALSA prepares as part of hw_params; no explicit second
                # prepare is allowed. Playback's profile resets TAS gains.
                events.append(('prepare', pcm.value))
                self.states[pcm.value] = 2
                if pcm.value == 2:
                    for name in voice_audio.TEGU_GAINS:
                        controls[name] = '220'
                return 0

            def snd_pcm_prepare(self, pcm):
                raise AssertionError('duplicate modem prepare')

            def snd_pcm_state(self, pcm):
                return self.states[pcm.value]

            def snd_pcm_start(self, pcm):
                events.append(('start', pcm.value))
                if fail_start and pcm.value == 2:
                    return -5
                self.states[pcm.value] = 3
                return 0

            def snd_pcm_drop(self, pcm):
                events.append(('drop', pcm.value))
                return 0

            def snd_pcm_close(self, pcm):
                events.append(('close', pcm.value))
                self.closed.append(pcm.value)
                return -5 if fail_close else 0

        audio = VoiceAudio.__new__(VoiceAudio)
        audio.tegu = True
        audio.card = 3
        audio.mic_boost_db = 6  # ignored on tegu: stock 130 cB only
        audio.saved, audio.pcms = [], []
        audio.alsa = Alsa()
        failed = False

        def mixer(action, name, value=None):
            nonlocal failed
            events.append((action, name, value))
            if action == 'cget':
                if controls[name] == voice_audio.TEGU_GAIN:
                    if name == unreadable:
                        return '  : values=unavailable\n'
                    if name == mismatch:
                        return '  : values=220\n'
                return '  : values=' + controls[name] + '\n'
            if name == fail_mixer and not failed:
                failed = True
                raise RuntimeError('mixer failed')
            if fail_mute and name == 'Incall Sink Mute' and value == '1':
                return ''
            controls[name] = value
            return ''

        audio.mixer = mixer
        return audio, events, controls, original

    def test_route_uses_exact_voice_params_and_checks_gain_before_unmuting(self):
        audio, events, controls, original = self.fixture()
        with audio:
            self.assertIs(audio.__enter__(), audio)  # no second PCM start
            for name, value in voice_audio.TEGU_ROUTE:
                if name != 'Incall Sink Mute':
                    self.assertEqual(controls[name], value)
            self.assertEqual(controls['MIC HW Gain At High Power Mode (cB)'], '130')
            self.assertEqual([e for e in events if e[0] == 'open'],
                             [('open', b'hw:3,11', 1), ('open', b'hw:3,4', 0)])
            self.assertEqual([e for e in events if e[0] == 'prepare'], [('prepare', 1), ('prepare', 2)])
            self.assertEqual([e for e in events if e[0] == 'start'], [('start', 1), ('start', 2)])
            expected = {'access': (3, ()), 'format': (2, ()), 'channels': (1, ()),
                        'rate_resample': (0, ()), 'rate': (8000, (0,)),
                        'period_size': (80, (0,)), 'periods': (2, (0,))}
            self.assertEqual(audio.alsa.params, {1: expected, 2: expected})
            last_start = events.index(('start', 2))
            unmute = events.index(('cset', 'Incall Sink Mute', '0'))
            for name in voice_audio.TEGU_GAINS:
                gain = events.index(('cset', name, '180'))
                read = events.index(('cget', name, None), gain)
                self.assertLess(last_start, gain)
                self.assertLess(gain, read)
                self.assertLess(read, unmute)
        self.assertEqual(audio.alsa.closed, [2, 1])
        self.assertEqual(controls, original)
        self.assertEqual(events[-1], ('cset', 'Incall Sink Mute', '0'))
        self.assertFalse(audio.saved or audio.pcms)

    def test_partial_pcm_or_mixer_failure_restores_saved_state(self):
        for failure in ({'fail_params': True}, {'fail_start': True},
                        {'fail_mixer': 'TDM_0_RX Mixer EP5'},
                        {'fail_mixer': 'Bottom Speaker Digital Volume'}):
            with self.subTest(failure=failure):
                audio, events, controls, original = self.fixture(**failure)
                with self.assertRaises(RuntimeError):
                    audio.__enter__()
                self.assertEqual(controls, original)
                self.assertEqual(len(audio.alsa.closed), audio.alsa.opened)
                self.assertFalse(audio.saved or audio.pcms)

    def test_unconfirmed_sink_mute_refuses_before_opening_pcms(self):
        audio, _, controls, original = self.fixture(fail_mute=True)
        with self.assertRaisesRegex(voice_audio.AudioRefused, 'sink mute'):
            audio.__enter__()
        self.assertEqual(audio.alsa.opened, 0)
        self.assertEqual(controls, original)

    def test_gain_mismatch_or_unreadable_gain_refuses_audio_and_closes_before_restore(self):
        for option in ('mismatch', 'unreadable'):
            for name in voice_audio.TEGU_GAINS:
                with self.subTest(option=option, control=name):
                    audio, events, controls, original = self.fixture(**{option: name})
                    with self.assertRaises(voice_audio.AudioRefused):
                        audio.__enter__()
                    # Restoring the original mute is safe only after both
                    # voice PCMs have closed; no failed route is audible.
                    unmute = events.index(('cset', 'Incall Sink Mute', '0'))
                    self.assertLess(events.index(('close', 1)), unmute)
                    self.assertEqual(controls, original)
                    self.assertEqual(audio.alsa.closed, [2, 1])

    def test_body_failure_restores_state(self):
        audio, _, controls, original = self.fixture()
        with self.assertRaisesRegex(RuntimeError, 'call failed'):
            with audio:
                raise RuntimeError('call failed')
        self.assertEqual(controls, original)
        self.assertEqual(audio.alsa.closed, [2, 1])

    def test_failed_close_keeps_sink_muted(self):
        audio, _, controls, _ = self.fixture(fail_close=True)
        audio.__enter__()
        with self.assertRaisesRegex(RuntimeError, 'PCM close'):
            audio.__exit__(None, None, None)
        self.assertEqual(controls['Incall Sink Mute'], '1')

class EarpieceUnitTests(unittest.TestCase):
    def test_the_mode_goes_through_the_units_when_installed(self):
        audio = VoiceAudio.__new__(VoiceAudio)
        audio.earpiece_cmd = '/usr/bin/omamobile-speaker-protection'
        with patch.object(voice_audio.os.path, 'exists', return_value=True):
            self.assertEqual(audio.earpiece_argv(True), ['systemctl', 'start', 'omamobile-earpiece@on.service'])
            self.assertEqual(audio.earpiece_argv(False), ['systemctl', 'start', 'omamobile-earpiece@off.service'])
        with patch.object(voice_audio.os.path, 'exists', return_value=False):
            self.assertEqual(audio.earpiece_argv(True), [audio.earpiece_cmd, 'earpiece', 'on'])


class StallionEarpieceTests(unittest.TestCase):
    """The Pixel 10a: earpiece mode by default, switched to the speakerphone
    and back during the call without touching the voice PCMs."""

    def fixture(self, *, speaker=False, gain_db=-20, profiles=('0', '0'), stuck_profile=None,
                mismatch=None, fail_mute=False):
        controls = {name: '0' for name, _ in voice_audio.TEGU_ROUTE}
        controls.update({'BUILDIN MIC ID CAPTURE LIST': '0,1,-1,-1',
                         'Top Speaker Digital Volume': '220', 'Bottom Speaker Digital Volume': '220',
                         'Top Speaker Analog Volume': '37', 'Bottom Speaker Analog Volume': '37',
                         'Top Speaker Profile Id': profiles[0], 'Bottom Speaker Profile Id': profiles[1]})
        original = dict(controls)
        events = []

        class Alsa:
            def __init__(self):
                self.opened, self.closed, self.states = 0, [], {}

            def snd_pcm_open(self, pointer, device, direction, mode):
                self.opened += 1
                pointer._obj.value = self.opened
                events.append(('open', self.opened))
                self.states[self.opened] = 0
                return 0

            def snd_pcm_hw_params_malloc(self, pointer):
                pointer._obj.value = 100
                return 0

            def snd_pcm_hw_params_free(self, pointer):
                pass

            def snd_pcm_hw_params_any(self, pcm, params):
                return 0

            def __getattr__(self, name):
                if not name.startswith('snd_pcm_hw_params_set_'):
                    raise AttributeError(name)
                return lambda *args: 0

            def snd_pcm_hw_params(self, pcm, params):
                events.append(('prepare', pcm.value))
                self.states[pcm.value] = 2
                if pcm.value == 2:
                    # Playback powers the amplifiers up: case01-speaker
                    # writes unity digital gain and analog register 0x05.
                    for side in ('Top', 'Bottom'):
                        controls[side + ' Speaker Digital Volume'] = '220'
                        controls[side + ' Speaker Analog Volume'] = '37'
                return 0

            def snd_pcm_prepare(self, pcm):
                raise AssertionError('duplicate modem prepare')

            def snd_pcm_state(self, pcm):
                return self.states[pcm.value]

            def snd_pcm_start(self, pcm):
                events.append(('start', pcm.value))
                self.states[pcm.value] = 3
                return 0

            def snd_pcm_drop(self, pcm):
                events.append(('drop', pcm.value))
                return 0

            def snd_pcm_close(self, pcm):
                events.append(('close', pcm.value))
                self.closed.append(pcm.value)
                return 0

        with patch.object(voice_audio, 'is_tegu_card', return_value=True), \
             patch.object(voice_audio, 'card_name', return_value=voice_audio.STALLION_CARD), \
             patch.object(voice_audio.C, 'CDLL'):
            audio = VoiceAudio(card=3, earpiece=not speaker, earpiece_gain_db=gain_db)
        audio.alsa = Alsa()
        self.wrong = mismatch

        def mixer(action, name, value=None):
            events.append((action, name, value))
            if action == 'cget':
                if name == self.wrong and controls[name] not in ('220', '37'):
                    return '  : values=99\n'
                return '  : values=' + controls[name] + '\n'
            if fail_mute and name == 'Incall Sink Mute' and value == '1' and audio.pcms:
                return ''
            if name == stuck_profile:
                return ''
            controls[name] = value
            return ''

        audio.mixer = mixer
        return audio, events, controls, original

    def test_cards(self):
        cards = ' 3 [aocsndcard ]: aoc-snd-card - google,%s-aoc-snd-card\n'
        for card, handset in (('stallion', True), ('tegu', False)):
            with self.subTest(card=card), \
                 patch.object(voice_audio.Path, 'read_text', return_value=cards % card), \
                 patch.object(voice_audio.C, 'CDLL'):
                audio = VoiceAudio(card=3)
                self.assertEqual(audio.handset, handset)
                # The 9a stays on its speakerphone; the 10a starts at the ear.
                self.assertEqual(audio.speaker, not handset)
                self.assertIsNone(audio.earpiece_cmd)
                self.assertTrue(VoiceAudio(card=3, earpiece=False).speaker)

    def test_earpiece_gain_is_bounded(self):
        for bad in (-19, 0, 6, -41, -20.5, '-20'):
            with self.subTest(gain=bad), self.assertRaisesRegex(ValueError, 'earpiece gain'):
                VoiceAudio(card=3, earpiece_gain_db=bad)
        audio, _, controls, _ = self.fixture(gain_db=-40)
        with audio:
            self.assertEqual(controls['Top Speaker Digital Volume'], '140')

    def test_earpiece_by_default_read_back_before_unmute_and_all_restored(self):
        audio, events, controls, original = self.fixture()
        with audio:
            self.assertFalse(audio.speaker)
            self.assertEqual((controls['Top Speaker Analog Volume'], controls['Top Speaker Digital Volume'],
                              controls['Bottom Speaker Digital Volume'], controls['Incall Sink Mute']),
                             ('12', '180', '0', '0'))
            last_start = events.index(('start', 2))
            unmute = events.index(('cset', 'Incall Sink Mute', '0'))
            analog = events.index(('cset', 'Top Speaker Analog Volume', '12'))
            # The top's analog gain comes down first, after playback start
            # (the profile resets it), and everything reads back unmuted-last.
            self.assertLess(last_start, analog)
            self.assertLess(analog, events.index(('cset', 'Top Speaker Digital Volume', '180')))
            for name, value in audio.levels(False):
                write = events.index(('cset', name, value))
                self.assertLess(write, events.index(('cget', name, None), write))
                self.assertLess(events.index(('cget', name, None), write), unmute)
            # The bottom's analog level stays the profile's: it carries nothing.
            self.assertEqual(controls['Bottom Speaker Analog Volume'], '37')
        self.assertEqual(controls, original)
        self.assertEqual(audio.alsa.closed, [2, 1])
        self.assertFalse(audio.saved or audio.pcms)

    def test_speakerphone_start_sets_the_verified_levels(self):
        audio, _, controls, original = self.fixture(speaker=True)
        with audio:
            self.assertTrue(audio.speaker)
            for name, value in audio.levels(True):
                self.assertEqual(controls[name], value)
            self.assertEqual(controls['Bottom Speaker Digital Volume'], '180')
        self.assertEqual(controls, original)

    def test_switch_without_touching_the_pcms(self):
        audio, events, controls, original = self.fixture()
        with audio:
            for on, top_analog in ((True, '37'), (False, '12'), (True, '37')):
                start = len(events)
                audio.set_speaker(on)
                switch = events[start:]
                self.assertEqual(audio.speaker, on)
                self.assertFalse([e for e in switch if e[0] in ('open', 'prepare', 'start', 'drop', 'close')])
                self.assertEqual(switch[0], ('cset', 'Incall Sink Mute', '1'))
                self.assertEqual(switch[-1], ('cset', 'Incall Sink Mute', '0'))
                self.assertEqual(controls['Top Speaker Analog Volume'], top_analog)
                if not on:
                    # To the ear: the top's analog gain is the first level written.
                    writes = [e for e in switch if e[0] == 'cset' and e[1] != 'Incall Sink Mute']
                    self.assertEqual(writes[0], ('cset', 'Top Speaker Analog Volume', '12'))
                    self.assertEqual(controls['Bottom Speaker Digital Volume'], '0')
            start = len(events)
            audio.set_speaker(True)  # already there: nothing changes
            self.assertEqual(events[start:], [])
        self.assertEqual(controls, original)
        self.assertEqual(audio.alsa.closed, [2, 1])

    def test_failed_switch_stays_muted_and_may_be_retried(self):
        audio, _, controls, _ = self.fixture()
        with audio:
            self.wrong = 'Bottom Speaker Digital Volume'
            with self.assertRaisesRegex(voice_audio.AudioRefused, 'muted until the next switch'):
                audio.set_speaker(True)
            self.assertEqual(controls['Incall Sink Mute'], '1')
            self.assertIsNone(audio.speaker)
            self.wrong = None
            audio.set_speaker(True)
            self.assertTrue(audio.speaker)
            self.assertEqual(controls['Incall Sink Mute'], '0')

    def test_unconfirmed_mute_refuses_the_switch(self):
        audio, _, controls, _ = self.fixture(fail_mute=True)
        with audio:
            with self.assertRaisesRegex(RuntimeError, 'sink mute'):
                audio.set_speaker(True)
            self.assertFalse(audio.speaker)
            self.assertEqual(controls['Bottom Speaker Digital Volume'], '0')

    def test_earpiece_read_back_mismatch_refuses_audio(self):
        for name in ('Top Speaker Analog Volume', 'Top Speaker Digital Volume', 'Bottom Speaker Digital Volume'):
            with self.subTest(control=name):
                audio, events, controls, original = self.fixture(mismatch=name)
                with self.assertRaises(voice_audio.AudioRefused):
                    audio.__enter__()
                self.assertLess(events.index(('close', 1)), events.index(('cset', 'Incall Sink Mute', '0')))
                self.assertEqual(controls, original)

    def test_profiles_are_set_to_case01_before_playback_and_restored_after(self):
        audio, events, controls, original = self.fixture(profiles=('3', '4'))
        with audio:
            for name in voice_audio.TAS_PROFILES:
                self.assertEqual(controls[name], '0')
                self.assertLess(events.index(('cset', name, '0')), events.index(('open', 1)))
        self.assertEqual(controls, original)
        for name in voice_audio.TAS_PROFILES:
            self.assertGreater(events.index(('cset', name, original[name])), events.index(('close', 1)))

    def test_a_profile_that_wont_take_refuses_before_opening_pcms(self):
        audio, events, controls, original = self.fixture(profiles=('0', '3'),
                                                         stuck_profile='Bottom Speaker Profile Id')
        with self.assertRaisesRegex(voice_audio.AudioRefused, 'case01-speaker'):
            audio.__enter__()
        self.assertEqual(audio.alsa.opened, 0)
        self.assertEqual(controls, original)

    def test_routes_without_both_outputs_refuse_the_switch(self):
        audio = VoiceAudio.__new__(VoiceAudio)
        audio.tegu, audio.pcms = True, [1]
        with self.assertRaisesRegex(RuntimeError, 'not configured'):
            audio.set_speaker(False)
        audio, _, _, _ = self.fixture()
        with self.assertRaisesRegex(RuntimeError, 'not configured'):
            audio.set_speaker(True)  # no call audio running
