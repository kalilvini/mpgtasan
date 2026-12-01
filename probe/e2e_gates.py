r"""E2E: Phase 0/3 gates G1-G4 for the DE port (see probe/SACoopProbe.cpp). Holds the game lock, installs SACoopProbe.asi, launches
DE, gets to gameplay unattended (tools/e2e/game.py to_gameplay), waits for the probe's log (%TEMP%\SACoopProbe.log), screenshots
after G1, kills the game and restores the game dir.
G3A/G4 are hands off (synthetic walk / synthetic camera+aim replayed to ped1). On G3M_BEGIN the harness focuses the game and
holds W for 3 s, then RMB (aim) + LMB (fire) 2.5 s; the probe replays CJ's recorded CPad getter results to ped1 and captures
CJ's own aim-camera state as the G4 template.
Two runs, both with the group-0 snapshot/restore (SACOOP_RESTORE=1); the artifact must reproduce.
Writes probe/e2e_gates.txt (PASS/FAIL per gate + key numbers; deterministic lines only).
Usage: py -3.12 probe/e2e_gates.py   (game closed; build first: probe\build.bat; ~4 min per run; hands off)"""
import os, re, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools", "e2e"))
import game, gamelock  # noqa: E402

LOG = os.path.join(tempfile.gettempdir(), "SACoopProbe.log")
OUT = os.path.join(HERE, "e2e_gates.txt")
SHOT = os.path.join(tempfile.gettempdir(), "e2e_gates_g1.png")


def mirror_input(g):
    """Real input for G3M: W (walk) 3 s, then RMB (aim) + LMB (fire) 2.5 s."""
    g.focus(); g.key(0x57, hold=3.0); time.sleep(0.3)
    u32 = game.u32
    u32.mouse_event(0x8, 0, 0, 0, 0); time.sleep(0.6)   # RMB down
    u32.mouse_event(0x2, 0, 0, 0, 0); time.sleep(2.5)   # LMB down
    u32.mouse_event(0x4, 0, 0, 0, 0); u32.mouse_event(0x10, 0, 0, 0, 0)


def run(restore):
    if os.path.exists(LOG): os.remove(LOG)
    before = game.crashes()
    text, shot, mirrored = "", False, False
    with game.install({"SACoopProbe.asi": os.path.join(HERE, "bin", "SACoopProbe.asi")}):
        g = game.launch(env={"SACOOP_RESTORE": "1" if restore else "0"})
        try:
            game.to_gameplay(g, timeout=400)
            t0 = time.time()
            while time.time() - t0 < 240:
                time.sleep(0.25 if shot else 2)
                g.check()
                text = open(LOG, encoding="utf-8", errors="replace").read() if os.path.exists(LOG) else ""
                if "G1_DONE" in text and not shot:
                    g.focus(); time.sleep(1.5); g.screenshot(SHOT); shot = True
                if "G3M_BEGIN" in text and not mirrored:
                    mirror_input(g); mirrored = True
                if "ALL_DONE" in text or "bailing" in text or not g.alive(): break
            text = open(LOG, encoding="utf-8", errors="replace").read() if os.path.exists(LOG) else text
        finally:
            g.kill(); time.sleep(3)
    return text, shot, bool(game.crashes_since(before))


def summarize(tag, text, shot, crashed):
    m = re.search(r"RESULT G1=(\w+) G2=(\w+) G3=(\w+) G3A=(\w+) G3M=(\w+) G4=(\w+)", text)
    lines = [f"== run {tag}: complete={'ALL_DONE' in text} screenshot={'yes (' + SHOT + ')' if shot else 'no'} crash_dump={crashed}"]
    if m:
        for g, v in zip(("G1", "G2", "G3", "G3A (synthetic walk)", "G3M (recorded CJ input)", "G4 (remote camera/aim swap)"), m.groups()): lines.append(f"{v} {g}")
    else:
        lines.append("FAIL: no RESULT line (crash, hook failure or exe mismatch)")
    # key numbers (log lines with timestamps stripped); pointers/hashes vary per run, so G2 keeps only same/CHANGED
    keep = re.compile(r"G1 |G2 (recheck|final|restored)|G3|G4 |FAILED|exe ")
    lines += [re.sub(r"^\[\s*\d+\] ", "", l) for l in text.splitlines() if keep.search(l) and "ped ptr" not in l]
    return lines, m


def main():
    lines = []
    for i in (1, 2):  # twice: the artifact must reproduce; group-0 snapshot/restore is the proven G2 recipe
        with gamelock.hold("CameraAim"):  # per run: the lock goes stale after 20 min
            l, _ = summarize(f"{i} (group-0 snapshot/restore on)", *run(True)); lines += l
    open(OUT, "w").write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
