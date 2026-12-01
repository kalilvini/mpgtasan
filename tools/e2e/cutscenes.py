r"""E2E cutscenes: SACOOP_E2E_CUTSCENE=<names> (ScenePartner.cpp E2eCutscene) makes the server's host load the first cutscene of the
list that DE's classic loader takes, start it, and clear it after the end; every game presses skip (a vote) 8 s into it. The partner
has to load/start the same cutscene (objects exist after Start, the partner stands at a spot of the scene near the cutscene CJ and an
animation plays on it), the skip has to go through the vote on both, both have to clear and come back to gameplay.
Dual instance, both plain clients of one local server. -> out/cutscenes.txt (PASS/FAIL lines), out/cutscenes.log, out/cutscenes_*.coop.log.

Way mode: `cutscenes.py INTRO1A` (or SWEET1B...) runs that one cutscene for 40 s (skip after 45 s) and checks the partner's once-a-second
"E2E scene" lines (the animation read back from the ped's animation list, not what was asked for; the way's wish at that time of
CJ's clock; the distance to the cutscene CJ) -> out/cutscene_way_<NAME>.txt. The ways it can fail:
  1. the partner is not on the scene's way at all (pose is not "way", the way never found: no samples);
  2. it leaves the way by more than the tolerance (0.35 m) between the keys;
  3. it jumps more than 2 m between two seconds where the way itself did not (a teleport of the copy);
  4. the animation is not the way's: stands while the way walks, walks while it stands, no animation at all ("-");
  5. the animation restarts all the time (a task given again and again: the clip, the walk or the turn never gets past its first
     frames): the "clip"/"walks" lines of the log come more than once in 2 s on average (the loop was one per 0.55 s);
  6. the partner is lost from the cutscene's CJ (further than 12 m for more than 3 s).
"""
import math, os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

