r"""E2E WorldB1: fire, explosions, projectiles, damage/kills, world objects and props in ONE dual run.
SACOOP_E2E_WORLDB=1 (the modules' E2e hooks: Fire.cpp, Damage.cpp, WorldObjects.cpp, Props.cpp) makes the server's host
 * break the nearest breakable map object and move another one 2 m,
 * hang a briefcase on its player (ATTACH_OBJECT_TO_CHAR's attachment),
 * make a civilian that the partner shoots dead (partner -> owner damage, owner -> killer RegisterKill),
 * light a spot fire beside its player and its player's own fire, put both out, set off an explosion and throw a grenade.
Every game prints "E2E <what>: ..." lines; the other game must show the same. Dual instance, both plain clients of one local
server (the first to join is the server's host: the one whose log says "E2E fire: host spot fire").
-> out/worldb1.txt (PASS/FAIL lines), out/worldb1.log (details), out/worldb1_*.coop.log.
"""
import contextlib, math, os, re, shutil, subprocess, sys, time, types

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game, gamelock  # noqa: E402

OUT = os.path.join(HERE, "out", "worldb1.txt")
LOG = os.path.join(HERE, "out", "worldb1.log")
ASI = os.environ.get("WORLDB1_ASI") or os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
PORT = 7803
N = r"(-?\d+(?:\.\d+)?)"


def wait_log(get, pattern, timeout, gs):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for g in gs: g.check()
        m = re.search(pattern, get())
        if m: return m
        time.sleep(1)
    raise TimeoutError(f"/{pattern}/ never appeared")


def near(a, b, d): return math.dist([float(x) for x in a], [float(x) for x in b]) <= d


