r"""E2E self-test of the harness: server start/stop, one unattended boot to gameplay, screenshot, clean kill, game dir
unchanged, no crash dump. Writes tools/e2e/out/harness_selftest.txt (deterministic; full timestamped step log goes to
harness_selftest.log next to it). Usage: py -3.12 tools/e2e/harness_selftest.py   (~2.5 min, takes the game lock, hands off)"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game, gamelock, server  # noqa: E402
from PIL import ImageStat  # noqa: E402

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")
os.makedirs(OUT, exist_ok=True)


def main():
    res, steps = [], []
    log = lambda s: (steps.append(s), print(s, flush=True))

    with server.Server(7792) as s:
        s.wait_log(r"запущен на порту 7792")
        res.append(f"server started: yes (port 7792, internet=0, exe alive={s.alive()})")
    res.append(f"server stopped: {'yes' if not s.alive() else 'NO'}")

    with gamelock.hold("Harness"):
        before_tree, before_crash = game.tree_snapshot(), game.crashes()
        g = game.launch()
        try:
            pos = game.to_gameplay(g, 400, log=log)
            res.append("gameplay reached: yes (CWorld::Players[0] live and stable 5 s)")
            img = g.screenshot(os.path.join(OUT, "harness_selftest.png"))
            lum = sum(ImageStat.Stat(img.convert("L")).mean)
            res.append(f"screenshot: {'ok' if lum > 20 else 'BLACK'} ({img.width}x{img.height}, game window only)")
        except Exception as e:
            res.append(f"FAIL: {type(e).__name__}: {e}")
        res.append(f"kill: {'clean' if g.kill() else 'NOT KILLED'}")
        time.sleep(3)
        diff = game.tree_diff(before_tree, game.tree_snapshot())
        res.append(f"game dir unchanged: {'yes' if not diff else 'NO ' + ','.join(diff)}")
        res.append(f"crash dumps: {'none' if not game.crashes_since(before_crash) else game.crashes_since(before_crash)}")

    open(os.path.join(OUT, "harness_selftest.log"), "w", encoding="utf-8").write("\n".join(steps) + "\n")
    open(os.path.join(OUT, "harness_selftest.txt"), "w", encoding="utf-8").write("\n".join(res) + "\n")
    print("\n".join(res))
    sys.exit(1 if any(b in r for r in res for b in ("FAIL", "NOT KILLED", "BLACK", ": NO", "dumps: [")) else 0)


if __name__ == "__main__":
    main()
