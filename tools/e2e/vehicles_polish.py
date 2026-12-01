r"""E2E vehicle polish: the host (SACOOP_E2E_POLISH=1, see Vehicles::PolishTest) spawns a Blista (door/light/panel damage,
a honk, mended again after 14 s), a Rhino (turret), a Dodo (gear up), a tow truck with an Admiral hooked to it and a bike
(burst tyre); both games log those vehicles' state once a second ("POLISH own|mirror ..."): the partner's copies must match.
Dual instance, both plain clients of one local server. -> out/vehicles_polish.txt (PASS/FAIL), out/vehicles_polish.log,
out/vehicles_polish_*.coop.log.
"""
import os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

OUT = os.path.join(HERE, "out", "vehicles_polish.txt")
LOG = os.path.join(HERE, "out", "vehicles_polish.log")
ASI = os.environ.get("VEHICLES_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7798
N = r"(-?\d+(?:\.\d+)?)"
LINE = re.compile(rf"POLISH (own|mirror) model=(\d+) dmg=(\w{{40}}) tyres=(\d+),(\d+) counter=(\d+) audio=(\d+) "
                  rf"turret={N},{N} gear={N},(\d+) tower=(\d) light=(\d),{N},{N} hyd=(\d),(-?\d+),{N}")
ZERO = "0" * 40


def parse(text, kind, model):
    return [dict(dmg=m[3], tyres=(int(m[4]), int(m[5])), counter=int(m[6]), audio=int(m[7]), turret=(float(m[8]), float(m[9])),
                 gear=float(m[10]), gstate=int(m[11]), tower=m[12] == "1", light=(int(m[13]), float(m[14]), float(m[15])),
                 hyd=(m[16] == "1", int(m[17]), float(m[18])))
            for m in LINE.finditer(text) if m[1] == kind and int(m[2]) == model]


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

    def write_cfg(path, name, mode, port):
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_POLISH"] = "1"  # both inherit it; only the server's host spawns
    logs, driver = {}, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="VehiclePolish", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E polish: host mended the car", 90, gs)
                time.sleep(6)  # the mended state reaches the partner and is logged
                for g in gs: g.check()
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        chk(False, "run completed without a fatal dialog, crash or timeout", f"{type(e).__name__}: {e}")
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", logs["host"] + logs["partner"])) == 0, "no exception in either coop.log")
        hname = "host" if "E2E polish: host spawned" in logs["host"] else "partner"
        oname = "partner" if hname == "host" else "host"
        ht, ot = logs[hname], logs[oname]
        h = parse(ht, "own", 496)
        m = parse(ot, "mirror", 496)
        chk(bool(h) and bool(m), "car sampled on both sides", f"{len(h)}/{len(m)}")
        damaged = [s["dmg"] for s in h if s["dmg"][10:12] == "03"]
        chk(bool(damaged), "host: the car has a missing door, a broken light, a bashed panel", f"{set(s['dmg'] for s in h)}")
        chk(bool(damaged) and any(s["dmg"] == damaged[0] for s in m), "partner: damaged car's doors/panels/lights match the host's",
            f"want {damaged[:1]} got {sorted(set(s['dmg'] for s in m))[:4]}")
        # the host's own damage (door 0, a light, a panel) is gone; a neighbour's bump may add other damage, which must match
        fixed = bool(h) and h[-1]["dmg"][10:12] == "00" and h[-1]["dmg"][24:26] == "00" and h[-1]["dmg"][32:] == "0" * 8
        chk(fixed and any(s["dmg"] == h[-1]["dmg"] for s in m[-4:]), "Fix: the damage is repaired on the host and the partner's copy matches", f"{h[-1:]} {m[-2:]}")
        chk(any(s["audio"] for s in m), "horn: partner's vehicle audio sounds the horn (host's horn counter is up)", f"{[s['audio'] for s in m][-6:]} host {[s['counter'] for s in h][-3:]}")
        t = parse(ot, "mirror", 432)
        chk(any(abs(s["turret"][0] - 1.2) < 0.05 and abs(s["turret"][1] - 0.4) < 0.05 for s in t), "turret: partner's Rhino has the host's turret angles", f"{t[-2:]}")
        g = parse(ot, "mirror", 593)
        chk(any(abs(s["gear"] - 1.0) < 0.01 and s["gstate"] == 1 for s in g), "gear: partner's Dodo has its landing gear up", f"{g[-2:]}")
        tw = parse(ot, "mirror", 445)
        chk("E2E polish: tow link 1" in ht, "tow: host hooked the Admiral to the tow truck")
        chk(any(s["tower"] for s in tw), "tow: partner's Admiral is hooked to its tow truck", f"{tw[-2:]}")
        b = parse(ot, "mirror", 463)
        chk(any(s["tyres"][0] == 1 for s in b), "bike: partner's bike has the burst tyre", f"{b[-2:]}")
        chk(bool(b) and b[-1]["tyres"] == (0, 0), "bike: tyre mended on the partner", f"{b[-1:]}")
        hl = parse(ot, "mirror", 487)
        chk(any(s["light"][0] == 1 and abs(s["light"][2] - 100.0) < 1.0 for s in hl), "searchlight: partner's heli has the host's searchlight on and its target (power is the game's own, rewritten each frame)", f"{hl[-2:]}")
        lo = parse(ot, "mirror", 567)
        chk(any(s["hyd"][0] for s in lo), "hydraulics: partner's lowrider has the hydraulic part installed", f"{lo[-2:]}")
        chk(any(s["hyd"][0] and s["hyd"][1] >= 0 and s["hyd"][2] > 0.5 for s in lo), "hydraulics: a stick pushed forward lifts the partner's wheels (special slot, wheel height)", f"{[s['hyd'] for s in lo][-4:]}")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "vehicles_polish_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    # the snapshot at the top is taken before dual.pair holds the game lock: another agent's install present then and gone
    # now ('-' entries) is not ours; what this run leaves behind ('+') is
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I) and not d.startswith("-")]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"vehicles_polish_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
