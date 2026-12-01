r"""E2E patches: SACOOP_E2E_PATCHES=1 (app/patches/Patches.cpp, E2e) makes both games call CGameLogic::IsCoopGameGoingOn with the
remote player in Players[1] (the game's own condition for true), and the server's host (1) CREATE_CAR a vehicle model that is
not in memory (the CreateCarForScript guard loads it first), (2) make a random ped and move the partner's copy onto it by
SET_CHAR_COORDINATES (ClearSpaceForMissionEntity must not delete it). Dual instance, both plain clients of one local server.
-> out/patches.txt (PASS/FAIL lines), out/patches.log (details), out/patches_*.coop.log.
"""
import os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

OUT = os.path.join(HERE, "out", "patches.txt")
LOG = os.path.join(HERE, "out", "patches.log")
ASI = os.environ.get("PATCHES_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7804


def wait_log(get, pattern, timeout, gs):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in gs: g.check()
        m = re.search(pattern, get())
        if m: return m
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def main():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("PATCHES_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_PATCHES"] = "1"  # both inherit it; only the server's host makes the car and the ped
    logs = {}
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="Patches", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E patches: random ped alive", 180, gs)
                time.sleep(5)
                for g in gs: g.check()
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        chk(False, "run completed without a fatal dialog, crash or timeout", f"{type(e).__name__}: {e}")
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
    both = logs.get("host", "") + "\n" + logs.get("partner", "")
    if logs:
        h = logs["host"] if "E2E patches: CREATE_CAR" in logs["host"] else logs["partner"]  # the server's host is whichever joined first
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", both)) == 0, "no exception in either coop.log")
        bad = re.findall(r"[^\n]*(?:CGameLogic::IsCoopGameGoingOn|CCarCtrl::CreateCarForScript|CTheScripts::ClearSpaceForMissionEntity) not found[^\n]*", both)
        chk(not bad, "all three address rows resolved", str(bad[:3]))
        for what in ("CCarCtrl::CreateCarForScript", "CTheScripts::ClearSpaceForMissionEntity"):
            chk(all(f"Hooked {what} @" in logs[k] for k in ("host", "partner")), f"hook installed in both games: {what}")
        for who in ("host", "partner"):
            m = re.search(r"E2E patches: Players\[1\] set (\d), IsCoopGameGoingOn (\d)", logs[who])
            chk(m is not None and m[1] == "1" and m[2] == "0", f"IsCoopGameGoingOn is false with the remote player in Players[1] ({who})", str(m.groups() if m else None))
        m = re.search(r"E2E patches: CREATE_CAR model (\d+) was unloaded: handle (-?\d+) car (\d) loaded now (\d)", h)
        chk(m is not None and m[3] == "1" and m[4] == "1", "script CREATE_CAR of an unloaded model succeeds and leaves it loaded", str(m.groups() if m else None))
        chk(m is not None and re.search(rf"A script creates a car of model {m[1]} that is not in memory: loading it first", h) is not None,
            "the CreateCarForScript guard logged the load")
        chk(re.search(r"E2E patches: copy -?\d+ moved onto random ped", h) is not None, "the copy was moved onto a random ped")
        chk(re.search(r"ClearSpaceForMissionEntity skipped for a copy", h) is not None, "ClearSpaceForMissionEntity skipped for the copy")
        chk(re.search(r"E2E patches: random ped alive 1", h) is not None, "the random ped was not deleted")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "patches_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I) and not d.startswith("~coop\\world")]  # the mod rewrites its world copies
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"patches_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
