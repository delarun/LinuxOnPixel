#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Block system sleep while a voice call is ringing or active (Pixel 10a / Plasma Mobile).

On Pixel 7 Pro (Omarchy/Hyprland) this role is played by `omamobile-call-watch`
from `omamobile-shell`. Our Arch + Plasma Mobile setup has no `omamobile-shell`,
and `omamobile-modem-sit`'s sleep hook returns 0 even when `screen-state off` is
refused with "Call in progress". Without this daemon, PowerDevil could suspend
the phone in the middle of a CS voice call.

Subscribes to `/run/omamobile-sit/socket` (`{"action": "subscribe"}`), holds a
logind block-mode sleep inhibitor (`systemd-inhibit`) whenever any call has
`state != "terminated"`, and optionally wakes the Plasma display via
`kscreen-doctor --dpms on` when an incoming call starts ringing.

Never logs phone numbers or caller identities.
"""
import json
import os
import signal
import socket
import subprocess
import sys
import time

RUN_DIR = os.environ.get("OMAMOBILE_SIT_RUN", "/run/omamobile-sit")
SOCK_PATH = os.path.join(RUN_DIR, "socket")
WAKE_SCREEN = os.environ.get("LINUXONPIXEL_CALL_WAKE_SCREEN", "1") != "0"

stop_requested = False


def handle_signal(signum, _frame):
    global stop_requested
    stop_requested = True


def log(msg):
    print(f"linuxonpixel-call-inhibit: {msg}", flush=True)


def wake_plasma_screen():
    """Turn display DPMS on via kscreen-doctor in the active Plasma session."""
    if not WAKE_SCREEN:
        return
    try:
        ps = subprocess.run(
            ["ps", "-o", "user=", "-C", "plasmashell"],
            capture_output=True, text=True, timeout=3, check=False,
        )
        user = (ps.stdout.strip().splitlines() or [""])[0].strip()
        if not user:
            return
        uid = subprocess.run(
            ["id", "-u", user],
            capture_output=True, text=True, timeout=3, check=False,
        ).stdout.strip()
        if not uid:
            return
        subprocess.run(
            [
                "runuser", "-u", user, "--",
                "env", f"XDG_RUNTIME_DIR=/run/user/{uid}", "WAYLAND_DISPLAY=wayland-0",
                "kscreen-doctor", "--dpms", "on",
            ],
            capture_output=True, timeout=5, check=False,
        )
    except (OSError, subprocess.SubprocessError) as exc:
        log(f"screen wake skipped: {type(exc).__name__}")


class Inhibitor:
    """Holds a systemd-inhibit child process while active."""

    def __init__(self):
        self.proc = None

    def set_held(self, want):
        if want and (self.proc is None or self.proc.poll() is not None):
            try:
                self.proc = subprocess.Popen(
                    [
                        "systemd-inhibit",
                        "--what=sleep",
                        "--who=linuxonpixel-call",
                        "--why=A voice call is ringing or active",
                        "--mode=block",
                        "sleep", "infinity",
                    ],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
                log("sleep inhibitor acquired (call active/ringing)")
            except OSError as exc:
                log(f"failed to acquire sleep inhibitor: {exc}")
                self.proc = None
        elif not want and self.proc is not None:
            self.release()

    def release(self):
        if self.proc is None:
            return
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=3)
        self.proc = None
        log("sleep inhibitor released (no active calls)")


def live_calls(status):
    calls = status.get("calls") or []
    return [c for c in calls if isinstance(c, dict) and c.get("state") != "terminated"]


def watch_once(inhibitor):
    ringing_ids = set()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(10)
        sock.connect(SOCK_PATH)
        sock.sendall(b'{"action": "subscribe"}\n')
        sock.settimeout(30)
        buf = b""
        while not stop_requested:
            try:
                chunk = sock.recv(4096)
            except socket.timeout:
                continue
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                if not raw.strip():
                    continue
                try:
                    msg = json.loads(raw.decode("utf-8", errors="replace"))
                except ValueError:
                    continue
                status = msg.get("status") if msg.get("event") == "status" else msg.get("result")
                if not isinstance(status, dict) or "calls" not in status:
                    continue
                live = live_calls(status)
                inhibitor.set_held(bool(live))
                now_ringing = {
                    str(c.get("id", "")) for c in live if c.get("state") in ("ringing-in", "waiting")
                }
                if now_ringing - ringing_ids:
                    wake_plasma_screen()
                ringing_ids = now_ringing


def main():
    signal.signal(signal.SIGTERM, handle_signal)
    signal.signal(signal.SIGINT, handle_signal)
    inhibitor = Inhibitor()
    try:
        while not stop_requested:
            if not os.path.exists(SOCK_PATH):
                inhibitor.release()
                time.sleep(2)
                continue
            try:
                watch_once(inhibitor)
            except OSError as exc:
                log(f"sitd socket disconnected ({type(exc).__name__}), retrying")
                inhibitor.release()
                time.sleep(2)
    finally:
        inhibitor.release()
    return 0


if __name__ == "__main__":
    sys.exit(main())
