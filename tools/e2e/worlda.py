r"""E2E WorldA: time/weather, waypoint, pickups, zones, cheats, entrances, property, garage car hand-over, spray tags in ONE dual run.
SACOOP_E2E_WORLDA=1 (the modules' E2e hooks: World.cpp, Waypoint.cpp, Pickups.cpp, Zones.cpp, Cheats.cpp, Entrances.cpp,
Garages.cpp) makes the server's host set 03:30 + weather 8, place a map target blip, take a once-only pickup both games made,
set zone 3's gang density, type a flag cheat and flip an entrance flag; every game prints "E2E <what>: ..." lines, the other
game must show the same. Dual instance, both plain clients of one local server (the first to join is the server's host: the
one whose log says "E2E world: host set"). -> out/worlda.txt (PASS/FAIL lines), out/worlda.log (details), out/worlda_*.coop.log.
"""
import os, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402

OUT = os.path.join(HERE, "out", "worlda.txt")
LOG = os.path.join(HERE, "out", "worlda.log")
ASI = os.environ.get("WORLDA_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7801


def wait_log(get, pattern, timeout, gs):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in gs: g.check()
        m = re.search(pattern, get())
        if m: return m
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def last(text, pattern):
    m = re.findall(pattern, text)
    return m[-1] if m else None


def main():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("WORLDA_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_WORLDA"] = "1"  # both inherit it; only the server's host acts
    logs, fatal = {}, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="WorldA", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                wait_log(lg, r"E2E world: host set", 120, gs)
                wait_log(lg, r"E2E pickup: host moved onto the pickup", 120, gs)
                for pat in (r"E2E property: host buying", r"E2E tag: host paints", r"E2E garage hand-over: partner asks"):
                    wait_log(lg, pat, 150, gs)
                time.sleep(12)  # every change reaches the other game
                for g in gs: g.check()
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
        both = logs["host"] + "\n" + logs["partner"]
        hname = "host" if "E2E world: host set" in logs["host"] else "partner"  # the server's host is whichever joined first
        oname = "partner" if hname == "host" else "host"
        h, o = logs[hname], logs[oname]
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", both)) == 0, "no exception in either coop.log")
        bad = re.findall(r"[^\n]*(?:World|Zones|Cheats|Entrances|Pickups|Waypoints|Garages|Property): [^\n]*(?:unresolved|are off|is off)[^\n]*", both)
        chk(not bad, "every WorldA address row resolved in both games", str(bad[:4]))
        for what in ("CPickup::Update", "CPickups::PictureTaken", "CPickups::GenerateNewOne"):
            chk(f"Hooked {what} @" in h and f"Hooked {what} @" in o, f"hook installed in both games: {what}")

        # time and weather: the host sets 03:30 and weather 8, the partner must follow
        pw = re.search(r"E2E world: \w+ clock (\d\d):(\d\d) weather old 8 new 8 forced 8", o)  # its first line with the host's weather
        chk(pw is not None and pw[1] == "03" and int(pw[2]) >= 25, "time/weather: the other game follows the host's 03:30 and weather 8", str(pw.groups() if pw else None))

        # waypoint
        chk(re.search(r"E2E waypoint: \w+ placed a target blip, handle [1-9]", h) is not None, "waypoint: the host's target blip exists")
        chk(re.search(r"E2E waypoint: \w+ own 1 \(2400, -1650\)", h) is not None, "waypoint: the host sees its target blip as its waypoint")
        chk(re.search(r"Waypoint of player \d+: set 2400, -1650", o) is not None, "waypoint: the other game is told")
        chk(re.search(r"E2E waypoint: \w+ own 0 \(0, 0\) remote 1 shown 1", o) is not None,
            "waypoint: a blip of the host's waypoint shows on the other game's radar")

        # pickup
        chk(re.search(r"E2E pickup: created handle [1-9]", h) and re.search(r"E2E pickup: created handle [1-9]", o), "pickup: both games made the same pickup")
        chk(re.search(r"E2E pickup: \w+ type 8 model 1212", o) is not None, "pickup: the other game's copy exists before the host takes it")
        chk(re.search(r"E2E pickup: \w+ type 0 model", h) is not None, "pickup: the host took it (type 0)")
        chk(re.search(r"Pickup \d+ \(model 1212\) taken by player", o) is not None and last(o, r"E2E pickup: \w+ type (\d+)") == "0",
            "pickup: it is gone in the other game too", str(last(o, r"E2E pickup: \w+ type (\d+)")))

        # zones
        chk(re.search(r"E2E zone: \w+ zone 3 density 77", h) is not None, "zone: the host changed a gang density")
        chk(last(o, r"E2E zone: \w+ zone 3 density (\d+)") == "77", "zone: the other game's territory follows", str(last(o, r"E2E zone: \w+ zone 3 density (\d+)")))

        # cheats
        chk(re.search(r"E2E cheat: \w+ flag27 1", h) is not None, "cheat: the host's cheat flag is on")
        # (a later world reload from the host, e.g. after its mission flag toggled, resets the flag: look for it after applying)
        chk(re.search(r"Cheat 27 from player \d+ applied", o) is not None and re.search(r"E2E cheat: \w+ flag27 1", o) is not None,
            "cheat: the other game applied the host's cheat", str(last(o, r"E2E cheat: \w+ flag27 (\d+)")))

        # entrances
        fl = re.search(r"E2E enex: host flipped slot (\d+) (\S*) flags ([0-9A-F]{4}) -> ([0-9A-F]{4})", h)
        oe = re.findall(r"E2E enex: \w+ slot (\d+) (\S*) flags ([0-9A-F]{4})", o)
        chk(fl is not None and bool(oe) and oe[-1][:2] == fl.groups()[:2] and oe[-1][2] == fl[4] and fl[3] != fl[4],
            "entrances: the host's changed entrance flags arrive in the other game", f"host {fl.groups() if fl else None} other {oe[-1:]}")

        # garages: the table layout (real garages, shops and hideouts found at +0x50)
        m = re.search(r"E2E garage: \w+ (\d+) garages, (\d+) shops, (\d+) hideouts", h)
        chk(m is not None and int(m[1]) >= 10 and int(m[2]) >= 3 and int(m[3]) >= 5, "garages: the DE garage table holds real shops and hideouts",
            str(m.groups() if m else None))

        # property: the host buys a free house the way the buying threads do; the other game must show it bought
        pb = re.search(r"E2E property: host buying (\d+), before: bought 0 pickup alive blip (\d+)", h)
        k = pb[1] if pb else "?"
        chk(pb is not None, "property: the host buys a free house (flag 0, for-sale pickup alive)", str(pb.groups() if pb else None))
        chk(re.search(rf"Property {k} bought here", h) is not None, "property: the host's BUYPRO1 purchase is reported")
        chk(re.search(rf"Property {k} bought by player \d+: applied", o) is not None, "property: the other game applied the purchase")
        for who, log in (("host", h), ("other", o)):
            ps = re.findall(rf"E2E property: \w+ k {k} bought (\d) pickup (\w+) blip (\d+)", log)
            chk(bool(ps) and ps[-1][:2] == ("1", "gone") and ps[-1][2] != "0", f"property: {who} has the house bought, its for-sale pickup gone and a blip", str(ps[-1:]))

        # garages: a car in the host's safe house store comes out in the partner's game and leaves the store
        gk = re.search(r"E2E garage hand-over: host keeps model 411 in garage (\S+) house slot (\d)", h)
        chk(gk is not None, "garage hand-over: the host's safe house garage keeps a car", str(gk.groups() if gk else None))
        chk(re.search(r"Garage \S+ opened for player \d+: its 1 car\(s\) go out there", h) is not None, "garage hand-over: the host hands the car over")
        chk(re.search(r"Garage \S+: 1 car\(s\) of the host's store out here, 0 back", o) is not None, "garage hand-over: the other game restored it")
        gc = re.findall(r"E2E garage hand-over: \w+ has (\d+) car\(s\) of model 411, (\d+) in the store", o)
        chk(bool(gc) and int(gc[-1][0]) >= 1, "garage hand-over: the other game has the car", str(gc[-1:]))
        gh = re.findall(r"E2E garage hand-over: \w+ has (\d+) car\(s\) of model 411, (\d+) in the store", h)
        chk(bool(gh) and gh[-1][1] == "0", "garage hand-over: the host's store is empty again", str(gh[-1:]))

        # spray tags: the host paints the nearest tag, the other game's tag has the alpha too
        tg = re.search(r"E2E tag: host paints tag (\d+) at [-\d.]+ [-\d.]+ [-\d.]+ \([\d.]+ m away\), alpha (\d+) -> 255", h)
        chk(tg is not None, "tag: the host paints a tag", str(tg.groups() if tg else None))
        chk(re.search(r"Tag \d+ painted here \(alpha 255\)", h) is not None, "tag: the host's painting is sent")
        # (the count is read when the tag was painted: the host's next world snapshot may predate the painting and reload the partner)
        th, to = last(h, r"E2E tag: host tagged (\d+)"), last(o, r"Tag \d+ painted by player \d+ \(alpha \d+ -> 255\), tagged (\d+)")
        chk(to is not None, "tag: the other game's tag got alpha 255")
        chk(th is not None and th == to and int(th) >= 1, "tag: both games count the same sprayed tags", f"host {th} other {to}")

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "worlda_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"worlda_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
