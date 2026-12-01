#!/usr/bin/env python3
"""On-device smoke test of libcoop.so: deploy, launch to gameplay, read the mod's log.

Pushes android/libs/arm64-v8a/libcoop.so to the game's mods/ folder, starts the game, taps through the intro to
"Resume" (never signs in, never starts the first mission), waits for the mod's "Game started" line, then prints the
address resolution, every hook failure and the SELFTEST lines. The game is stopped at the end unless --keep-running.

Needs: adb (device unlocked, root for chown of pushed files), a save that "Resume" loads.
    python3 tools/android/device_smoke.py --serial 192.168.1.41:35905 [--no-push] [--keep-running] [--wait-for TEXT]
Exit code: 0 when the game reached gameplay with no fatal signal and no SELFTEST FAIL.
"""
import argparse
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
PKG = "com.rockstargames.gtasa.de"
EXT = f"/sdcard/Android/data/{PKG}"
EXT_ROOT = f"/data/media/0/Android/data/{PKG}"
# Touch targets as fractions of the landscape screen (measured on 2712x1220).
RESUME = (0.207, 0.659)
SKIP_SIGN_IN = (0.707, 0.669)


class Device:
    def __init__(self, serial):
        self.serial = serial
        m = re.search(r"(\d+)x(\d+)", self.sh("wm size"))
        a, b = int(m.group(1)), int(m.group(2))
        self.w, self.h = max(a, b), min(a, b)  # the game runs landscape

    def adb(self, *args, check=True, timeout=120):
        r = subprocess.run(["adb", "-s", self.serial, *args], capture_output=True, timeout=timeout)
        if check and r.returncode:
            sys.exit(f"adb {' '.join(args)}: {r.stderr.decode(errors='replace').strip()}")
        return r.stdout.decode(errors="replace")

    def sh(self, cmd, check=True):
        return self.adb("shell", cmd, check=check)

    def tap(self, frac):
        self.sh(f"input tap {int(frac[0] * self.w)} {int(frac[1] * self.h)}")

    def log(self):
        return self.adb("logcat", "-d", "-v", "brief", "SACOOP:*", "DEBUG:*", "libc:F", "*:S")

    def ui_text_pos(self, text):
        """Centre of a native view showing `text` (the repack's dialogs), or None."""
        self.sh("uiautomator dump /sdcard/coop_ui.xml >/dev/null 2>&1", check=False)
        xml = self.sh("cat /sdcard/coop_ui.xml 2>/dev/null", check=False)
        m = re.search(r'text="' + re.escape(text) + r'"[^>]*bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"', xml)
        return ((int(m.group(1)) + int(m.group(3))) // 2, (int(m.group(2)) + int(m.group(4))) // 2) if m else None


def launch(dev, ready, timeout):
    """Starts the game and taps to gameplay. Returns the log once it contains `ready`, or None."""
    if "isKeyguardShowing=true" in dev.sh("dumpsys window | grep isKeyguardShowing", check=False):
        sys.exit("the phone is locked: unlock it first")
    dev.sh(f"am force-stop {PKG}")
    dev.sh("input keyevent KEYCODE_WAKEUP")
    dev.adb("logcat", "-b", "main,crash", "-c", check=False)
    dev.sh(f"monkey -p {PKG} -c android.intent.category.LAUNCHER 1", check=False)
    start, last_tap = time.time(), 0.0
    while time.time() - start < timeout:
        time.sleep(3)
        if "FlutterScreenHost" in dev.sh("dumpsys activity activities | grep topResumedActivity", check=False):
            dev.tap(SKIP_SIGN_IN)  # the Rockstar sign-in screen: skipped
            continue
        if pos := dev.ui_text_pos("Normal Action"):  # the repack's "While in development" dialog
            dev.sh(f"input tap {pos[0]} {pos[1]}")
            continue
        log = dev.log()
        if "Fatal signal" in log or ready in log:
            return log
        if time.time() - last_tap > 8:  # intros, then the main menu's Resume
            dev.tap(RESUME)
            last_tap = time.time()
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", required=True)
    ap.add_argument("--no-push", action="store_true")
    ap.add_argument("--keep-running", action="store_true")
    ap.add_argument("--selftest", action="store_true", help="run game::SelfTest(true) once in gameplay (spawns a car)")
    ap.add_argument("--wait-for", default="Game started", help="log text that means the run got far enough")
    ap.add_argument("--settle", type=int, default=20, help="seconds in gameplay before the log is read")
    ap.add_argument("--timeout", type=int, default=240)
    a = ap.parse_args()
    dev = Device(a.serial)
    if not a.no_push:
        so = ROOT / "android/libs/arm64-v8a/libcoop.so"
        if not so.exists():
            sys.exit(f"{so} missing: run sh android/build.sh")
        dev.sh(f"rm -f {EXT}/mods/libcoop.so.disabled")  # the mod menu's "Off" copy would show as a second "coop" entry
        dev.adb("push", str(so), f"{EXT}/mods/libcoop.so")
        # owned by the game (its uid changes on reinstall) so the mod menu can rename it to turn it off
        dev.sh(f"su -c 'chown $(stat -c %u {EXT_ROOT}/mods):ext_data_rw {EXT_ROOT}/mods/libcoop.so'")
    if a.selftest:
        dev.sh(f"touch {EXT}/coop/selftest")
    log = launch(dev, a.wait_for, a.timeout)
    ok = log is not None and "Fatal signal" not in log
    if ok:
        time.sleep(a.settle)
        log = dev.log()
        ok = "Fatal signal" not in log and bool(dev.sh(f"pidof {PKG}", check=False).strip())
    log = log or dev.log()
    keep = ("addresses:", "unresolved", "Hook failed", "SELFTEST", "Module", "Game started", "Fatal signal", "E/SACOOP", "W/SACOOP")
    for line in log.splitlines():
        if any(k in line for k in keep) or "DEBUG" in line[:10]:
            print(line)
    fails = log.count("SELFTEST FAIL")
    print(f"\nreached '{a.wait_for}': {ok}; SELFTEST pass {log.count('SELFTEST PASS')} fail {fails}; "
          f"unresolved rows {log.count('unresolved')}; hook failures {log.count('Hook failed')}")
    if not a.keep_running:
        dev.sh(f"am force-stop {PKG}", check=False)
    return 0 if ok and not fails else 1


if __name__ == "__main__":
    sys.exit(main())
