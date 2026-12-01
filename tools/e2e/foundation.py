r"""E2E foundation: x64 coop.asi in GTA SA DE: address layer, frame hooks, handshake with a local x64 coop-server.

Builds (tools/build.py --arch x64), starts coop-server (internet=0), installs coop.asi + a config (auto_connect=1,
SACOOP_CONFIG env) into the game dir, launches DE under the game lock, waits for the hook tick counters and the
handshake, writes tools/e2e/out/foundation.txt (deterministic: no pointers/times/pids), restores the game dir.

    py -3.12 tools/e2e/foundation.py        (game closed; hands off while it runs)
"""
import hashlib, os, re, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import game, gamelock, server  # noqa: E402

OUT = os.path.join(HERE, "out", "foundation.txt")
ASI = os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi")
EXE_SHA256 = "ed7545eb"  # prefix, docs/de/CONTEXT.md "Target"
PORT = 7790
RUN_S = 40  # seconds of frames to observe once the hooks tick


def main():
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64"], cwd=ROOT, capture_output=True, text=True)
    if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    lines = []
    exe = os.path.join(game.GAME, game.EXE)
    sha = hashlib.sha256(open(exe, "rb").read()).hexdigest()
    lines.append(f"{'PASS' if sha.startswith(EXE_SHA256) else 'FAIL'} exe sha256 {sha[:8]}...")

    work = tempfile.mkdtemp(prefix="sacoop_found_")
    ini = os.path.join(work, "coop.ini")
    open(ini, "w", encoding="utf-8").write(
        f"[player]\nname = FoundationE2E\nlanguage = en\n[connect]\nauto_connect = 1\nmode = join\nhost = 127.0.0.1\nport = {PORT}\n"
        "[debug]\nverbose_log = 1\n")
    clog = os.path.join(work, "coop.log")
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop_dir = os.path.isdir(coop_dir)
    before_tree, before_crash = game.tree_snapshot(), game.crashes()
    text = ""
    with gamelock.hold("FoundationCore"), server.Server(port=PORT) as srv:
        if game.pids(): sys.exit("a game is running under no lock: close it")
        srv.wait_log(r"запущен на порту", timeout=20)
        with game.install({"coop.asi": ASI}):
            g = game.launch(env={"SACOOP_CONFIG": ini})
            try:
                t0 = time.time()
                while time.time() - t0 < 240:
                    text = open(clog, encoding="utf-8", errors="replace").read() if os.path.exists(clog) else ""
                    m = re.findall(r"frames: pre=(\d+) post=(\d+) render=(\d+)", text)
                    if m and int(m[-1][2]) > 0 and "handshake complete" in text and time.time() - t0 > RUN_S: break
                    if not g.alive(): break
                    time.sleep(2)
                text = open(clog, encoding="utf-8", errors="replace").read() if os.path.exists(clog) else text
                srv_log = srv.log()
            finally:
                g.kill()
    # restore: the mod made <game>\coop\ (crash.log) when it was not there
    if not had_coop_dir:
        import shutil
        shutil.rmtree(coop_dir, ignore_errors=True)

    m = re.search(r"addresses: resolved (\d+)/(\d+)", text)
    misses = re.findall(r"addresses: (\S+) unresolved", text)
    lines.append(f"{'PASS' if m and m.group(1) == m.group(2) and not misses else 'FAIL'} addresses: resolved "
                 f"{m.group(1) + '/' + m.group(2) if m else 'none'}, misses={len(misses)}")
    fr = re.findall(r"frames: pre=(\d+) post=(\d+) render=(\d+)", text)
    pre, post, rnd = map(int, fr[-1]) if fr else (0, 0, 0)
    for n, v in (("PreProcess", pre), ("PostProcess", post), ("OnRender", rnd)):
        lines.append(f"{'PASS' if v > 0 else 'FAIL'} {n} ticks > 0")
    lines.append(f"{'PASS' if 'handshake complete' in text else 'FAIL'} client handshake (S_WELCOME)")
    lines.append(f"{'PASS' if re.search(r"FoundationE2E.*вошёл", srv_log) else 'FAIL'} server saw the player join")
    lines.append(f"{'PASS' if not re.search(r'Exception [0-9A-F]{8} at', text) else 'FAIL'} no crash in coop.log")
    lines.append(f"{'PASS' if not game.crashes_since(before_crash) else 'FAIL'} no crash dump")
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot()) if re.search(r'coop|e2ebak', d, re.I)]  # ours only
    lines.append(f"{'PASS' if not diff else 'FAIL'} game dir restored" + (f": {diff[:8]}" if diff else ""))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print("\n".join(lines))
    sys.exit(1 if any(l.startswith("FAIL") for l in lines) else 0)


if __name__ == "__main__":
    main()
