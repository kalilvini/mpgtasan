r"""E2E UIWidgets: chat, keyboard capture, F9 connect menu on two DE instances (dual.pair) against one local server.

Host opens the chat with T, types 'wwww' (real scancodes: CJ must stay still), clears it, types a Latin + Cyrillic line,
Enter. Proves: the server log has it, the partner log + screenshot have it, F9 opens/closes the connect menu, the keyboard
is given back to the game afterwards. Both clients join the server as plain peers (the session slice's host mode is not
needed for chat). Artifact tools/e2e/out/ui_widgets.txt (PASS/FAIL/SKIP lines) + out/ui_widgets_*.png.

    py -3.12 tools/e2e/ui_widgets.py       (game closed; hands off while it runs, ~10 min)
    UIW_ASI=<coop.asi>                     skip the build and use this binary
"""
import ctypes, math, os, re, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import dual, game  # noqa: E402
from PIL import ImageChops  # noqa: E402

OUT = os.path.join(HERE, "out")
u32 = ctypes.windll.user32
W, T, F9, ENTER, BACK, ESC = 0x57, 0x54, 0x78, 0x0D, 0x08, 0x1B
MSG_LATIN, MSG_CYR = "Hello", "мир"


class KI(ctypes.Structure):
    _fields_ = [("wVk", ctypes.c_ushort), ("wScan", ctypes.c_ushort), ("dwFlags", ctypes.c_ulong), ("time", ctypes.c_ulong), ("extra", ctypes.c_void_p)]


class IN(ctypes.Structure):
    class _U(ctypes.Union):
        _fields_ = [("ki", KI), ("pad", ctypes.c_byte * 32)]
    _anonymous_ = ("u",)
    _fields_ = [("type", ctypes.c_ulong), ("u", _U)]


def unicode_char(ch):
    """A typed character independent of the keyboard layout (KEYEVENTF_UNICODE -> WM_CHAR)."""
    for flags in (4, 4 | 2):
        i = IN(type=1); i.ki = KI(0, ord(ch), flags, 0, None)
        u32.SendInput(1, ctypes.byref(i), ctypes.sizeof(IN))
    time.sleep(0.1)


def dist(a, b): return math.dist(a, b) if a and b else 99.0


def build():
    if os.environ.get("UIW_ASI"): return os.environ["UIW_ASI"]
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "build.py"), "--arch", "x64", "client"], cwd=ROOT, capture_output=True, text=True)
    if r.returncode: sys.exit("build failed:\n" + r.stdout[-3000:] + r.stderr[-2000:])
    keep = os.path.join(tempfile.mkdtemp(prefix="uiw_asi_"), "coop.asi")  # other agents rebuild build/ meanwhile
    shutil.copy(os.path.join(ROOT, "build", "release-x64", "bin", "coop.asi"), keep)
    return keep


def wait_for(cond, timeout, what):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if cond(): return True
        time.sleep(0.3)
    return False