def run():
    lines, detail = [], []
    chk = lambda ok, text, info="": (lines.append(f"{'PASS' if ok else 'FAIL'} {text}"), detail.append(f"{'PASS' if ok else 'FAIL'} {text} :: {info}"))
    if not os.environ.get("WORLDB1_ASI"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()

    def write_cfg(path, name, mode, port):  # both instances are plain clients of the local server
        open(path, "w", encoding="utf-8").write(
            f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = join\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n[debug]\nverbose_log = 1\n")
    dual.write_cfg = write_cfg

    os.environ["SACOOP_E2E_WORLDB"] = "1"  # both inherit it; only the server's host acts
    logs, fatal = {}, None
    try:
        with dual.pair(files={"coop.asi": ASI}, port=PORT, owner="WorldB1", log=lambda s: print(s, flush=True)) as p:
            L = lambda: p.logs()
            gs = [p.host, p.partner]
            try:
                wait_log(lambda: L()["partner"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["host"], r"handshake complete", 60, gs)
                wait_log(lambda: L()["partner"], r"Remote player \d+ spawned", 90, gs)
                wait_log(lambda: L()["host"], r"Remote player \d+ spawned", 90, gs)
                lg = lambda: L()["host"] + "\n@@\n" + L()["partner"]
                for pat in (r"E2E wobj: host moved", r"E2E prop: host hung", r"E2E fire: host spot fire", r"E2E fire: host projectile", r"E2E damage: partner shot"):
                    wait_log(lg, pat, 200, gs)
                time.sleep(15)  # every change reaches the other game
                for g in gs: g.check()
            finally:
                logs = L()
    except Exception as e:  # noqa: BLE001
        fatal = f"{type(e).__name__}: {e}"
        chk(False, "run completed without a fatal dialog, crash or timeout", fatal)
    else:
        chk(True, "run completed without a fatal dialog, crash or timeout")
        both = logs["host"] + "\n" + logs["partner"]
        hname = "host" if "E2E fire: host spot fire" in logs["host"] else "partner"  # the server's host is whichever joined first
        oname = "partner" if hname == "host" else "host"
        h, o = logs[hname], logs[oname]
        chk(len(re.findall(r"Exception [0-9A-F]{8} at", both)) == 0, "no exception in either coop.log")
        bad = re.findall(r"[^\n]*(?:Fires|Damage|WorldObjects|Props): [^\n]*(?:unresolved|are off|is off)[^\n]*", both)
        chk(not bad, "every WorldB1 address row resolved in both games", str(bad[:4]))
        for what in ("CExplosion::AddExplosion", "CProjectileInfo::AddProjectile", "CVehicle::FireTruckControl", "CWeapon::GenerateDamageEvent",
                     "CVehicle::InflictDamage", "CPed::KillPedWithCar", "CEventHandler::RegisterKill"):
            chk(f"Hooked {what} @" in h and f"Hooked {what} @" in o, f"hook installed in both games: {what}")

        # fire: a spot fire and the host player's own fire travel; they go out with the owner's
        sf = re.search(rf"E2E fire: host spot fire at {N} {N} {N} \(fire 1\)", h)
        chk(sf is not None, "fire: the host lights a spot fire", str(sf.groups() if sf else None))
        sp = [(int(m[1]), (m[2], m[3], m[4]), int(m[5])) for m in re.finditer(rf"E2E fire: partner copies: spot (\d+) \(at {N} {N} {N}\) entity (\d+)", o)]
        seen = [s for s in sp if s[0] >= 1]
        chk(bool(sf) and bool(seen) and near(seen[0][1], sf.groups(), 0.6), "fire: the other game lights the spot fire at the same place", f"host {sf.groups() if sf else None} other {seen[:1]}")
        ent = [s for s in sp if s[2] >= 1]
        chk(bool(ent), "fire: the other game sets its copy of the host's player on fire", f"{len(ent)} samples")
        chk(re.search(r"E2E fire: host put both fires out", h) is not None, "fire: the host puts its fires out")
        chk(bool(seen) and sp[-1][0] == 0 and sp[-1][2] == 0, "fire: the other game's copies are out too", str(sp[-1:]))

        # explosion and projectile: set off / thrown in the other game at the same place
        ex = re.search(rf"E2E fire: host explosion at {N} {N} {N}", h)
        ox = re.search(rf"Explosion of player \d+ set off \(type 0 at {N} {N} {N},", o)
        chk(ex is not None and ox is not None and near(ex.groups(), ox.groups(), 0.5), "explosion: the host's blast goes off in the other game at the same place",
            f"{ex.groups() if ex else None} / {ox.groups() if ox else None}")
        pj = re.search(rf"E2E fire: host projectile at {N} {N} {N} \(1\)", h)
        op = re.search(rf"Projectile of player \d+ thrown \(weapon 16 at {N} {N} {N},", o)
        chk(pj is not None and op is not None and near(pj.groups(), op.groups(), 3.0), "projectile: the host's grenade is thrown in the other game",
            f"{pj.groups() if pj else None} / {op.groups() if op else None}")

        # damage: the partner's kill of the host's civilian
        chk(re.search(r"E2E damage: host ped \d+ made", h) is not None, "damage: the host makes a civilian")
        chk(re.search(r"E2E damage: partner sees mirror", o) is not None, "damage: the other game mirrors it")
        chk(re.search(r"E2E damage: partner shot mirror [0-9A-F]{4} \(\d\)", o) is not None, "damage: the other player shoots the mirror")
        hit = re.search(r"Player \d+ hit our ped [0-9A-F]{4}: weapon 22, damage 1000, health now (-?\d+)", h)
        chk(hit is not None and int(hit[1]) <= 0, "damage: the hit reaches the owner, which applies it (the civilian dies)", str(hit.groups() if hit else None))
        hp = re.findall(r"E2E damage: host ped health (-?\d+)", h)
        chk(bool(hp) and int(hp[-1]) <= 0, "damage: the owner's civilian is dead", str(hp[-2:]))
        chk(re.search(r"We killed ped [0-9A-F]{4} of player \d+: weapon 22", o) is not None, "damage: the kill is registered in the killer's game (RegisterKill)")

        # world objects: what the host breaks and moves matches in the other game
        wb = re.search(rf"E2E wobj: host broke model (\d+) origin {N} {N} {N} stage (\d)", h)
        chk(wb is not None and int(wb[5]) >= 1, "world objects: the host breaks a map object", str(wb.groups() if wb else None))
        if wb:
            po = [m for m in re.finditer(rf"E2E wobj: partner object model {wb[1]} origin {wb[2]} {wb[3]} {wb[4]} stage (\d) at {N} {N} {N}", o)]
            chk(bool(po) and int(po[-1][1]) >= int(wb[5]), "world objects: the other game's object is broken too", str(po[-1].groups() if po else None))
        wm = re.search(rf"E2E wobj: host moved model (\d+) origin {N} {N} {N} to {N} {N} {N}", h)
        chk(wm is not None, "world objects: the host moves a map object", str(wm.groups() if wm else None))
        if wm:
            pm = [m for m in re.finditer(rf"E2E wobj: partner object model {wm[1]} origin {wm[2]} {wm[3]} {wm[4]} stage \d at {N} {N} {N}", o)]
            chk(bool(pm) and near(pm[-1].groups()[-3:], wm.groups()[-3:], 0.5), "world objects: the other game's object lies where the host moved it",
                f"{pm[-1].groups()[-3:] if pm else None} vs {wm.groups()[-3:]}")

        # props: an object hung on the host's player appears on the other game's copy of it
        hp_ = re.search(rf"E2E prop: host hung model 1210 on its player, offset {N} {N} {N}", h)
        chk(hp_ is not None, "props: the host hangs an object on its player", str(hp_.groups() if hp_ else None))
        pp = re.findall(rf"E2E prop: partner has model 1210 on the other player, offset {N} {N} {N}", o)
        chk(bool(pp) and hp_ is not None and near(pp[-1], hp_.groups(), 0.05), "props: the other game shows it on its copy of the host's player, same offset", str(pp[-1:]))

    cl = os.path.join(coop_dir, "crash.log")
    if os.path.exists(cl): shutil.copy2(cl, os.path.join(HERE, "out", "worldb1_crash.log"))
    if not had_coop_dir: shutil.rmtree(coop_dir, ignore_errors=True)
    time.sleep(3)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r"coop|e2ebak", d, re.I)]
    chk(not diff, "game dir restored", str(diff[:8]))
    cr = game.crashes_since(before_crash)
    chk(not cr, "no crash dump", str(cr))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    open(LOG, "w", encoding="utf-8").write("\n".join(detail) + "\n")
    for k, v in logs.items(): open(os.path.join(HERE, "out", f"worldb1_{k}.coop.log"), "w", encoding="utf-8").write(v)
    print("\n".join(detail))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


def main():
    with gamelock.hold("WorldB1"):  # held to the end: the game dir is compared once nobody else can touch it
        dual.gamelock = types.SimpleNamespace(hold=lambda owner: contextlib.nullcontext())
        run()


if __name__ == "__main__":
    main()
