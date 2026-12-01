r"""E2E players: the remote player (a second CPlayerPed driven by the sender's CPad getter results and camera) on DE.

Two game instances (tools/e2e/dual.py) against one local x64 coop-server, both as clients. The HOST gets real harness input
(W, D, RMB + LMB with a pistol the module gives it) and the PARTNER must show the remote ped: in the pool with a visible actor, on the host's path,
facing/aiming the host's way, firing, while the partner's own CJ and camera stay put. Then the same the other way round
(partner walks, host sees it). Evidence = the `PLAYERS ...` lines both coop.log files carry under verbose_log
(src/client/entities/player/Players.cpp LogSummary). Artifact tools/e2e/out/players.txt has PASS/FAIL lines with their
thresholds only (deterministic); measured values go to out/players.log.

    py -3.12 tools/e2e/players.py       (game closed; hands off while it runs, ~8 min)
    PLAYERS_ASI=<coop.asi> skips the build (a private build while other slices are mid-port)
"""
import math, os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

OUT = os.path.join(HERE, "out", "players.txt")
LOG = os.path.join(HERE, "out", "players.log")
ASI = os.environ.get("PLAYERS_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7795
VK_W, VK_D = 0x57, 0x44
u32 = game.u32

NUM = r"(-?\d+(?:\.\d+)?)"
ME = re.compile(rf"PLAYERS me pos={NUM},{NUM},{NUM} rot={NUM} aim={NUM} weapon=(-?\d+) clip=(-?\d+) total=(-?\d+) camfront={NUM},{NUM} camorient={NUM} wm=(\d+)")
PEER = re.compile(rf"PLAYERS peer (\d+) pos={NUM},{NUM},{NUM} rot={NUM} aim={NUM} weapon=(-?\d+) clip=(-?\d+) total=(-?\d+) shots=(\d+) ")
SPAWN = re.compile(r"Remote player (\d+) spawned \(ped \S+, handle (-?\d+), type (\d+), created by (\d+), actor (\d), visible (\d), in pool (\d)\)")


def parse(text):
    me = [dict(p=tuple(map(float, m.groups()[0:3])), rot=float(m[4]), aim=float(m[5]), weapon=int(m[6]), clip=int(m[7]), total=int(m[8]),
               cam=(float(m[9]), float(m[10])), orient=float(m[11]), wm=int(m[12])) for m in ME.finditer(text)]
    peer = [dict(id=int(m[1]), p=tuple(map(float, m.groups()[1:4])), rot=float(m[5]), aim=float(m[6]), weapon=int(m[7]), clip=int(m[8]),
                 total=int(m[9]), shots=int(m[10])) for m in PEER.finditer(text)]
    return me, peer


def d3(a, b): return math.dist(a, b)
def d2(a, b): return math.hypot(a[0] - b[0], a[1] - b[1])
def adiff(a, b):
    d = (a - b + math.pi) % (2 * math.pi) - math.pi
    return abs(d)


def seg_dist(p, a, b):
    ax, ay, bx, by = a[0], a[1], b[0], b[1]
    vx, vy = bx - ax, by - ay
    L = vx * vx + vy * vy
    t = 0 if L == 0 else max(0, min(1, ((p[0] - ax) * vx + (p[1] - ay) * vy) / L))
    return math.hypot(p[0] - (ax + t * vx), p[1] - (ay + t * vy))


def path_dist(p, path):
    return min(seg_dist(p, path[i], path[min(i + 1, len(path) - 1)]) for i in range(len(path)))


# ---- host input ---------------------------------------------------------------------------------------------------
def hold(g, vk, secs):
    sc = u32.MapVirtualKeyW(vk, 0)
    u32.keybd_event(vk, sc, 0, 0); time.sleep(secs); u32.keybd_event(vk, sc, 2, 0)


def mouse(down, up): u32.mouse_event(down, 0, 0, 0, 0); return lambda: u32.mouse_event(up, 0, 0, 0, 0)


def wait_log(path_fn, pattern, timeout, g_list):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in g_list: g.check()
        m = re.search(pattern, path_fn())
        if m: return m
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def main():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("PLAYERS_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    crash_new = []

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_WEAPON"] = "22"  # both instances inherit it: the pistol (type 22) is given once a copy exists
    t_start = time.time()
    logs, mark = {}, 0
    fatal = None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, log=lambda s: print(s, flush=True)) as p:
            host, partner = p.host, p.partner
            before_crash = game.crashes()  # inside the game lock: any new dump is this run's
            L = lambda: p.logs()
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, [host, partner])
                wait_log(lambda: L()["host"], r"handshake complete", 60, [host, partner])
                m = wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, [host, partner])
                time.sleep(3)
                # --- host: arm, walk, turn, aim + fire
                host.focus(); time.sleep(1)
                time.sleep(2)
                hold(host, VK_W, 4.0); hold(host, VK_D, 2.0); hold(host, VK_W, 3.0); time.sleep(2.5)
                rmb = mouse(0x8, 0x10); time.sleep(1.5)
                for _ in range(8):
                    host.click(1, hold=0.06); time.sleep(0.45)
                time.sleep(1.0); rmb(); time.sleep(3)
                host.check(); partner.check()
                mark = len(L()["partner"])
                # --- reverse: the partner walks, the host watches
                partner.focus(); time.sleep(1)
                hold(partner, VK_W, 3.5); time.sleep(3)
                host.check(); partner.check()
            finally:
                crash_new = game.crashes_since(before_crash)
                logs = L()  # kept also when the run dies (the pair removes the log dir on exit)
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
        h_me, h_peer = parse(logs["host"])
        p_text = logs["partner"]
        p_me, p_peer = parse(p_text[:mark])
        reload_at = p_text[:mark].rfind("Game started (player ready)")  # the session slice reloads the host's world: the partner's CJ is put anew there
        p_me_seg, _ = parse(p_text[reload_at:mark])
        p_me_all, _ = parse(p_text)
        h_me_before, _ = parse(logs["host"])
        sp = SPAWN.search(p_text)
        chk(bool(sp) and sp[7] == "1" and sp[5] == "1" and sp[6] == "1", "partner: remote ped spawned: in the ped pool, UE actor present, visible",
            sp.group(0) if sp else "no spawn line")
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", p_text + logs["host"])) == 0, "no exception in either coop.log")
        chk("E2E: armed with weapon 22" in logs["host"], "host armed with a pistol (SACOOP_E2E_WEAPON, a script command)")

        # path: the partner's view of the host vs the host's own samples
        hp = [s["p"] for s in h_me]
        walked = sum(d2(hp[i], hp[i + 1]) for i in range(len(hp) - 1)) if len(hp) > 1 else 0
        chk(walked >= 8.0, "host walked at least 8 m", f"{walked:.1f}")
        # the host's own samples are the truth; the partner's samples of its copy must lie on that path
        ps = [s["p"] for s in p_peer]
        errs = [path_dist(q, hp) for q in ps] if hp else [99]
        chk(len(ps) >= 10 and max(errs) <= 3.0, "remote ped stays within 3.0 m of the host's path", f"n={len(ps)} max={max(errs):.2f} mean={sum(errs)/len(errs):.2f}")
        endd = d2(ps[-1], hp[-1]) if ps and hp else 99
        chk(endd <= 3.0, "remote ped ends within 3.0 m of where the host stopped (before the reverse phase)", f"{endd:.2f}")
        moved = sum(d2(ps[i], ps[i + 1]) for i in range(len(ps) - 1)) if len(ps) > 1 else 0
        chk(moved >= 6.0, "remote ped travelled at least 6 m (it walks, not only teleports)", f"{moved:.1f}")

        # facing: the copy's heading vs the host's at the nearest position, and aiming
        fd = []
        for s in p_peer:
            i = min(range(len(h_me)), key=lambda k: d2(h_me[k]["p"], s["p"]))
            fd.append(adiff(s["rot"], h_me[i]["rot"]))
        fd.sort()
        chk(bool(fd) and fd[int(len(fd) * 0.75)] <= 0.6, "remote ped faces the host's way (75th percentile heading error <= 0.6 rad)", f"p75={fd[int(len(fd)*0.75)]:.2f}" if fd else "")
        aim_h = [s for s in h_me if s["wm"] != 0]
        aim_p = [s for s in p_peer if s["weapon"] == 22]
        ad = [adiff(s["aim"], aim_h[-1]["aim"]) for s in aim_p[-4:]] if aim_h and aim_p else [9]
        chk(bool(aim_h) and max(ad) <= 0.6, "remote ped aims the host's way while it aims (heading error <= 0.6 rad)", f"aim samples host={len(aim_h)} err={max(ad):.2f}")

        # fire: rounds the host fired vs rounds its copy fired here
        hclips = [s["clip"] for s in h_me if s["weapon"] == 22]
        hfired = sum(max(0, hclips[i] - hclips[i + 1]) for i in range(len(hclips) - 1)) if hclips else 0
        pshots = max([s["shots"] for s in p_peer], default=0)
        chk(hfired >= 3, "host fired at least 3 rounds", f"{hfired}")
        chk(pshots >= 3 and pshots >= hfired // 2, "remote ped fired here (>= 3 rounds and >= half of the host's)", f"host {hfired} partner {pshots}")
        chk(any(s["weapon"] == 22 for s in p_peer), "remote ped holds the host's weapon (type 22)")

        # the partner's own CJ and camera stay put while the copy walks, aims and fires (after the last world load)
        seg = p_me_seg[2:]
        if len(seg) >= 20:
            base = seg[0]
            drift = max(d3(s["p"], base["p"]) for s in seg)
            cam = max(adiff(math.atan2(-s["cam"][0], s["cam"][1]), math.atan2(-base["cam"][0], base["cam"][1])) for s in seg)
            chk(drift <= 0.5, "partner's own CJ did not move (<= 0.5 m) while the copy walked, aimed and fired", f"{drift:.2f} over {len(seg)} samples")
            chk(cam <= 0.05, "partner's own camera did not turn (<= 0.05 rad)", f"{cam:.3f}")
        else:
            chk(False, "partner's own CJ and camera stayed put", f"only {len(seg)} samples after the last world load")

        # reverse: the host sees the partner walk
        hs, _ = parse(logs["host"])
        _, h_peer = parse(logs["host"])
        hq = [s["p"] for s in h_peer]
        rev = max((d2(q, hq[0]) for q in hq), default=0) if hq else 0
        chk(len(hq) >= 5 and rev >= 3.0, "reverse: the host's copy of the partner walked at least 3 m", f"n={len(hq)} {rev:.1f}")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl) and os.path.getmtime(cl) > t_start: shutil.copy2(cl, os.path.join(HERE, "out", "players_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    left = [f for f in os.listdir(game.GAME) if f.endswith(".e2ebak")]  # game.install puts back what it replaced
    chk(not left, "game dir restored (no e2ebak left, coop.asi removed by install's cleanup)", str(left[:8]))
    chk(not crash_new, "no crash dump", str(crash_new))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"players_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