def players_landed():
    return "de(Players)" in subprocess.run(["git", "log", "--oneline", "-200"], cwd=ROOT, capture_output=True, text=True).stdout


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    asi = build()
    res, steps = [], []
    log = lambda s: (steps.append(s), print(s, flush=True))
    ok = lambda cond, text: res.append(("PASS " if cond else "FAIL ") + text)
    orig_cfg = dual.write_cfg
    dual.write_cfg = lambda path, name, mode, port: orig_cfg(path, name, "join", port)  # both are plain clients of the server
    coop_dir = os.path.join(game.GAME, "coop")
    had_coop = os.path.isdir(coop_dir)  # the mod writes into <game>\coop\ (crash.log, the partner's world copy): put it back as it was
    coop_backup = shutil.copytree(coop_dir, os.path.join(tempfile.mkdtemp(prefix="uiw_coop_"), "coop")) if had_coop else None
    before_tree, before_crash = game.tree_snapshot(), game.crashes()
    try:
        with dual.pair(files={"coop.asi": asi}, log=log) as p:
            try:
                logs = lambda k: p.logs()[k]
                ok(wait_for(lambda: "handshake complete" in logs("host") and "handshake complete" in logs("partner"), 90, "handshake"),
                   "both clients joined the server")
                host, partner = p.host, p.partner

                # keyboard reaches the game while no UI is open (the control for the capture check)
                p.focus(host); time.sleep(1.5)
                a = game.player_pos(host.pid); host.key(W, 1.2); time.sleep(2.0); b = game.player_pos(host.pid)
                ok(dist(a, b) > 1.0, "control: W walks CJ when no UI is open")

                # chat: open, 'wwww' typed under capture
                host.key(T, 0.1)
                ok(wait_for(lambda: "chat: open" in logs("host"), 10, "chat open"), "chat key opens the chat")
                time.sleep(1.0); c = game.player_pos(host.pid)
                for _ in range(4): host.key(W, 0.2)
                time.sleep(1.0); d = game.player_pos(host.pid)
                ok(dist(c, d) < 0.1, "keyboard capture: CJ moves < 0.1 m while 'wwww' is typed in the chat")
                for _ in range(4): host.key(BACK, 0.05)
                for ch in MSG_LATIN + " " + MSG_CYR: unicode_char(ch)
                host.screenshot(os.path.join(OUT, "ui_widgets_host_chat.png"))

                # the partner's screen before the message: two frames give the noise floor of the scene itself
                # chat lines fade 30 s after they arrive (+2 s): wait until the partner's chat area is empty
                stamps = re.findall(r"\[(\d\d):(\d\d):(\d\d)\.\d+\] INF \[chat\]", logs("partner"))
                if stamps:
                    h, m, sec = map(int, stamps[-1]); last = h * 3600 + m * 60 + sec
                    now = time.localtime(); wait_s = last + 34 - (now.tm_hour * 3600 + now.tm_min * 60 + now.tm_sec)
                    if 0 < wait_s < 60: time.sleep(wait_s)
                p.focus(partner); time.sleep(1.5)
                region = lambda im: im.crop((0, 0, int(im.width * 0.45), int(im.height * 0.4))).convert("L")
                base1 = region(partner.screenshot(os.path.join(OUT, "ui_widgets_partner_before.png"))); time.sleep(1.0)
                base2 = region(partner.screenshot(os.path.join(OUT, "ui_widgets_partner_before2.png")))
                os.remove(os.path.join(OUT, "ui_widgets_partner_before2.png"))
                changed = lambda x, y: sum(1 for v in ImageChops.difference(x, y).point(lambda q: 255 if q > 40 else 0).getdata() if v)
                noise = changed(base1, base2)

                p.focus(host); time.sleep(0.5)
                host.key(ENTER, 0.1)
                ok(wait_for(lambda: "chat: close" in logs("host"), 10, "chat close"), "Enter closes the chat")
                line = f"{MSG_LATIN} {MSG_CYR}"
                ok(wait_for(lambda: f"<Host> {line}" in logs("server"), 15, "server"), "server log has the message (Latin + Cyrillic)")
                ok(wait_for(lambda: re.search(r"\[chat\].*Host.*: " + line, logs("partner")), 15, "partner"), "partner client received the message")
                p.focus(partner); time.sleep(1.0)
                after = region(partner.screenshot(os.path.join(OUT, "ui_widgets_partner_chat.png")))
                diff = changed(base1, after)
                log(f"partner chat region: noise {noise} px, after {diff} px")
                ok(noise < 300 and diff > 800, "partner screen: chat area empty before, the chat line drawn after (top-left region)")

                # the keyboard is the game's again
                p.focus(host); time.sleep(1.0)
                e = game.player_pos(host.pid); host.key(W, 1.2); time.sleep(2.0); f = game.player_pos(host.pid)
                ok(dist(e, f) > 1.0, "after Enter: W walks CJ again (capture released)")

                # F9 connect menu
                host.key(F9, 0.1)
                ok(wait_for(lambda: "connect menu: show" in logs("host"), 10, "menu show"), "F9 opens the connect menu")
                time.sleep(1.0)
                host.screenshot(os.path.join(OUT, "ui_widgets_host_menu.png"))
                g1 = game.player_pos(host.pid); host.key(W, 0.5); time.sleep(1.0); g2 = game.player_pos(host.pid)
                ok(dist(g1, g2) < 0.1, "connect menu open: CJ moves < 0.1 m with W held")
                host.key(F9, 0.1)
                ok(wait_for(lambda: "connect menu: hide" in logs("host"), 10, "menu hide"), "F9 closes the connect menu")

                # the game's pause menu stops the world: no chat then
                opened = logs("host").count("chat: open")
                host.key(ESC, 0.1)
                ok(wait_for(lambda: "game menu: open" in logs("host"), 10, "pause"), "pause menu is detected (world not ticking)")
                host.key(T, 0.1); time.sleep(1.0)
                ok(logs("host").count("chat: open") == opened, "pause menu open: the chat key does not open the chat")
                host.key(ESC, 0.1)
                ok(wait_for(lambda: "game menu: closed" in logs("host"), 10, "unpause"), "Esc closes the pause menu, the world ticks again")

                if players_landed():
                    res.append("SKIP remote-player nametag check: Players slice landed, check not written yet")
                else:
                    res.append("SKIP remote-player nametag/overlay: Players slice not landed")
                fatal = [k for k in ("host", "partner") if re.search(r"Exception [0-9A-F]{8} at", logs(k))]
                ok(not fatal, "no crash in the clients' coop.log")
            finally:  # the clients' logs go to the step log (not the artifact) whatever happened
                for k in ("host", "partner"): steps.append(f"--- {k} log tail ---\n" + "\n".join(p.logs()[k].splitlines()[-25:]))
    except Exception as ex:
        res.append(f"FAIL {type(ex).__name__}: {ex}")
    time.sleep(3)
    shutil.rmtree(coop_dir, ignore_errors=True)
    if coop_backup: shutil.copytree(coop_backup, coop_dir)
    diff = [d for d in game.tree_diff(before_tree, game.tree_snapshot())]
    ok(not diff, "game dir restored" + (f": {diff[:8]}" if diff else ""))
    ok(not game.crashes_since(before_crash), "no crash dump")
    os.makedirs(OUT, exist_ok=True)
    open(os.path.join(OUT, "ui_widgets.log"), "w", encoding="utf-8").write("\n".join(steps) + "\n")
    open(os.path.join(OUT, "ui_widgets.txt"), "w", encoding="utf-8").write("\n".join(res) + "\n")
    print("\n".join(res))
    sys.exit(1 if any(l.startswith("FAIL") for l in res) else 0)


if __name__ == "__main__":
    main()
