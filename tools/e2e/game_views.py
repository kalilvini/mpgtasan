r"""E2E: the shared game views (src/client/shared/game: Game.h entity/pool/camera/streaming views, Script runner, address rows)
against the live DE game. probe/game_views/GameViews.asi runs game::SelfTest(true) once the world is up (it spawns one car
beside CJ and removes it) and again 120 frames later (the clock must advance), logging `SELFTEST PASS|FAIL|SKIP <view>: ...`
to %TEMP%\GameViews.log. Writes tools/e2e/out/game_views.txt: one PASS/FAIL line per view, no pointers or numbers, so a
second run reproduces it byte for byte. Unattended (tools/e2e/game.py to_gameplay).

    py -3.12 tools/e2e/game_views.py        (game closed; hands off while it runs, ~3 min)
"""
import ctypes, os, re, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import game, gamelock  # noqa: E402

OUT = os.path.join(HERE, "out", "game_views.txt")
ASI = os.path.join(ROOT, "probe", "game_views", "bin", "GameViews.asi")
LOG = os.path.join(tempfile.gettempdir(), "GameViews.log")
OPTIONAL = {"ped.other", "cam.source"}  # depend on the world around CJ: a SKIP is fine, a FAIL is not
EXE_SHA256 = "ed7545eb"


def fatal_dialog():
    """True when UE shows its fatal-error dialog / crash reporter (a dead-end the game never leaves on its own)."""
    if game.pids("CrashReportClient.exe"): return True
    found = []
    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def cb(hw, _):
        n = ctypes.windll.user32.GetWindowTextLengthW(hw)
        buf = ctypes.create_unicode_buffer(n + 1)
        ctypes.windll.user32.GetWindowTextW(hw, buf, n + 1)
        if ctypes.windll.user32.IsWindowVisible(hw) and re.search(r"Fatal error|has crashed|LowLevelFatalError", buf.value, re.I): found.append(buf.value)
        return True
    ctypes.windll.user32.EnumWindows(cb, 0)
    return bool(found)


def watchdog(g, state):
    """Kills the game as soon as a fatal-error dialog shows up, so the run fails fast and the desktop is left clean."""
    while not state["stop"]:
        if fatal_dialog():
            state["fatal"] = True
            subprocess.run("taskkill /F /IM CrashReportClient.exe", shell=True, capture_output=True)
            g.kill()
            return
        time.sleep(1)


def parse(text):
    """-> {round: [(status, view, detail)]}; round 1 = SelfTest(true), round 2 = the repeat."""
    rounds, cur = {}, 0
    for line in text.splitlines():
        if "SELFTEST begin" in line: cur += 1
        m = re.search(r"SELFTEST (PASS|FAIL|SKIP) (\S+): (.*)", line)
        if m and cur: rounds.setdefault(cur, []).append(m.groups())
    return rounds


def main():
    r = subprocess.run([sys.executable, os.path.join(ROOT, "probe", "game_views", "build.py")], cwd=ROOT, capture_output=True, text=True)
    if r.returncode: sys.exit("probe build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    import hashlib
    sha = hashlib.sha256(open(os.path.join(game.GAME, game.EXE), "rb").read()).hexdigest()
    lines = [f"{'PASS' if sha.startswith(EXE_SHA256) else 'FAIL'} exe sha256 {sha[:8]}..."]
    if os.path.exists(LOG): os.remove(LOG)
    text, err = "", ""
    with gamelock.hold("FoundationGame"):
        if game.pids(): sys.exit("a game is running under no lock: close it")
        before_tree, before_crash = game.tree_snapshot(), game.crashes()  # taken while holding the lock
        with game.install({"GameViews.asi": ASI}):
            g = game.launch()
            wd = {"stop": False, "fatal": False}
            threading.Thread(target=watchdog, args=(g, wd), daemon=True).start()
            try:
                game.to_gameplay(g, log=print)
                t0 = time.time()
                while time.time() - t0 < 120:
                    text = open(LOG, encoding="utf-8", errors="replace").read() if os.path.exists(LOG) else ""
                    if "ALL_DONE" in text or not g.alive(): break
                    time.sleep(1)
                text = open(LOG, encoding="utf-8", errors="replace").read() if os.path.exists(LOG) else text
            except Exception as e:  # noqa: BLE001
                err = f"{type(e).__name__}: {e}"
            finally:
                wd["stop"] = True
                g.kill()
            if wd["fatal"]: err = err or "UE fatal-error dialog"
        diff = game.tree_diff(before_tree, game.tree_snapshot())  # still holding the lock, install already restored
        new_crashes = game.crashes_since(before_crash)
    m = re.search(r"GameViews: addresses (all resolved|INCOMPLETE)", text)
    lines.append(f"{'PASS' if m and m.group(1) == 'all resolved' else 'FAIL'} address rows resolved")
    rounds = parse(text)
    r1, r2 = rounds.get(1, []), rounds.get(2, [])
    if not r1: lines.append(f"FAIL no SelfTest output ({err or 'hook never ran'})")
    for status, view, _ in r1:
        if view in OPTIONAL: lines.append(f"{'FAIL' if status == 'FAIL' else 'PASS'} {view} (optional: passes or is skipped)")
        elif status == "SKIP": lines.append(f"FAIL {view} was skipped")
        else: lines.append(f"{status} {view}")
    clock = [s for s, v, _ in r2 if v == "timer.ms"]
    lines.append(f"{'PASS' if clock == ['PASS'] else 'FAIL'} timer.ms advances between two SelfTest calls")
    lines.append(f"{'PASS' if 'SELFTEST_ROUND1 OK' in text else 'FAIL'} round 1 (with vehicle) all views passed")
    lines.append(f"{'PASS' if 'SELFTEST_ROUND2 OK' in text else 'FAIL'} round 2 (repeat) all views passed")
    lines.append(f"{'PASS' if 'ALL_DONE' in text and not err else 'FAIL'} run completed without an error (no fatal-error dialog)")
    lines.append(f"{'PASS' if not new_crashes else 'FAIL'} no crash dump")
    if diff: print("game dir differs:", diff)
    lines.append(f"{'PASS' if not diff else 'FAIL'} game dir restored")
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(os.path.join(HERE, "out", "game_views.log"), "w", encoding="utf-8").write(text)  # details (numbers, pointers) for humans
    print("\n".join(lines))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
