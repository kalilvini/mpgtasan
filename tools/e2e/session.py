r"""E2E session/save slice: the host (mode=host, current game) uploads a world snapshot of its running game, the partner
(join) loads it through the game's own save pipeline and ends up in the host's world; the user's saves are never touched.

    py -3.12 tools/e2e/session.py     (builds, takes the game lock, two games ~6 min; hands off while it runs)

How it could fail (checked below): the host's snapshot is empty/never uploaded; the private-slot hooks (ISaveGameSystem
SaveGame/LoadGame) miss so the partner loads nothing or one of the user's saves; the load crashes (fatal dialog, crash
dump); the partner's world differs (position/money); the user's SaveGames/Profiles change; the game dir is not restored.
Artifact tools/e2e/out/session.txt: PASS/FAIL lines, no timestamps/pids/raw coordinates.
"""
import hashlib, os, re, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402
from ui_widgets import unicode_char  # noqa: E402

OUT = os.path.join(HERE, "out")
BIN = os.path.join(ROOT, "build", "release-x64", "bin")
USER = os.path.expandvars(r"%USERPROFILE%\Documents\Rockstar Games\GTA San Andreas Definitive Edition")
WORLD = re.compile(r"world state: pos (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) money (-?\d+)")


def user_saves_hash():
    """Hash of every file under SaveGames and Profiles (names, sizes, bytes): the user's saves must not change."""
    h = hashlib.sha256()
    for sub in ("SaveGames", "Profiles"):
        for root, _, names in sorted(os.walk(os.path.join(USER, sub))):
            for n in sorted(names):
                p = os.path.join(root, n)
                h.update(os.path.relpath(p, USER).encode())
                h.update(open(p, "rb").read())
    return h.hexdigest()


def main():
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
    if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    res, steps = [], []
    log = lambda s: (steps.append(s), print(s, flush=True))
    check = lambda ok, what: res.append(f"{'PASS' if ok else 'FAIL'} {what}")
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop = os.path.isdir(coop_dir)
    keep = tempfile.mkdtemp(prefix="sacoop_coopdir_")
    if had_coop: shutil.copytree(coop_dir, os.path.join(keep, "coop"))  # the mod writes world\\ and server-data\\ here: put back as found
    saves0, tree0, crash0 = user_saves_hash(), game.tree_snapshot(), game.crashes()
    fixture = hashlib.sha256(open(game.TEST_SAVE, "rb").read()).hexdigest()
    slot10 = os.path.join(game.SAVES, game.TEST_SLOT)
    auto = {}
    os.environ["SACOOP_E2E_AUTOSAVE"] = "1"  # enables the mod's /autosave command
    logs = {}
    try:
        files = {"coop.asi": os.path.join(BIN, "coop.asi"), "coop/coop-server.exe": os.path.join(BIN, "coop-server.exe")}
        with dual.pair(files=files, own_server=False, owner="SessionSave", log=log) as p:
            t0 = time.time()
            while time.time() - t0 < 300:
                for g in (p.host, p.partner): g.check()
                logs = p.logs()
                if len(WORLD.findall(logs["partner"])) >= 2 and logs["partner"].count("Game started") >= 2: break
                time.sleep(3)
            time.sleep(15)  # let the world run: a crash after the load shows up here
            # the game's autosave (SaveLoadSlot 9 = GTASAsf10) on the host: must refresh the server's world, not the user's file
            logs = p.logs()
            auto["up0"], auto["load0"] = logs["host"].count("World snapshot uploaded"), logs["partner"].count("Loading save")
            p.focus(p.host); time.sleep(1)
            p.host.key(0x54, 0.1); time.sleep(1)
            for ch in "/autosave": unicode_char(ch)
            p.host.key(0x0D, 0.1); time.sleep(10)
            logs = p.logs()
            auto["up1"], auto["load1"] = logs["host"].count("World snapshot uploaded"), logs["partner"].count("Loading save")
            auto["file"] = hashlib.sha256(open(slot10, "rb").read()).hexdigest()
            for g in (p.host, p.partner): g.check()
            logs = p.logs()
            # disconnect path: the partner's game dies, the host keeps running and sees it leave
            p.partner.kill()
            time.sleep(10)
            p.host.check()
            logs = p.logs()
            res_alive = p.host.alive()
        check(res_alive, "host survives the partner leaving")
    except Exception as e:
        res.append(f"FAIL {type(e).__name__}: {str(e).splitlines()[0] if str(e) else ''}")
    host, partner = logs.get("host", ""), logs.get("partner", "")
    hw, pw = WORLD.findall(host), WORLD.findall(partner)
    check("Local server started" in host, "host started its own server (mode = host)")
    check("World snapshot uploaded" in host, "host uploaded a snapshot of its running game")
    check(not re.search(r"SaveLoadSlot failed|save flow:", host + partner), "no save-flow error in either log")
    check("Loading save" in partner and "ShutDownForRestart" in partner, "partner loaded the received world (restart event seen)")
    up = re.search(r"World snapshot uploaded \((\d+) bytes\)", host)
    got = re.search(r"Loading save .* \((\d+) bytes\)", partner)
    check(bool(up and got and up.group(1) == got.group(1)), "partner loaded exactly the bytes the host uploaded")
    check(len(pw) >= 2 and len(hw) >= 1, "partner reached gameplay in the loaded world")
    if len(pw) >= 2 and hw:
        h, q = [float(x) for x in hw[0][:3]], [float(x) for x in pw[-1][:3]]
        d = max(abs(a - b) for a, b in zip(h, q))
        check(d < 2.0, "partner stands where the host's snapshot was taken (|diff| < 2 m)")
        check(hw[0][3] == pw[-1][3], "partner has the host's money")
    check(not re.search(r"Exception [0-9A-F]{8} at", host + partner), "no crash in the coop logs")
    time.sleep(2)
    check(not game.crashes_since(crash0), "no crash dump")
    check(user_saves_hash() == saves0, "user's SaveGames/Profiles unchanged (hash)")
    check(auto.get("file") == fixture, "autosave during the session did not touch GTASAsf10.sav (still the fixture)")
    check(auto.get("up1", 0) == auto.get("up0", 9) + 1, "autosave landed as a snapshot upload to the server")
    check(auto.get("load1") == auto.get("load0"), "partner was not reloaded by the autosave (not 'progress')")
    shutil.rmtree(coop_dir, ignore_errors=True)
    if had_coop: shutil.copytree(os.path.join(keep, "coop"), coop_dir)
    shutil.rmtree(keep, ignore_errors=True)
    diff = [d for d in game.tree_diff(tree0, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    check(not diff, "game dir restored" + (f": {diff[:6]}" if diff else ""))
    os.makedirs(OUT, exist_ok=True)
    open(os.path.join(OUT, "session.log"), "w", encoding="utf-8").write("\n".join(steps) + "\n--- host\n" + host + "\n--- partner\n" + partner + "\n")
    open(os.path.join(OUT, "session.txt"), "w", encoding="utf-8").write("\n".join(res) + "\n")
    print("\n".join(res))
    sys.exit(1 if any(l.startswith("FAIL") for l in res) else 0)


if __name__ == "__main__":
    main()
