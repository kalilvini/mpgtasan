r"""E2E peds + population: the server's host creates a ped by script (SACOOP_E2E_PED), sends it walking and kills it; the
other game must show a mirror at the same place, following it, and dead when the host's dies. The partner (not the host)
stands near the host: its own random population generation must be handed to the host (1.0 rule, features/population).
Dual instance, both plain clients of one local server (the first to join is the server's host: the one whose log says
"E2E: host spawned ped"). -> out/peds.txt (PASS/FAIL lines), out/peds.log (details), out/peds_*.coop.log.
"""
import math, os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

OUT = os.path.join(HERE, "out", "peds.txt")
LOG = os.path.join(HERE, "out", "peds.log")
ASI = os.environ.get("PEDS_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7798
MODEL = 7
N = r"(-?\d+(?:\.\d+)?)"
LINE = re.compile(rf"PEDS (owned|mirror) id=(\w+) model=(\d+) pos={N},{N},{N} state={N},{N},{N} health={N} dead=(\d)")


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


def wait_log(get, pattern, timeout, gs):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in gs: g.check()
        m = re.search(pattern, get())
        if m: return m
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def samples(text, kind):
    return [dict(id=m[2], p=(float(m[4]), float(m[5]), float(m[6])), st=(float(m[7]), float(m[8]), float(m[9])), hp=float(m[10]), dead=m[11] == "1")
            for m in LINE.finditer(text) if m[1] == kind and int(m[3]) == MODEL]


def main():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("PEDS_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_PED"] = str(MODEL)  # both inherit it; only the server's host acts on it
    logs, fatal, spawner = {}, None, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="Peds", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E: host spawned ped", 60, gs)
                spawner = p.host if "E2E: host spawned ped" in L()["host"] else p.partner
                wait_log(lg, r"E2E: ped killed", 60, gs)
                time.sleep(6)  # the death reaches the mirror and its corpse stays
                for g in gs: g.check()
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
        sname = "host" if spawner is p.host else "partner"
        oname = "partner" if sname == "host" else "host"
        stext, otext = logs[sname], logs[oname]
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", logs["host"] + logs["partner"])) == 0, "no exception in either coop.log")
        own = samples(stext, "owned")
        chk(len(own) >= 8, "host: its script ped is sampled", f"{len(own)}")
        mir = samples(otext, "mirror")
        chk(len(mir) >= 8, "partner: a mirror of it appears (created from the announcement)", f"{len(mir)}")
        chk(not samples(stext, "mirror"), "host: no mirror of its own ped")
        if own and mir:
            alive = [s for s in own if not s["dead"]]
            path = [s["p"] for s in alive] or [own[0]["p"]]
            chk(d2(mir[0]["p"], own[0]["p"]) <= 3.0, "partner: the mirror appears where the ped was created", f"{d2(mir[0]['p'], own[0]['p']):.2f} m")
            moved = sum(d2(path[i], path[i + 1]) for i in range(len(path) - 1))
            chk(moved >= 6.0, "host: the ped walked at least 6 m", f"{moved:.1f}")
            live_m = [s for s in mir if not s["dead"]]
            errs = [path_dist(s["p"], path) for s in live_m]
            chk(bool(errs) and max(errs) <= 4.0, "partner: the mirror stays within 4 m of the ped's path", f"max={max(errs):.2f} mean={sum(errs)/len(errs):.2f}" if errs else "no live samples")
            mm = sum(d2(live_m[i]["p"], live_m[i + 1]["p"]) for i in range(len(live_m) - 1)) if len(live_m) > 1 else 0
            chk(mm >= 4.0, "partner: the mirror follows it (travelled at least 4 m)", f"{mm:.1f}")
            chk(own[-1]["dead"] and own[-1]["hp"] <= 0.0, "host: the ped is dead after the kill", f"hp={own[-1]['hp']}")
            chk(mir[-1]["dead"], "partner: the mirror is dead too", f"hp={mir[-1]['hp']}")
            chk(d2(mir[-1]["p"], own[-1]["p"]) <= 5.0, "partner: the corpse lies where the ped died", f"{d2(mir[-1]['p'], own[-1]['p']):.2f} m")
        else:
            chk(False, "partner: the mirror follows the ped", "no samples")
        # population: the partner stands near the host (same start), so its own generation is handed to the host
        chk("Population generation handed to the host" in otext, "partner: own population generation handed to the host (1.0 rule)")
        blocked = sum(int(m[1]) for m in re.finditer(r"POPULATION suppressed=1 blocked=(\d+)", otext))
        chk(blocked > 0, "partner: the ped generator was asked and refused while the host's population covers both", f"blocked={blocked}")
        chk("Population generation handed to the host" not in stext, "host: keeps its own population generation")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "peds_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"peds_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