WAY = sys.argv[1].upper() if len(sys.argv) > 1 else None
STEM = f"cutscene_way_{WAY}" if WAY else "cutscenes"
OUT = os.path.join(HERE, "out", STEM + ".txt")
LOG = os.path.join(HERE, "out", STEM + ".log")
ASI = os.environ.get("CUTSCENES_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7798


def wait_log(get, pattern, timeout, gs):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in gs: g.check()
        m = re.search(pattern, get())
        if m: return m
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def way_checks(chk, ptext, htext):
    """ptext: the partner game's log (its own player is the partner's character)."""
    rx = re.compile(r"\[(\d+):(\d+):(\d+\.\d+)\] INF E2E scene t=(-?[\d.]+) pose=(\w+) want=(\S+) play=(\S+) dWay=(-?[\d.]+) wp=(-?[\d.]+),(-?[\d.]+) at=(-?[\d.]+),(-?[\d.]+),(-?[\d.]+) dCJ=([\d.]+)")
    S = []
    for m in rx.finditer(ptext):
        h, mi, sec = int(m[1]), int(m[2]), float(m[3])
        S.append(dict(wall=h * 3600 + mi * 60 + sec, t=float(m[4]), pose=m[5], want=m[6], play=m[7], dway=float(m[8]), wp=(float(m[9]), float(m[10])),
                      at=(float(m[11]), float(m[12])), dcj=float(m[14])))
    way = [x for x in S if x["pose"] == "way" and x["want"] != "-"]
    chk(len(way) >= 10, "partner: on the scene's way for 10+ seconds (pose way, way found)", f"{len(way)} of {len(S)} samples")
    kind = lambda p: "walk" if "coopwk" in p else "turn" if "Turn_" in p else "none" if p == "-" else "idle"
    ok = [kind(x["play"]) == x["want"] for x in way]
    good = sum(1 for i, o in enumerate(ok) if o or (i and ok[i - 1]) or (i + 1 < len(ok) and ok[i + 1]))  # a second's slack at each change
    bad = [f"t={x['t']:.1f} want {x['want']} play {x['play']}" for i, x in enumerate(way) if not (ok[i] or (i and ok[i - 1]) or (i + 1 < len(ok) and ok[i + 1]))]
    chk(way and good >= 0.9 * len(way), "partner: the animation playing (read back) is the way's walk/idle/turn", f"{good}/{len(way)} seconds; wrong: {bad[:6]}; kinds {dict((k, sum(1 for x in way if x['want'] == k)) for k in ('walk', 'idle', 'turn'))}")
    far = [x for x in way if x["dway"] > 0.35]
    chk(way and not far, "partner: stays within 0.35 m of the way", f"max {max((x['dway'] for x in way), default=-1):.2f} m, {len(far)} samples over")
    jumps = []
    for a, b in zip(S, S[1:]):
        if b["wall"] - a["wall"] > 2.5: continue
        d = math.dist(a["at"], b["at"])
        if d > 2.0 and math.dist(a["wp"], b["wp"]) <= 2.0: jumps.append(f"t={b['t']:.1f} {d:.1f} m")
    chk(S and not jumps, "partner: no teleport above 2 m between seconds (outside the way's own jumps)", f"{len(S)} samples; {jumps[:6]}")
    span = max(1.0, (S[-1]["wall"] - S[0]["wall"]) if S else 1.0)
    starts = len(re.findall(r"Cutscene partner( walks|: clip| turns|: \S+/\S+ by the scene)", ptext))
    chk(starts <= span / 2.0, "partner: the animation is not restarted over and over", f"{starts} starts in {span:.0f} s")
    lost = sum(1 for x in S if x["dcj"] > 12.0)
    chk(lost <= 3, "partner: stays with the cutscene CJ (12 m)", f"{lost} seconds further; max {max((x['dcj'] for x in S), default=-1):.1f} m")
    n = len([l for l in htext.splitlines() if "E2E scene" in l])
    chk(n >= 10, "host: reads back the partner's copy too (E2E scene lines)", f"{n} lines")


def main():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("CUTSCENES_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_CUTSCENE"] = WAY or os.environ.get("CUTSCENES_NAMES", "SWEET1A,SWEET1B,SMOKE1A,INTRO1A,DATE1a,GROVE1a,SWEET2A,RYDER1A,CAS_1a,HEIST1a")
    if WAY: os.environ["SACOOP_E2E_SKIP_S"] = "45"
    logs, fatal, actor = {}, None, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="Cutscenes", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E: host loads cutscene", 180, gs)
                actor = p.host if "E2E: host loads cutscene" in L()["host"] else p.partner
                wait_log(lambda: (L()["host"] if actor is p.host else L()["partner"]), r"E2E: host cutscene cleared|did not finish|never started", 240, gs)
                time.sleep(8)  # the end reaches the other game, both play on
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
        for name in ("CCutsceneMgr::LoadCutsceneData", "CCutsceneMgr::Start", "CCutsceneMgr::IsSkipPressed"):
            chk(f"Hooked {name} @" in htext and f"Hooked {name} @" in otext, f"hook installed in both games: {name}")
        m = re.search(r"E2E: host cutscene (\w+) loaded", htext)
        chk(m is not None, "host: a cutscene loads through the classic loader", m.group(0) if m else "none of the names loaded")
        cs = m.group(1) if m else "?"
        chk(f"Cutscene {cs} loading (replicated)" in htext, "host: the load is replicated")
        chk(re.search(rf"Cutscene {cs} starting \(replicated\)", htext) is not None, "host: the start is replicated")
        m = re.search(r"E2E: host cutscene running \((\d+) objects after Start", htext)
        chk(m is not None and int(m.group(1)) > 0, "host: cutscene objects exist once Start has run (the loader makes them there)", m.group(0) if m else "cutscene never ran")
        chk(re.search(r"Cutscene clips: [1-9]\d* of \d+ standing, \d+ of \d+ walking loaded", htext + otext) is not None, "mocap clips made from anim/cuts and loaded as a block",
            (re.findall(r"Cutscene clips:[^\n]*", htext + otext) or ["no log line"])[0])
        chk(re.search(rf"Cutscene {cs} spot \(shot \d+\): (stand|lean|walk|way)", htext) is not None, "host: picks a spot in the scene", (re.findall(r"Cutscene \w+ spot[^\n]*", htext) or ["none"])[0])
        chk("Cutscene spot from the host" in otext, "partner: gets the host's spot (CS_SPOT)")
        m = re.search(r"Cutscene partner placed at [-\d.,]+: ([\d.]+) m from the cutscene CJ .*?, ([\d.]+) m from where it was", otext)
        chk(m is not None and 0.8 <= float(m.group(1)) <= 8.0 and float(m.group(2)) >= 0.8, "partner: placed inside the scene near the cutscene CJ, not frozen where it was",
            m.group(0) if m else "no placement logged")
        chk("Cutscene partner copy placed at" in htext, "host: the partner's copy is held at the scene's spot")
        chk("E2E: partner character plays" in htext and "E2E: partner character plays" in otext, "an animation plays on the partner's character in both games",
            "; ".join(re.findall(r"E2E: partner character plays [^\n]*", htext + otext)[:3]))
        chk("Cutscene partner: looks at" in htext or "Cutscene partner: looks at" in otext, "the partner's character looks at the scene (IK look-at)")
        chk("E2E: host cutscene running" in htext, "host: the cutscene runs")
        chk(f"Host cutscene {cs}: loading here" in otext, "partner: loads the host's cutscene")
        chk("Host cutscene started here" in otext, "partner: starts it")
        chk("E2E: skip pressed" in htext and "E2E: skip pressed" in otext, "both games press skip")
        chk(len(re.findall(r"Cutscene skip: player \d+ agreed", htext)) >= 2, "host: the vote collects both players")
        chk("Cutscene skipped: everybody agreed" in htext, "host: skips once everybody agreed")
        chk("Cutscene ended (replicated" in htext, "host: the end is replicated")
        chk("Host cutscene ended" in otext, "partner: told the host's cutscene ended")
        chk("Host cutscene finished here" in otext, "partner: clears its cutscene and returns to gameplay")
        chk("E2E: host cutscene cleared" in htext, "host: finished and cleared, control back")

        if WAY: way_checks(chk, otext, htext)

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "cutscenes_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"cutscenes_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
