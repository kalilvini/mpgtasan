r"""E2E WorldB2: ped speech, voice, animations, trains in ONE dual run.
SACOOP_E2E_WORLDB2=1 (the modules' E2e hooks: PedSpeech.cpp, Anims.cpp, Trains.cpp) makes the server's host say a player line,
play a "playidles" and a DANCING animation and, after both players moved to the rail line at Unity Station, make and drive a
mission train; every game prints "E2E <what>: ..." lines, the other game must show the same. Voice: the harness' "Host"
instance transmits the 440 Hz test tone ([debug] voice_test_tone = 1), the other plays it. Dual instance, both plain clients of
one local server (the first to join is the server's host: the log with "E2E train: host moved"). -> out/worldb2.txt (PASS/FAIL),
out/worldb2.log (details), out/worldb2_*.coop.log.
"""
import contextlib, os, re, shutil, subprocess, sys, time, types

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game, gamelock  # noqa: E402

OUT = os.path.join(HERE, "out", "worldb2.txt")
LOG = os.path.join(HERE, "out", "worldb2.log")
ASI = os.environ.get("WORLDB2_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7802


def wait_log(get, pattern, timeout, gs):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in gs: g.check()
        m = re.search(pattern, get())
        if m: return m
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def floats(text, pattern):
    return [float(x) for x in re.findall(pattern, text)]


def run():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("WORLDB2_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server; "Host" sends the test tone
        tone = "voice_test_tone = 1\n" if name == "Host" else ""
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n{tone}")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_WORLDB2"] = "1"
    logs, fatal = {}, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="WorldB2", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E anim: host plays activity", 150, gs)
                wait_log(lg, r"E2E train: host rail [-\d.]+ speed [-\d.]+ stopped", 150, gs)
                # the host's phone-call mission ends ~35 s after its answer and its progress reloads the partner (at Unity Station, remote cars around):
                # wait for the reload and a remote vehicle mirrored after it, then let every change reach the other game
                wait_log(lg, r"moved on in the story[\s\S]*?Vehicle [0-9A-F]{4} \(model \d+\) created for player", 150, gs)
                time.sleep(10)
                for g in gs: g.check()
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
    if logs:
        both = logs["host"] + "\n" + logs["partner"]
        hname = "host" if "E2E train: host moved" in logs["host"] else "partner"  # the server's host is whichever joined first
        oname = "partner" if hname == "host" else "host"
        h, o = logs[hname], logs[oname]
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", both)) == 0, "no exception in either coop.log")
        bad = re.findall(r"[^\n]*(?:PedSpeech|Anims|Trains|Voice): [^\n]*(?:unresolved|are off|is off)[^\n]*", both)
        chk(not bad, "every WorldB2 address row resolved in both games", str(bad[:4]))
        for what in ("CAEPedSpeechAudioEntity::AddSayEvent", "CAEPedSpeechAudioEntity::LoadAndPlaySpeech",
                     "CTaskSimplePlayerOnFoot::PlayIdleAnimations", "CTrain::CreateMissionTrain"):
            chk(f"Hooked {what} @" in h and f"Hooked {what} @" in o, f"hook installed in both games: {what}")

        # ped speech: the host's player says a line, the other game plays the same context/bank/sound on its copy
        sp = re.search(r"E2E speech: host said context (\d+) -> (-?\d+) \(sent\)", h)
        chk(sp is not None and int(sp[2]) >= 0, "speech: the host's player said a line", str(sp.groups() if sp else None))
        txs = re.findall(r"Speech sent: player 0000 context (\d+), bank (\d+), sound (\d+)", h[:sp.end()] if sp else "")
        tx = txs[-1] if txs else None  # the line just before the host's E2E report (the game's own idle remarks come too)
        chk(tx is not None and sp is not None and tx[0] == sp[1], "speech: the host reported its line (context, bank, sound)", str(tx))
        rx = re.search(r"Speech of player \d+'s player 0000: context %s, bank %s, sound %s( \(not heard here\))?" % tx, o) if tx else None
        chk(rx is not None and rx[1] is None, "speech: the other game plays the same line on its copy", f"sent {tx} got {rx.group(0) if rx else None}")

        # voice: the "Host" instance sends the test tone (rms ~5650), the other game receives and opens an output stream
        vs = floats(logs["host"], r"Voice: \d+ frames sent, rms ([\d.]+)")
        chk(bool(vs) and max(vs) > 3000, "voice: the host captured and sent tone frames", str(vs[:3]))
        vr = floats(logs["partner"], r"Voice: \d+ frames received, rms ([\d.]+)")
        chk(bool(vr) and max(vr) > 3000, "voice: the partner received the frames (ADPCM decoded, rms like the sent one)", str(vr[:3]))
        chk("Voice: output stream opened" in logs["partner"] and "no speaker available" not in logs["partner"], "voice: the partner opened a waveOut stream and plays",
            str(re.findall(r"[^\n]*(?:speaker|output stream)[^\n]*", logs["partner"])[:2]))

        # anims: idle group 49 (OP_PLAY) and an activity block (DANCING)
        ea = re.search(r"E2E anim: host plays idle group 49 id (\d+) \(ok\)", h)
        la = re.search(rf"Local animation started: group 49 id ({ea[1] if ea else 0})\b", h)
        chk(la is not None, "anims: the host's idle animation is reported", str(la.groups() if la else None))
        ra = re.search(rf"Remote player \d+ animation: group 49 id ({ea[1] if ea else 0}) \(ok\)", o)
        chk(ra is not None and la is not None and ra[1] == la[1], "anims: the other game blended the same idle animation", str(ra.groups() if ra else None))
        chk(re.search(r"E2E anim: partner copy idle 1 ", o) is not None, "anims: the copy has the idle animation (group 49) playing")
        chk(re.search(r"(?i)Activity animation DANCING/\d+ \(started\)", h) is not None, "anims: the host's activity (DANCING) is reported")
        chk(re.search(r"(?i)Remote player \d+ activity animation DANCING/\d+", o) is not None, "anims: the other game plays the activity on its copy")
        chk(re.search(r"(?i)E2E anim: partner copy idle \d activity DANCING", o) is not None, "anims: the copy has a DANCING animation playing")

        # trains
        tm = re.search(r"E2E train: host made engine yes kind 0 track (\d+) rail ([-\d.]+) flags ([0-9A-F]{4})", h)
        chk(tm is not None and int(tm[3], 16) & 0x48 == 0x48, "trains: the host made a clockwise mission train (front carriage)", str(tm.groups() if tm else None))
        cp = re.search(r"Train \d+ of player \d+ \(kind (\d+), track (\d+)\) copied", o)
        chk(cp is not None and tm is not None and cp[1] == "0" and cp[2] == tm[1], "trains: the other game made a copy of the same kind and track", str(cp.groups() if cp else None))
        pr = floats(o, r"E2E train: partner copy kind 0 rail ([-\d.]+) speed")
        ps = floats(o, r"E2E train: partner copy kind 0 rail [-\d.]+ speed ([-\d.]+)")
        chk(len(pr) >= 3 and max(pr) - min(pr) > 5.0 and max(ps) > 0.1, "trains: the copy moves along the rails at the host's speed", f"rail {pr[:1]}..{pr[-1:]} speed max {max(ps) if ps else None}")
        hr = floats(h, r"E2E train: host rail ([-\d.]+) speed [-\d.]+ stopped")
        chk(bool(hr) and bool(pr) and abs(hr[-1] - pr[-1]) <= 3.0, "trains: the stopped copy sits at the host's rail distance", f"host {hr[-1:]} partner {pr[-1:]}")
        chk(re.findall(r"E2E train: partner copies \d+ random-off (\d)", o)[-1:] == ["1"], "trains: the partner near the host makes no random trains (flag synced)",
            str(re.findall(r"E2E train: partner copies \d+ random-off (\d)", o)[-1:]))
        chk(re.findall(r"E2E train: host rail [-\d.]+ speed [-\d.]+ \w+ random-off (\d)", h)[-1:] == ["0"], "trains: the host's own random trains stay on")

        # the partner stands far from home (unstreamed roads) among the host's cars: it survives the world reload and mirrors them
        rl = re.search(r"moved on in the story[\s\S]*?Game started \(player ready\)[\s\S]*?Vehicle [0-9A-F]{4} \(model \d+\) created for player", o)
        chk(rl is not None, "vehicles: the partner survives the host's world reload far from home and mirrors a remote vehicle there")
        chk(not re.search(r"Exception C0000005 at [0-9A-F]+ \(SanAndreas\.exe\+139031D\)", both), "vehicles: no crash in CAutomobile::PlaceOnRoadProperly")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "worldb2_crash.log"))
    time.sleep(3)  # the games' last writes land before the files go
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"worldb2_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


def main():
    # the lock covers the tree/crash snapshots too (another agent's run would show up in them); dual.pair's own hold is a no-op
    with gamelock.hold("WorldB2"):
        dual.gamelock = types.SimpleNamespace(hold=lambda owner: contextlib.nullcontext())
        run()


if __name__ == "__main__":
    main()
