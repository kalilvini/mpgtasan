r"""Two SanAndreas.exe instances (host + partner) on one PC, each with its own coop config/log, against one local server.

    with dual.pair(files={"coop.asi": asi_path}) as p:   # files: game.install() mapping (both instances share the game dir)
        p.host, p.partner                                 # game.Game; both at gameplay, partner focused last
        p.cfg_dir                                         # temp dir with host.ini / partner.ini (+ their .log files)
        p.focus(p.host)                                   # the unfocused instance is throttled by UE, not paused
        p.logs()                                          # {"server": ..., "host": ..., "partner": ...}
SACOOP_CONFIG=<abs ini> selects the config (src/client/shared/config/Config.cpp); the client log is <ini minus .ini>.log.
Run as a script for the feasibility self-test -> out/dual_selftest.txt (needs the game lock; ~5 min).
"""
import contextlib, os, shutil, struct, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game, gamelock, server  # noqa: E402

HOURS_RVA, MINUTES_RVA = 0x521270B, 0x521270F  # CClock (SkyGfxDE/test/e2e_sky.py)


class Pair:
    def __init__(self, srv, cfg_dir, host, partner):
        self.server, self.cfg_dir, self.host, self.partner = srv, cfg_dir, host, partner

    def focus(self, g): return g.focus()

    def logs(self):
        rd = lambda p: open(p, encoding="utf-8", errors="replace").read() if os.path.exists(p) else ""
        return {"server": self.server.log() if self.server else "", "host": rd(os.path.join(self.cfg_dir, "host.log")),
                "partner": rd(os.path.join(self.cfg_dir, "partner.log"))}


def write_cfg(path, name, mode, port):
    open(path, "w", encoding="utf-8").write(
        f"[player]\nname = {name}\nlanguage = en\n[connect]\nmode = {mode}\nhost = 127.0.0.1\nport = {port}\nauto_connect = 1\n"
        "[debug]\nverbose_log = 1\n")


@contextlib.contextmanager
def pair(files=None, port=7793, boot_timeout=400, log=print, own_server=True, before_partner=None, owner="Harness"):
    """Takes the game lock, installs `files`, starts the server, boots both instances to gameplay. Always cleans up.
    own_server=False: no harness server; the host (mode=host) starts its own through the mod (put coop/coop-server.exe in
    `files`). before_partner(host, cfg_dir) runs when the host is at gameplay, before the partner boots."""
    cfg_dir = tempfile.mkdtemp(prefix="sacoop_dual_")
    write_cfg(os.path.join(cfg_dir, "host.ini"), "Host", "host", port)
    write_cfg(os.path.join(cfg_dir, "partner.ini"), "Partner", "join", port)
    srv = server.Server(port) if own_server else None
    host = partner = None
    with gamelock.hold(owner), game.install(files or {}):
        try:
            if srv: srv.start().wait_log(rf"запущен на порту {port}")
            host = game.launch(env={"SACOOP_CONFIG": os.path.join(cfg_dir, "host.ini")})
            log("host pid %d" % host.pid); game.to_gameplay(host, boot_timeout, log=lambda s: log("host " + s))
            if before_partner: before_partner(host, cfg_dir)
            partner = game.launch(env={"SACOOP_CONFIG": os.path.join(cfg_dir, "partner.ini")})
            log("partner pid %d" % partner.pid); game.to_gameplay(partner, boot_timeout, log=lambda s: log("partner " + s))
            yield Pair(srv, cfg_dir, host, partner)
        finally:
            for g in (host, partner):
                if g: g.kill()
            if srv: srv.close()
            shutil.rmtree(cfg_dir, ignore_errors=True)


def clock(g):
    b = game.module_base(g.pid)
    m = game.read_mem(g.pid, b + HOURS_RVA, 1), game.read_mem(g.pid, b + MINUTES_RVA, 1)
    return (m[0][0], m[1][0]) if all(m) else None


def main():
    res, steps = [], []
    log = lambda s: (steps.append(s), print(s, flush=True))
    before_tree, before_crash = game.tree_snapshot(), game.crashes()
    try:
        with pair(log=log) as p:
            res.append("host reached gameplay: yes")
            res.append("partner reached gameplay: yes")
            res.append(f"two SanAndreas.exe at once: {'yes' if len(game.pids()) == 2 else 'NO'} (distinct pids {p.host.pid != p.partner.pid})")
            # the instance that lost focus: does its game clock still advance?
            p.focus(p.host); a0 = clock(p.partner); time.sleep(12); a1 = clock(p.partner)
            res.append(f"unfocused partner game clock advances: {'yes' if a0 != a1 else 'NO'}")
            p.focus(p.partner); b0 = clock(p.host); time.sleep(12); b1 = clock(p.host)
            res.append(f"unfocused host game clock advances: {'yes' if b0 != b1 else 'NO'}")
            p.partner.screenshot(os.path.join(os.path.dirname(os.path.abspath(__file__)), "out", "dual_partner.png"))
    except Exception as e:
        res.append(f"FAIL: {type(e).__name__}: {e}")
    time.sleep(3)
    diff = game.tree_diff(before_tree, game.tree_snapshot())
    res.append(f"game dir unchanged: {'yes' if not diff else 'NO ' + ','.join(diff)}")
    res.append(f"crash dumps: {'none' if not game.crashes_since(before_crash) else game.crashes_since(before_crash)}")
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")
    os.makedirs(out, exist_ok=True)
    open(os.path.join(out, "dual_selftest.log"), "w", encoding="utf-8").write("\n".join(steps) + "\n")
    open(os.path.join(out, "dual_selftest.txt"), "w", encoding="utf-8").write("\n".join(res) + "\n")
    print("\n".join(res))


if __name__ == "__main__":
    main()
