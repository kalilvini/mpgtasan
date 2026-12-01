r"""W3 regression: runs every slice E2E once, in order, against one coop.asi build. -> out/all.txt (one line per script:
PASS/FAIL, its PASS/FAIL counts, seconds). Each script writes its own out/<name>.txt as usual. Args: script names to run a subset.
"""
import os, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPTS = ["foundation", "game_views", "ui_widgets", "players", "players_polish", "vehicles", "vehicles_polish", "session",
           "peds", "missions", "cutscenes", "worlda", "worldb1", "worldb2", "patches"]


def main():
    names = sys.argv[1:] or SCRIPTS
    lines = []
    for n in names:
        t0 = time.time()
        rc = subprocess.run([sys.executable, os.path.join(HERE, n + ".py")]).returncode
        try:
            with open(os.path.join(HERE, "out", n + ".txt"), encoding="utf-8") as f: res = f.read().splitlines()
        except OSError: res = []
        p, f_ = sum(l.startswith("PASS") for l in res), sum(l.startswith("FAIL") for l in res)
        lines.append(f"{'PASS' if rc == 0 and f_ == 0 and p else 'FAIL'} {n}: {p} pass, {f_} fail, rc {rc}, {time.time() - t0:.0f}s")
        print(lines[-1], flush=True)
    with open(os.path.join(HERE, "out", "all.txt"), "w", encoding="utf-8") as f: f.write("\n".join(lines) + "\n")
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
