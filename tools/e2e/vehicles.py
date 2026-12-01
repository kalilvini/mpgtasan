r"""E2E vehicles: one player spawns a car (SACOOP_E2E_VEHICLE, a script command in the mod), sits in it and drives; the
other game must show the car where the driver has it, with the driver's ped in the seat. Dual instance, both plain
clients of one local server (the first to join is the server's host: the one whose log says "E2E: host spawned vehicle"
drives). -> out/vehicles.txt (PASS/FAIL lines), out/vehicles.log (details), out/vehicles_*.coop.log.
"""
import math, os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

OUT = os.path.join(HERE, "out", "vehicles.txt")
LOG = os.path.join(HERE, "out", "vehicles.log")
ASI = os.environ.get("VEHICLES_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7797
MODEL = 496  # Blista Compact
VK_W, VK_D = 0x57, 0x44
u32 = game.u32
N = r"(-?\d+(?:\.\d+)?)"
ME = re.compile(rf"VEHICLES me veh=(\w+) model=(\d+) pos={N},{N},{N} speed={N} driver=(\d)")
MIRROR = re.compile(rf"VEHICLES mirror veh=(\w+) model=(\d+) pos={N},{N},{N} state={N},{N},{N} driver_remote=(\d)")


def d2(a, b): return math.hypot(a[0] - b[0], a[1] - b[1])


def path_dist(p, path):
    best = 1e9
    for i in range(len(path)):
        a, b = path[i], path[min(i + 1, len(path) - 1)]
        vx, vy = b[0] - a[0], b[1] - a[1]
        l2 = vx * vx + vy * vy
        t = 0 if l2 == 0 else max(0, min(1, ((p[0] - a[0]) * vx + (p[1] - a[1]) * vy) / l2))
        best = min(best, math.hypot(p[0] - (a[0] + t * vx), p[1] - (a[1] + t * vy)))
    return best


def hold(vk, secs):
    sc = u32.MapVirtualKeyW(vk, 0)
    u32.keybd_event(vk, sc, 0, 0); time.sleep(secs); u32.keybd_event(vk, sc, 2, 0)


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
    if not os.environ.get("VEHICLES_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_VEHICLE"] = str(MODEL)  # both inherit it; only the server's host acts on it
    logs, fatal, driver = {}, None, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="Vehicles", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E: host spawned vehicle", 60, gs)
                driver, other = (p.host, "host") if "E2E: host spawned vehicle" in L()["host"] else (p.partner, "partner")
                time.sleep(3)
                driver.focus(); time.sleep(1)
                hold(VK_W, 4.0); hold(VK_D, 1.0); hold(VK_W, 3.0); time.sleep(3)  # drives away, turns, brakes by itself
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
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", logs["host"] + logs["partner"])) == 0, "no exception in either coop.log")
        me = [dict(id=m[1], model=int(m[2]), p=(float(m[3]), float(m[4]), float(m[5])), speed=float(m[6]), drv=m[7] == "1") for m in ME.finditer(dtext)]
        chk(bool(me) and all(s["model"] == MODEL for s in me) and any(s["drv"] for s in me), "driver: sits in the spawned car as its driver", f"{len(me)} samples")
        path = [s["p"] for s in me]
        moved = sum(d2(path[i], path[i + 1]) for i in range(len(path) - 1)) if len(path) > 1 else 0
        chk(moved >= 8.0, "driver: drove at least 8 m", f"{moved:.1f}")
        chk(re.search(rf"Vehicle \w+ \(model {MODEL}\) is now networked", dtext) is not None, "driver: car announced to the network")
        chk(re.search(rf"Vehicle \w+ \(model {MODEL}\) created for player", otext) is not None, "partner: mirror created from the announcement")
        mir = [dict(p=(float(m[3]), float(m[4]), float(m[5])), drv=m[9] == "1") for m in MIRROR.finditer(otext) if int(m[2]) == MODEL]
        chk(len(mir) >= 8, "partner: mirror sampled", f"{len(mir)}")
        if mir and path:
            errs = [path_dist(s["p"], path) for s in mir]
            chk(max(errs) <= 5.0, "partner: mirror stays within 5 m of the driver's path", f"max={max(errs):.2f} mean={sum(errs)/len(errs):.2f}")
            chk(d2(mir[-1]["p"], path[-1]) <= 5.0, "partner: mirror ends within 5 m of where the driver stopped", f"{d2(mir[-1]['p'], path[-1]):.2f}")
            mm = sum(d2(mir[i]["p"], mir[i + 1]["p"]) for i in range(len(mir) - 1))
            chk(mm >= 6.0, "partner: mirror travelled at least 6 m (it drives, not only appears)", f"{mm:.1f}")
            chk(any(s["drv"] for s in mir[-6:]), "partner: the remote driver's ped sits in the driver's seat", f"{[s['drv'] for s in mir[-6:]]}")
        else:
            chk(False, "partner: mirror follows the driver", "no samples")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "vehicles_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"vehicles_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
