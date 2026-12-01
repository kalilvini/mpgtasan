r"""E2E players polish: the 1.0 features the first Players port deferred, on DE (crouch, phone, jetpack, driver drive-by, passenger
drive-by, train riding, remote ped type). Dual instance as players.py. The server's host runs a scripted sequence in the mod
(SACOOP_E2E_PLAYERS: Players::E2e, stages by the second since the partner's copy appeared; SACOOP_E2E_WORLDB2 + SACOOP_E2E_TRAINRIDE:
Trains makes a train at Unity Station and the host sits in it); the PARTNER's copy of the host must show each state. Evidence = the
`PLAYERS peer ...` / `PLAYERS me2 ...` lines of both coop.log files (verbose_log). -> out/players_polish.txt (PASS/FAIL), out/players_polish.log.

    py -3.12 tools/e2e/players_polish.py       (game closed; hands off while it runs, ~5 min)
    POLISH_ASI=<coop.asi> skips the build
"""
import math, os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

OUT = os.path.join(HERE, "out", "players_polish.txt")
LOG = os.path.join(HERE, "out", "players_polish.log")
ASI = os.environ.get("POLISH_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7801
N = r"(-?\d+(?:\.\d+)?)"
TS = r"\[(\d\d):(\d\d):(\d\d)\.(\d+)\]"
PEER = re.compile(TS + rf" DBG PLAYERS peer (\d+) pos={N},{N},{N} .* shots=(\d+) .* duck=(\d) phone=(\d) jet=(\d) dby=(\d) veh=(\d) train=(\d) vd={N} type=(\d+)")
ME2 = re.compile(TS + r" DBG PLAYERS me2 duck=(\d) phone=(\d) jet=(\d) dby=(\d) veh=(\d) drv=(\d) train=(\d)(?: status=(-?\d+) calls=(\d+) rcalls=(\d+) can=(\d+) cam=(-?\d+))?")
STAGE = re.compile(TS + r" INF E2E players: stage (\d+)")
SPAWN = re.compile(r"Remote player (\d+) spawned \(ped \S+, handle (-?\d+), type (\d+),")


def sec(m): return int(m[1]) * 3600 + int(m[2]) * 60 + int(m[3]) + float("0." + m[4])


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
    if not os.environ.get("POLISH_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)

    def write_cfg(path, name, mode, port):
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg
    for k, v in {"SACOOP_E2E_WEAPON": "22", "SACOOP_E2E_PLAYERS": "1", "SACOOP_E2E_WORLDB2": "1", "SACOOP_E2E_TRAINRIDE": "75"}.items(): os.environ[k] = v
    t_start = time.time()
    logs, fatal, crash_new = {}, None, []
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="PlayerPolish", log=lambda s: print(s, flush=True)) as p:
            before_crash = game.crashes()
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 120, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 120, gs)
                wait_log(lambda: L()["host"] + L()["partner"], r"E2E train: host rides it", 260, gs)
                time.sleep(25)
                for g in gs: g.check()
            finally:
                crash_new = game.crashes_since(before_crash)
                logs = L()
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"players_polish_{k}.coop.log"), "w", encoding="utf-8").write(v)
    try:
        if fatal: raise SystemError
        chk(True, "run completed without a fatal dialog, crash or timeout")
        both = logs["host"] + logs["partner"]
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", both)) == 0, "no exception in either coop.log")
        # the server's host is the one that ran the stages
        h = "host" if STAGE.search(logs["host"]) else "partner"
        o = "partner" if h == "host" else "host"
        st = {int(m[5]): sec(m) for m in STAGE.finditer(logs[h])}
        me2 = [(sec(m), *map(int, m.groups()[4:11])) for m in ME2.finditer(logs[h])]  # ts, duck, phone, jet, dby, veh, drv, train
        pe = [dict(ts=sec(m), p=(float(m[6]), float(m[7]), float(m[8])), shots=int(m[9]), duck=int(m[10]), phone=int(m[11]), jet=int(m[12]), dby=int(m[13]),
                   veh=int(m[14]), train=int(m[15]), vd=float(m[16]), type=int(m[17])) for m in PEER.finditer(logs[o])]
        chk(len(st) >= 13 and 65 in st, "host ran every E2E stage (crouch, phone, jetpack, driver and passenger drive-by)", f"stages {sorted(st)}")
        chk(len(pe) >= 50, "partner sampled the copy of the host", f"{len(pe)}")

        def win(a, b): return [s for s in pe if st.get(a, 1e12) + 1.5 <= s["ts"] <= st.get(b, 0)]
        def after(a, b): return [s for s in pe if st.get(a, 1e12) + 1.2 <= s["ts"] <= st.get(b, 0)]
        def hwin(a, b): return [s for s in me2 if st.get(a, 1e12) + 1.5 <= s[0] <= st.get(b, 0)]

        # remote ped type
        sp = [int(m[3]) for m in SPAWN.finditer(logs[o])]
        chk(bool(sp) and all(t == 1 for t in sp) and all(s["type"] == 1 for s in pe), "remote ped is PED_TYPE_PLAYER2 (type 1: a player to every DE `type <= 1` test, kept out of PLAYER1-only saves/shadows)", f"spawn {set(sp)} samples {set(s['type'] for s in pe)}")
        # crouch
        chk(any(s[1] for s in hwin(6, 12)), "host crouched (its own state)", str(len(hwin(6, 12))))
        chk(any(s["duck"] for s in win(6, 12)), "partner copy crouches while the host does", f"{sum(s['duck'] for s in win(6, 12))}/{len(win(6, 12))}")
        chk(bool(after(12, 14)) and not any(s["duck"] for s in after(12, 14)[-3:]), "partner copy stands again after the host stands", f"{[s['duck'] for s in after(12, 14)]}")
        # phone
        chk(any(s[2] for s in hwin(14, 20)), "host has the phone out (its own state)", str(len(hwin(14, 20))))
        chk(any(s["phone"] for s in win(14, 20)), "partner copy has the phone out", f"{sum(s['phone'] for s in win(14, 20))}/{len(win(14, 20))}")
        chk(bool(after(20, 22)) and not any(s["phone"] for s in after(20, 22)[-3:]), "partner copy puts the phone away", f"{[s['phone'] for s in after(20, 22)]}")
        # jetpack
        chk(any(s[3] for s in hwin(22, 30)), "host flies a jetpack (its own state)", str(len(hwin(22, 30))))
        chk(any(s["jet"] for s in win(22, 30)), "partner copy has the jetpack", f"{sum(s['jet'] for s in win(22, 30))}/{len(win(22, 30))}")
        chk(bool(after(30, 33)) and not any(s["jet"] for s in after(30, 33)[-3:]), "partner copy drops the jetpack", f"{[s['jet'] for s in after(30, 33)]}")
        # driver drive-by
        w = win(38, 46)
        chk(any(s[6] for s in hwin(38, 46)), "host sits in the car as its driver", str(len(hwin(38, 46))))
        chk(bool(w) and sum(s["veh"] for s in w) >= len(w) // 2, "partner copy sits in the car", f"{sum(s['veh'] for s in w)}/{len(w)}")
        gained = (w[-1]["shots"] - w[0]["shots"]) if w else 0
        chk(gained >= 2, "partner copy fires out of the window (driver drive-by: shots)", f"{gained}")
        # the partner's own camera: same mode all through the replayed driver drive-by
        pm = {int(m[16]) for m in ME2.finditer(logs[o]) if m[16] and st.get(38, 1e12) - 1 <= sec(m) <= st.get(46, 0) + 1}
        chk(len(pm) == 1, "partner's own camera mode is unchanged by the replayed drive-by calls", f"{pm}")
        # passenger drive-by
        w = win(52, 62)
        chk(any(s[4] for s in hwin(52, 62)), "host's passenger drive-by task (1022) is polled", str(len(hwin(52, 62))))
        chk(any(s["dby"] for s in w), "partner copy runs the drive-by task (1022)", f"{sum(s['dby'] for s in w)}/{len(w)}")
        gained = (w[-1]["shots"] - w[0]["shots"]) if w else 0
        chk(gained >= 2, "partner copy fires as a passenger (shots)", f"{gained}")
        chk(not any(s["dby"] for s in after(62, 65)[-2:]) and bool(after(62, 65)), "partner copy's drive-by ends when the host's does", f"{[s['dby'] for s in after(62, 65)]}")
        # train
        tr = [s for s in pe if s["train"]]
        chk("E2E train: host rides it (in vehicle 1)" in logs[h], "host sits in its train", "")
        chk(len(tr) >= 5, "partner copy sits in a train", f"{len(tr)}")
        if tr:
            mv = sum(math.dist(tr[i]["p"], tr[i + 1]["p"]) for i in range(len(tr) - 1))
            chk(mv >= 10.0, "partner copy moves with the train (>= 10 m while inside)", f"{mv:.1f}")
            chk(max(s["vd"] for s in tr) <= 30.0, "partner copy stays inside the carriage (<= 30 m from the engine)", f"{max(s['vd'] for s in tr):.1f}")
        else:
            chk(False, "partner copy moves with the train", "no samples")
    except SystemError: pass
    except Exception as e: chk(False, "analysis ran", repr(e))

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl) and os.path.getmtime(cl) > t_start: shutil.copy2(cl, os.path.join(HERE, "out", "players_polish_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    left = [f for f in os.listdir(game.GAME) if f.endswith(".e2ebak")]
    chk(not left, "game dir restored (no e2ebak left)", str(left[:8]))
    chk(not crash_new, "no crash dump", str(crash_new))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
