r"""E2E mirror ride: the partner sits as a passenger in the host's car (a network mirror in the partner's game) while the
host drives it straight at a lamp post. Dual instance, one local server (the first to join is the server's host).
Both games (SACOOP_E2E_RIDE=1, WorldObjects.cpp RideE2e + Vehicles RideLog) go to Grove Street; the host puts a Blista 45 m
in front of a lamp post on flat ground, the partner warps in as its passenger; the host holds W.

How the feature can fail (each is a check below):
  1. no ride: the host's car or the partner's seat never happens (setup lines missing, partner not in the mirror).
  2. radar zoom: the game zooms the radar by the speed of the player's vehicle. In the partner's game that vehicle is the
     mirror; if its speed seen after the game's physics step (what the radar reads) drops toward 0 between packets, or jumps
     from frame to frame, or differs much from the host's real speed, the radar zooms in and out. Checked over the steady
     window (host >= 8 m/s, before its first pole goes down): partner speed vs the host's speed at the same wall time (both
     logs share the PC clock), the lowest ratio, and the biggest frame-to-frame change.
  3. poles: the host's car knocks poles down in the host's game; the partner's game must show the same poles down (state
     "down" = changed model/smashed, loose, or tilted). A mirror that passes through poles leaves them standing there.
  4. crash / exception / game dir not restored.
-> out/mirror_ride.txt (PASS/FAIL lines), out/mirror_ride.log (details), out/mirror_ride_*.coop.log.
"""
import os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import contextlib, types  # noqa: E402
import dual, game, gamelock  # noqa: E402

OUT = os.path.join(HERE, "out", "mirror_ride.txt")
LOG = os.path.join(HERE, "out", "mirror_ride.log")
ASI = os.environ.get("MIRROR_RIDE_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7798
VK_W = 0x57
u32 = game.u32
N = r"(-?\d+(?:\.\d+)?)"
TS = r"\[(\d\d):(\d\d):(\d\d\.\d+)\]"
SPEED = re.compile(TS + rf" DBG E2E ride speed (pre|post) (own|mirror) {N} net={N} frozen=(\d) dt={N}")
POLE = re.compile(TS + rf" DBG E2E ride pole model=(\d+) origin={N},{N},{N} down=(\d) stage=(\w+)")
HOSTCAR = re.compile(TS + r" INF E2E ride: host's car")
SEATED = re.compile(TS + r" INF E2E ride: partner warped")


def secs(m): return int(m[1]) * 3600 + int(m[2]) * 60 + float(m[3])


def hold(vk, s):
    sc = u32.MapVirtualKeyW(vk, 0)
    u32.keybd_event(vk, sc, 0, 0); time.sleep(s); u32.keybd_event(vk, sc, 2, 0)


def wait_log(get, pattern, timeout, gs):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in gs: g.check()
        if re.search(pattern, get()): return
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def speeds(text, phase, kind):
    return [(secs(m), float(m[6]), float(m[7])) for m in SPEED.finditer(text) if m[4] == phase and m[5] == kind]


def at(series, t):  # the sample nearest in time
    return min(series, key=lambda s: abs(s[0] - t))


def main():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("MIRROR_RIDE_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    # the game dir is shared with other agents' runs: hold the lock before the tree snapshot (dual.pair would take it after,
    # and another run's install showed up as "not restored"); pair() then must not take it a second time
    gamelock.acquire("MirrorCarFix")
    dual.gamelock = types.SimpleNamespace(hold=lambda owner: contextlib.nullcontext())
    try:
        run(lines, detail, chk)
    finally:
        gamelock.release("MirrorCarFix")


def run(lines, detail, chk):
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_RIDE"] = "1"
    logs, fatal, driver = {}, None, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="MirrorCarFix", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E ride: host's car", 120, gs)
                driver, other = (p.host, "host") if "E2E ride: host's car" in L()["host"] else (p.partner, "partner")
                wait_log(lambda: L()["partner" if other == "host" else "host"], r"E2E ride: partner warped", 60, gs)
                time.sleep(4)
                driver.focus(); time.sleep(1)
                hold(VK_W, 13.0); time.sleep(4)  # 45 m to the pole: ~6 s; the car goes on past it
                for g in gs: g.check()
                time.sleep(2)
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
        dname = "host" if driver is p.host else "partner"
        oname = "partner" if dname == "host" else "host"
        dtext, otext = logs[dname], logs[oname]
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", dtext + otext)) == 0, "no exception in either coop.log")
        hc, st = HOSTCAR.search(dtext), SEATED.search(otext)
        chk(hc is not None and st is not None, "setup: host's car aimed at a pole, partner warped in as passenger")
        hs = speeds(dtext, "post", "own")
        ps = speeds(otext, "post", "mirror")
        pre = speeds(otext, "pre", "mirror")
        chk(len(hs) > 100 and len(ps) > 100, "partner rides the mirror, host drives its own car (frame samples)", f"host {len(hs)} partner mirror {len(ps)}")
        if hs and ps and hc:
            t0 = secs(hc)
            poles = lambda text: [(secs(m), (float(m[5]), float(m[6])), int(m[8])) for m in POLE.finditer(text)]
            hp = [(t, o) for t, o, d in poles(dtext) if d and t > t0]
            first_hit = min([t for t, o in hp], default=1e9)
            fast = [s for s in hs if s[1] >= 8.0]
            chk(bool(fast), "host drives at least 8 m/s", f"max={max((s[1] for s in hs), default=0):.1f}")
            if fast:
                a, b = fast[0][0], min(first_hit - 0.6, fast[0][0] + 6.0)
                win = [s for s in ps if a + 1.0 <= s[0] <= b]  # a second for the partner's mirror to pick the speed up
                chk(len(win) >= 30, "steady window has partner frames", f"{len(win)} frames in {b - a:.1f} s")
                if len(win) >= 30:
                    ratio = [s[1] / max(at(hs, s[0])[1], 0.1) for s in win]
                    jump = max(abs(win[i + 1][1] - win[i][1]) for i in range(len(win) - 1))
                    preseen = [s for s in pre if a + 1.0 <= s[0] <= b]
                    chk(min(ratio) >= 0.5, "partner speed never drops under half the host's speed (radar zoom input)",
                        f"min ratio={min(ratio):.2f} max ratio={max(ratio):.2f} min speed={min(s[1] for s in win):.2f} host~{at(hs, win[0][0])[1]:.1f}")
                    chk(max(ratio) <= 1.5, "partner speed never exceeds 1.5x the host's", f"max ratio={max(ratio):.2f}")
                    chk(jump <= 2.0, "partner speed changes at most 2 m/s between frames", f"max frame step={jump:.2f} m/s; pre-physics min={min((s[1] for s in preseen), default=-1):.2f}")
            chk(len(hp) >= 1, "host's car knocked at least one pole down", f"{len(set(o for t, o in hp))} poles at {sorted(set(o for t, o in hp))[:6]}")
            pdown = {}
            for t, o, d in poles(otext):
                if d and t > t0: pdown.setdefault(o, t)
            hdown = {}
            for t, o in hp: hdown.setdefault(o, t)
            missing = [o for o in hdown if o not in pdown]
            chk(bool(hdown) and not missing, "every pole the host knocked down is down in the partner's game", f"host {len(hdown)} partner {len(pdown)} missing={missing[:6]}")
            lat = [pdown[o] - hdown[o] for o in hdown if o in pdown]
            if lat: chk(max(lat) <= 2.0, "partner's pole falls within 2 s of the host's", f"latency max={max(lat):.2f} min={min(lat):.2f}")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "mirror_ride_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"mirror_ride_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
