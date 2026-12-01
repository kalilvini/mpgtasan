r"""E2E missions + progress + mission objects + mission speech hooks. SACOOP_E2E_MISSION=1 (Missions.cpp E2eMission) makes the
server's host raise the mission flag, print a text, a help box and a big message, add a radar blip and a mission object,
give +500 money and set an int stat; then lower the flag. The other game must show/mirror all of it.
Dual instance, both plain clients of one local server (the first to join is the server's host: the one whose log says
"E2E: host mission flag raised"). -> out/missions.txt (PASS/FAIL lines), out/missions.log (details), out/missions_*.coop.log.
"""
import os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game, gamelock  # noqa: E402

OUT = os.path.join(HERE, "out", "missions.txt")
LOG = os.path.join(HERE, "out", "missions.log")
ASI = os.environ.get("MISSIONS_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7799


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
    if not os.environ.get("MISSIONS_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    with gamelock.hold("Missions"):  # a run of the other agent has its coop.asi/coop dir in the game dir: not part of the baseline
        had_coop_dir = os.path.isdir(coop_dir)
        before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_MISSION"] = "1"  # both inherit it; only the server's host acts on it
    logs, fatal, actor = {}, None, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="Missions", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E: host mission flag raised", 60, gs)
                actor = p.host if "E2E: host mission flag raised" in L()["host"] else p.partner
                wait_log(lg, r"E2E: host mission flag lowered", 90, gs)
                time.sleep(5)  # the end reaches the other game
                for g in gs: g.check()
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
        hname = "host" if actor is p.host else "partner"
        oname = "partner" if hname == "host" else "host"
        htext, otext = logs[hname], logs[oname]
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", logs["host"] + logs["partner"])) == 0, "no exception in either coop.log")
        for name in ("CMessages::AddMessage", "CHud::SetHelpMessage", "CObject::ObjectDamage", "CAudioEngine::SetMissionAudioTarget",
                     "CAudioEngine::PlayLoadedMissionAudio", "CGenericGameStorage::SaveLoadSlot"):
            chk(f"Hooked {name} @" in htext and f"Hooked {name} @" in otext, f"hook installed in both games: {name}")
        for name in ("CTheScripts::OpcodeGroup3", "CTheScripts::OpcodeGroup6", "CTheScripts::HighlightImportantArea"):
            chk(f"Hooked {name} @" in htext and f"Hooked {name} @" in otext, f"hook installed in both games: {name}")
        chk("Mission started" in htext, "host: the mission flag starts a mission")
        chk("Host mission started" in otext, "partner: told the host's mission started")
        for what, txt in (("message text", "E2E mission text"), ("help box", "E2E mission help"), ("big message", "E2E mission big")):
            chk(re.search(rf'Host text \d+ shown: "{txt}"', otext) is not None, f"partner: the host's {what} is shown")
        chk(re.search(r"Mission blip \d+ sent", htext) is not None and re.search(r"Host blip \d+ applied", otext) is not None,
            "partner: the host's radar blip is applied")
        chk(re.search(r"Mission object [0-9A-F]{4} \(model 1271\) announced", htext) is not None, "host: the mission object is announced")
        chk(re.search(r"Mission object [0-9A-F]{4} \(model 1271\) (copied|found here)", otext) is not None, "partner: a mission object copy appears")
        chk(re.search(r"Mission reward \$500 applied", otext) is not None, "partner: the host's mission reward is applied (progress)")
        chk(re.search(r"Stats of player \d+ changed: id 90 = 7777", otext) is not None, "partner: the host's stat change arrives (progress)")
        chk(re.search(r"Look of player \d+ applied", otext) is not None, "partner: the host's look is applied (progress)")
        chk("Host mission ended" in otext, "partner: told the host's mission ended")
        chk("Mission ended" in htext, "host: the mission ends when the flag goes")
        # fades / widescreen: the host's DO_FADE / SWITCH_WIDESCREEN_BORDERS reach the partner and run there (widescreen byte)
        for what, pat in (("fade out", r"Script fade 2500 0 sent"), ("widescreen on", r"Script widescreen 1 0 sent"),
                          ("widescreen off", r"Script widescreen 0 0 sent"), ("fade in", r"Script fade 500 1 sent")):
            chk(re.search(pat, htext) is not None, f"host: its script's {what} is sent")
        for what, pat in (("fade out", r"Host script fade 2500 0 replayed"), ("widescreen on", r"Host script widescreen 1 0 replayed"),
                          ("widescreen off", r"Host script widescreen 0 0 replayed"), ("fade in", r"Host script fade 500 1 replayed")):
            chk(re.search(pat, otext) is not None, f"partner: the host's {what} is replayed")
        probes = re.findall(r"E2E partner: wide=(\d) fading=(\d) checkpoints=(\d+) at (-?[\d.]+),(-?[\d.]+),(-?[\d.]+) size ([\d.]+) "
                            r"locate=(\d+) sphere=(\d+) radar=(\d) ownMission=(-?\d+)", otext)
        chk(bool(probes), "partner: the probe lines are there", str(len(probes)))
        wides = [p[0] for p in probes]
        chk("1" in wides and "0" in wides[wides.index("1"):], "partner: TheCamera widescreen byte goes 1, then 0 again", "".join(wides)[:80])
        chk(any(p[0] == "1" and p[1] == "1" for p in probes), "partner: GET_FADING_STATUS reports the fade after the replayed DO_FADE")
        # locate markers / spheres: in the game's own marker array on the partner
        chk(any(int(p[7]) > 0 for p in probes), "partner: the host's locate marker is in the game's marker array")
        chk(any(int(p[8]) > 0 for p in probes), "partner: the host's DRAW_SPHERE sphere is in the game's marker array")
        # race checkpoints: the host's CCheckpoint (ScriptCheckpointArray, stride 16) arrives and is placed
        hcp = re.search(r"E2E: host widescreen on, fade out, checkpoint (-?\d+) at (-?[\d.]+),(-?[\d.]+),(-?[\d.]+) size 4.5", htext)
        chk(hcp is not None and hcp.group(1) != "-1", "host: the script checkpoint is created", hcp.group(0) if hcp else "")
        hpos = [float(hcp.group(i)) for i in (2, 3, 4)] if hcp else [0, 0, 0]
        chk(any(int(p[2]) > 0 and all(abs(float(p[3 + i]) - hpos[i]) < 0.5 for i in range(3)) and abs(float(p[6]) - 4.5) < 0.1 for p in probes),
            "partner: the host's checkpoint is placed (same position and size)", str(hpos))
        last = max((i for i, p in enumerate(probes) if int(p[2]) > 0), default=-1)
        chk(0 <= last < len(probes) - 1 and probes[-1][2] == "0", "partner: the checkpoint is deleted when the host's script deletes it")
        # CLEAR_AREA of copies: the host's mission clears the partner's car (its mirror), the owner deletes it
        chk(re.search(r"CLEAR_AREA at -?\d+ -?\d+, radius 60: [1-9]\d* cars of the other players cleared", htext) is not None,
            "host: CLEAR_AREA clears the partner's car copy")
        chk(re.search(r"Vehicle [0-9A-F]{4} \(model \d+\) cleared away by the host's mission", otext) is not None,
            "partner: its car is deleted by the host's CLEAR_AREA")
        # radar start points: only the radar's two reads learn of the host's mission, the partner's own flag stays down
        rad = [p for p in probes if p[9] == "1"]
        chk(bool(rad) and all(p[10] == "0" for p in rad), "partner: radar hide on while the host's mission runs, own mission flag untouched",
            str([p[10] for p in rad][:8]))

    with gamelock.hold("Missions"):  # the other agent's run may install coop.asi the moment ours let go: look at the dir under the lock
        cl = os.path.join(coop_dir, "crash.log")
        if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "missions_crash.log"))
        if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
        time.sleep(3)
        diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
        chk(not diff, "game dir restored", str(diff[:8]))
        cr = game.crashes_since(before_crash)
        chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"missions_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
