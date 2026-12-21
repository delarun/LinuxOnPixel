#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""linuxonpixel-callaudio: callaudiod's D-Bus API for omamobile-sitd's call audio.

GNOME Calls switches the speaker and mutes the microphone through callaudiod
(libcallaudio, org.mobian_project.CallAudio on the session bus). callaudiod
does that with PulseAudio card profiles and ports, but on this phone call
audio never passes through PipeWire: the modem and the AoC exchange it
directly and omamobile-sitd owns the voice PCMs (voice_audio.py). So the
real callaudiod's speaker and mute buttons change nothing audible. This
bridge takes the same name and interface and hands the requests to sitd:

  SelectMode(u mode) -> b       0 default, 1 voice call: remembered only
                                (sitd routes the call itself)
  EnableSpeaker(b on) -> b      {"action": "audio", "what": "speaker", ...}
  MuteMic(b mute) -> b          {"action": "audio", "what": "mute", ...}
  AudioMode u, SpeakerState u, MicState u   (0 off, 1 on, 255 unknown;
                                MicState 0 means muted, as callaudiod's)

The interface is callaudiod's data/org.mobian_project.CallAudio.xml and
libcallaudio.h enums (object /org/mobian_project/CallAudio). sitd's socket
is /run/omamobile-sit/socket; the user must be in its [control] group
(wheel by default). A request sitd refuses answers false.

  linuxonpixel-callaudio [--verbose]
"""
import argparse
import json
import os
import signal
import socket
import sys

NAME = 'org.mobian_project.CallAudio'
PATH = '/org/mobian_project/CallAudio'
IFACE = 'org.mobian_project.CallAudio'
XML = '''<node>
  <interface name="org.mobian_project.CallAudio">
    <method name="SelectMode">
      <arg direction="in" name="mode" type="u"/>
      <arg direction="out" name="success" type="b"/>
    </method>
    <method name="EnableSpeaker">
      <arg direction="in" name="enable" type="b"/>
      <arg direction="out" name="success" type="b"/>
    </method>
    <method name="MuteMic">
      <arg direction="in" name="mute" type="b"/>
      <arg direction="out" name="success" type="b"/>
    </method>
    <property name="AudioMode" type="u" access="read"/>
    <property name="SpeakerState" type="u" access="read"/>
    <property name="MicState" type="u" access="read"/>
  </interface>
</node>'''
MODE_DEFAULT, MODE_CALL, UNKNOWN = 0, 1, 255
SOCKET = os.path.join(os.environ.get('OMAMOBILE_SIT_RUN', '/run/omamobile-sit'), 'socket')


def log(msg):
    print('linuxonpixel-callaudio: ' + msg, file=sys.stderr, flush=True)


def sitd(action, timeout=10, **args):
    """One request to omamobile-sitd; returns its result or raises RuntimeError."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(timeout)
        try:
            client.connect(SOCKET)
            client.sendall(json.dumps(dict(action=action, **args)).encode() + b'\n')
            data = b''
            while not data.endswith(b'\n'):
                chunk = client.recv(65536)
                if not chunk:
                    break
                data += chunk
        except OSError as error:
            raise RuntimeError('omamobile-sitd unreachable: ' + str(error)) from error
    try:
        reply = json.loads(data)
    except ValueError as error:
        raise RuntimeError('omamobile-sitd answered nothing') from error
    if not reply.get('ok'):
        raise RuntimeError(reply.get('error') or 'refused')
    return reply.get('result')


class Bridge:
    """The method and property logic, with sitd as a callable (tests)."""

    def __init__(self, request=sitd):
        self.request = request
        self.mode = MODE_DEFAULT

    def audio(self):
        try:
            return (self.request('status') or {}).get('audio') or {}
        except RuntimeError:
            return {}

    def speaker_state(self):
        audio = self.audio()
        if not audio.get('running'):
            return UNKNOWN
        return 1 if audio.get('speaker') else 0

    def mic_state(self):
        audio = self.audio()
        if not audio.get('running'):
            return UNKNOWN
        return 0 if audio.get('mute') else 1

    def select_mode(self, mode):
        if mode not in (MODE_DEFAULT, MODE_CALL):
            raise ValueError('invalid mode')
        self.mode = mode
        return True

    def enable_speaker(self, on):
        try:
            self.request('audio', what='speaker', value='on' if on else 'off')
            return True
        except RuntimeError as error:
            log('speaker ' + ('on' if on else 'off') + ' refused: ' + str(error))
            return False

    def mute_mic(self, mute):
        try:
            self.request('audio', what='mute', value='on' if mute else 'off')
            return True
        except RuntimeError as error:
            log('mute ' + ('on' if mute else 'off') + ' refused: ' + str(error))
            return False


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--verbose', action='store_true')
    a = ap.parse_args(argv)
    import gi
    gi.require_version('Gio', '2.0')
    from gi.repository import Gio, GLib
    bridge = Bridge()
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)

    def props():
        return {'AudioMode': GLib.Variant('u', bridge.mode),
                'SpeakerState': GLib.Variant('u', bridge.speaker_state()),
                'MicState': GLib.Variant('u', bridge.mic_state())}

    def changed():
        bus.emit_signal(None, PATH, 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
                        GLib.Variant('(sa{sv}as)', (IFACE, props(), [])))

    def on_call(conn, sender, path, iface, method, params, invocation):
        (arg,) = params.unpack()
        if a.verbose:
            log(f'{method}({arg}) from {sender}')
        try:
            ok = {'SelectMode': bridge.select_mode, 'EnableSpeaker': bridge.enable_speaker,
                  'MuteMic': bridge.mute_mic}[method](arg)
        except ValueError as error:
            invocation.return_dbus_error('org.freedesktop.DBus.Error.InvalidArgs', str(error))
            return
        invocation.return_value(GLib.Variant('(b)', (ok,)))
        changed()

    def on_get(conn, sender, path, iface, prop):
        get = {'AudioMode': lambda: bridge.mode, 'SpeakerState': bridge.speaker_state,
               'MicState': bridge.mic_state}.get(prop)
        return GLib.Variant('u', get()) if get else None

    info = Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0]
    bus.register_object_with_closures2(PATH, info, on_call, on_get, None)
    loop = GLib.MainLoop()
    result = [0]

    def lost(conn, name):
        log(NAME + ' is owned by another process (callaudiod?): stop it, then restart this service')
        result[0] = 1
        loop.quit()
    Gio.bus_own_name_on_connection(bus, NAME, Gio.BusNameOwnerFlags.REPLACE, None, lost)
    try:
        gi.require_version('GLibUnix', '2.0')
        from gi.repository import GLibUnix
        add_signal = GLibUnix.signal_add
    except (ImportError, ValueError):
        add_signal = GLib.unix_signal_add
    for sig in (signal.SIGTERM, signal.SIGINT):
        add_signal(GLib.PRIORITY_DEFAULT, sig, lambda: (loop.quit(), False)[1])
    loop.run()
    return result[0]


if __name__ == '__main__':
    sys.exit(main())
