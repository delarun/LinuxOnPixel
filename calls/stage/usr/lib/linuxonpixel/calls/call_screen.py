#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""linuxonpixel-call-screen: the screen goes dark at the ear during a call.

A user service in the Plasma Mobile session (no root). Nothing in Plasma
Mobile 6.8, KWin or PowerDevil turns the screen off by proximity, and GNOME
Calls leaves it to the shell (phosh does it, Plasma doesn't), so this small
daemon does what Android's in-call proximity lock does:

  * It follows the calls on ModemManager's D-Bus API (system bus,
    org.freedesktop.ModemManager1: Modem.Voice call objects and their State),
    which omamobile-mmd serves for omamobile-sitd. A call counts while it is
    dialing, ringing out, active or held (a call ringing in shows the answer
    screen: no proximity until it is answered).
  * Only while such a call exists it claims the proximity sensor from
    iio-sensor-proxy's API (net.hadess.SensorProxy, ClaimProximity; on the
    Pixel 10a served by omamobile-sensor-proxy from the AoC). The sensor
    samples only while some client holds a claim, so outside calls this
    daemon costs no sensor power. The claim also ends if the daemon dies
    (the proxy drops a client that leaves the bus).
  * Near: the display goes off (kscreen-doctor --dpms off: KWin's
    org_kde_kwin_dpms, the same thing Plasma's own power button does).
    Far: back on. Only an edge does something: if the owner wakes the
    screen by a key while still near, it stays on until the next far ->
    near (it remembers it turned the display off, so the next "far" turns
    it on and the next "near" off). So a sensor that sticks at "near"
    can never lock the owner out of the call screen.
  * When the last call ends, the proxy disappears, ModemManager's name goes
    away, or the daemon stops (SIGTERM, SIGINT), a display this daemon
    turned off is turned back on and the claim is released.

While the display is off KWin swallows touch (DpmsInputEventFilter: touch
down, motion and up all consumed); only a quick double tap wakes it, and
KWin itself refuses that wake while its own proximity claim reads near
(kwinrc [Wayland] DoubleTapWakeup, default true). Keys wake it, except
media and volume keys.

  linuxonpixel-call-screen [--dry-run] [--verbose]
"""
import argparse
import os
import shutil
import signal
import subprocess
import sys

# ModemManager's call states (ModemManager-enums.h MMCallState).
CALL_DIALING, CALL_RINGING_OUT, CALL_RINGING_IN, CALL_ACTIVE, CALL_HELD = 1, 2, 3, 4, 5
IN_CALL_STATES = frozenset((CALL_DIALING, CALL_RINGING_OUT, CALL_ACTIVE, CALL_HELD))

MM_NAME = 'org.freedesktop.ModemManager1'
MM_PATH = '/org/freedesktop/ModemManager1'
MM_CALL = 'org.freedesktop.ModemManager1.Call'
OBJECT_MANAGER = 'org.freedesktop.DBus.ObjectManager'
PROPERTIES = 'org.freedesktop.DBus.Properties'
PROXY_NAME = 'net.hadess.SensorProxy'
PROXY_PATH = '/net/hadess/SensorProxy'
PROXY_IFACE = 'net.hadess.SensorProxy'
# A missed signal (a restart of the bridge, a lost message) is caught by
# re-reading the calls this often while a call is on.
RESYNC_S = 15
KSCREEN_DOCTOR = os.environ.get('LINUXONPIXEL_KSCREEN_DOCTOR', 'kscreen-doctor')


def log(msg):
    print('linuxonpixel-call-screen: ' + msg, file=sys.stderr, flush=True)


def in_call(managed_objects):
    """True when ModemManager's objects (GetManagedObjects, unpacked) hold
    a call that is dialing, ringing out, active or held."""
    for interfaces in managed_objects.values():
        state = interfaces.get(MM_CALL, {}).get('State')
        if state in IN_CALL_STATES:
            return True
    return False


class Policy:
    """The decisions, without D-Bus: which events claim the sensor and turn
    the display off or on. The actions are callables, so tests drive it.

      claim() -> bool        claim proximity; False if there is no sensor
      release()              release it
      display(on) -> bool    DPMS on/off; False if that failed
    """

    def __init__(self, claim, release, display):
        self._claim, self._release, self._display = claim, release, display
        self.calling = False
        self.claimed = False
        self.near = None       # None: no reading yet in this claim
        self.blanked = False   # the display is off because of us

    def calls(self, calling):
        if calling == self.calling:
            return
        self.calling = calling
        if calling:
            self.near = None
            self.claimed = bool(self._claim())
            if not self.claimed:
                log('no proximity sensor: the screen stays on during this call')
        else:
            self.stop()

    def proximity(self, near):
        """A reading (the first one after the claim, or a change)."""
        if not (self.calling and self.claimed):
            return
        near = bool(near)
        previous, self.near = self.near, near
        if near and previous is not True and not self.blanked:
            # far -> near, or near at the first reading (a call placed from
            # the ear or a pocket): dark, as Android's proximity lock.
            if self._display(False):
                self.blanked = True
        elif not near and self.blanked:
            if self._display(True):
                self.blanked = False

    def stop(self):
        """Call over, sensor gone, or exiting: display back, sensor released."""
        if self.blanked:
            # Try even if it fails: a dark screen after a call is the one
            # outcome this daemon must never leave behind.
            self._display(True)
            self.blanked = False
        if self.claimed:
            self._release()
            self.claimed = False
        self.near = None


def kscreen_dpms(on, dry_run=False):
    argv = [KSCREEN_DOCTOR, '--dpms', 'on' if on else 'off']
    if dry_run:
        log('would run: ' + ' '.join(argv))
        return True
    if shutil.which(argv[0]) is None:
        log(argv[0] + ' not found: install kscreen (libkscreen tools)')
        return False
    try:
        result = subprocess.run(argv, capture_output=True, text=True, timeout=5)
    except (OSError, subprocess.TimeoutExpired) as error:
        log('display ' + ('on' if on else 'off') + ' failed: ' + str(error))
        return False
    if result.returncode:
        log('display ' + ('on' if on else 'off') + ' failed: ' + (result.stderr or result.stdout).strip())
        return False
    return True


class Daemon:
    """The D-Bus side: ModemManager's calls in, the sensor proxy's claim and
    readings, KWin's DPMS through kscreen-doctor."""

    def __init__(self, dry_run=False, verbose=False):
        import gi
        gi.require_version('Gio', '2.0')
        from gi.repository import Gio, GLib
        self.Gio, self.GLib = Gio, GLib
        self.verbose = verbose
        self.bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        self.policy = Policy(self.claim, self.release, lambda on: kscreen_dpms(on, dry_run))
        self.resync_source = None
        self.pending = None
        sub = self.bus.signal_subscribe
        flags = Gio.DBusSignalFlags.NONE
        # Every change of ModemManager's objects or a call's properties
        # schedules one re-read of the calls (debounced).
        sub(MM_NAME, OBJECT_MANAGER, None, MM_PATH, None, flags, self.mm_changed)
        sub(MM_NAME, PROPERTIES, 'PropertiesChanged', None, MM_CALL, flags, self.mm_changed)
        sub(MM_NAME, MM_CALL, 'StateChanged', None, None, flags, self.mm_changed)
        sub(PROXY_NAME, PROPERTIES, 'PropertiesChanged', PROXY_PATH, PROXY_IFACE, flags, self.proxy_changed)
        sub('org.freedesktop.DBus', 'org.freedesktop.DBus', 'NameOwnerChanged', '/org/freedesktop/DBus',
            None, flags, self.owner_changed)
        self.schedule()

    def debug(self, msg):
        if self.verbose:
            log(msg)

    def call(self, name, path, iface, method, args=None, reply=None):
        return self.bus.call_sync(name, path, iface, method, args,
                                  self.GLib.VariantType.new(reply) if reply else None,
                                  self.Gio.DBusCallFlags.NONE, 5000, None)

    def schedule(self, *_):
        if self.pending is None:
            self.pending = self.GLib.timeout_add(150, self.sync)

    mm_changed = schedule

    def sync(self):
        self.pending = None
        try:
            objects = self.call(MM_NAME, MM_PATH, OBJECT_MANAGER, 'GetManagedObjects',
                                reply='(a{oa{sa{sv}}})').unpack()[0]
            calling = in_call(objects)
        except self.GLib.Error as error:
            self.debug('ModemManager not readable: ' + error.message)
            calling = False
        self.debug('in call' if calling else 'no call')
        self.policy.calls(calling)
        if calling and self.resync_source is None:
            self.resync_source = self.GLib.timeout_add_seconds(RESYNC_S, self.resync)
        return False

    def resync(self):
        if not self.policy.calling:
            self.resync_source = None
            return False
        self.schedule()
        return True

    def claim(self):
        try:
            has = self.call(PROXY_NAME, PROXY_PATH, PROPERTIES, 'Get',
                            self.GLib.Variant('(ss)', (PROXY_IFACE, 'HasProximity')), '(v)').unpack()[0]
            if not has:
                return False
            self.call(PROXY_NAME, PROXY_PATH, PROXY_IFACE, 'ClaimProximity')
            log('proximity claimed for the call')
            # The current value, as KWin's own client reads it after a claim;
            # later ones come as PropertiesChanged.
            near = self.call(PROXY_NAME, PROXY_PATH, PROPERTIES, 'Get',
                             self.GLib.Variant('(ss)', (PROXY_IFACE, 'ProximityNear')), '(v)').unpack()[0]
            self.GLib.idle_add(self.reading, bool(near))
            return True
        except self.GLib.Error as error:
            log('proximity claim failed: ' + error.message)
            return False

    def reading(self, near):
        self.debug('proximity ' + ('near' if near else 'far'))
        self.policy.proximity(near)
        return False

    def release(self):
        try:
            self.call(PROXY_NAME, PROXY_PATH, PROXY_IFACE, 'ReleaseProximity')
            log('proximity released')
        except self.GLib.Error as error:
            log('proximity release failed (the proxy drops it when we leave): ' + error.message)

    def proxy_changed(self, conn, sender, path, iface, signal_name, params):
        _iface, changed, _invalidated = params.unpack()
        if 'ProximityNear' in changed:
            self.reading(bool(changed['ProximityNear']))

    def owner_changed(self, conn, sender, path, iface, signal_name, params):
        name, _old, new = params.unpack()
        if name == PROXY_NAME and self.policy.calling:
            # The proxy left (its claims went with it) or came back: display
            # on, then claim again from the next read of the calls.
            log('sensor proxy ' + ('restarted' if new else 'left the bus') + ' during a call')
            if not new:
                self.policy.claimed = False
            self.policy.stop()
            self.policy.calling = False
            self.schedule()
        elif name == MM_NAME:
            self.schedule()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dry-run', action='store_true', help='log the DPMS commands instead of running them')
    ap.add_argument('--verbose', action='store_true')
    a = ap.parse_args(argv)
    daemon = Daemon(a.dry_run, a.verbose)
    GLib = daemon.GLib
    loop = GLib.MainLoop()

    def quit_():
        loop.quit()
        return False
    try:
        import gi
        gi.require_version('GLibUnix', '2.0')
        from gi.repository import GLibUnix
        add_signal = GLibUnix.signal_add
    except (ImportError, ValueError):
        add_signal = GLib.unix_signal_add
    add_signal(GLib.PRIORITY_DEFAULT, signal.SIGTERM, quit_)
    add_signal(GLib.PRIORITY_DEFAULT, signal.SIGINT, quit_)
    try:
        loop.run()
    finally:
        daemon.policy.stop()
    return 0


if __name__ == '__main__':
    sys.exit(main())
