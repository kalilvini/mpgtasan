r"""E2E: ui::Input blocks the game while a text box has the keyboard (CJ displacement < 0.2 m with W held).
Drives probe/ui/InputGate.cpp (build: probe\ui\build_input.bat) through its log; writes tools/e2e/out/input_gate.txt.
Phases: A W held before the capture opens, B W pressed during the capture + typing ab and a Cyrillic letter,
C control with the capture closed (CJ must walk). Usage: py -3.12 probe/ui/e2e_input_gate.py (hands off, ~3 min)"""
import ctypes, os, re, sys, tempfile, time
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "e2e"))
import game, gamelock  # noqa: E402

LOG = os.path.join(tempfile.gettempdir(), "SACoopInputGate.log")
OUT = os.path.join(ROOT, "tools", "e2e", "out", "input_gate.txt")
ASI = os.path.join(HERE, "bin", "SACoopInputGate.asi")
u32 = ctypes.windll.user32
W = 0x57


class KI(ctypes.Structure):
    _fields_ = [("wVk", ctypes.c_ushort), ("wScan", ctypes.c_ushort), ("dwFlags", ctypes.c_ulong), ("time", ctypes.c_ulong), ("extra", ctypes.c_void_p)]


class IN(ctypes.Structure):
    class _U(ctypes.Union):
        _fields_ = [("ki", KI), ("pad", ctypes.c_byte * 32)]
    _anonymous_ = ("u",)
    _fields_ = [("type", ctypes.c_ulong), ("u", _U)]


def unicode_char(ch):
    for flags in (4, 4 | 2):  # KEYEVENTF_UNICODE down, up
        i = IN(type=1); i.ki = KI(0, ord(ch), flags, 0, None)
        u32.SendInput(1, ctypes.byref(i), ctypes.sizeof(IN))
    time.sleep(0.08)


def keys(down, vk=W):
    u32.keybd_event(vk, u32.MapVirtualKeyW(vk, 0), 0 if down else 2, 0)


def wait(g, pat, t=300): return g.wait_log(pat, LOG, timeout=t)


def main():
    if os.path.exists(LOG): os.remove(LOG)
    before = game.crashes()
    flag = os.path.join(game.GAME, "sacoop_input_go_a")
    with gamelock.hold("UINative"), game.install({"SACoopInputGate.asi": ASI}):
        g = game.launch()
        try:
            game.to_gameplay(g)
            wait(g, r"PHASE_A_READY"); g.focus()
            keys(True); open(flag, "w").close()
            wait(g, r"PHASE_A_DONE", 60); keys(False)
            wait(g, r"PHASE_B_READY", 60); g.focus()
            keys(True); time.sleep(0.5)
            g.key(0x41, 0.1); g.key(0x42, 0.1); unicode_char("\u0414"); time.sleep(2.0)
            keys(False)
            wait(g, r"PHASE_B_DONE", 60)
            wait(g, r"PHASE_C_READY", 60); g.focus()
            keys(True); wait(g, r"ALL_DONE", 60); keys(False)
        finally:
            keys(False); g.kill()
    text = open(LOG, encoding="utf-8", errors="replace").read()
    val = lambda k: float(re.search(k + r" ([\d.]+) m", text).group(1)) if re.search(k + r" ([\d.]+) m", text) else 99.0  # noqa: E731
    a, b, c = val("A displacement_under_capture"), val("B displacement_under_capture"), val("C control_walked")
    chars = re.search(r"B chars_received (.*)", text)
    res = {"A: held W released at capture start (disp < 0.2 m)": a < 0.2,
           "B: W pressed under capture swallowed (disp < 0.2 m)": b < 0.2,
           "B: typed chars delivered to the UI (0061 0062 0414)": bool(chars) and chars.group(1).split()[:3] == ["0061", "0062", "0414"],
           "C: control, capture closed, CJ walks (> 2 m)": c > 2.0,
           "no crash": not game.crashes_since(before)}
    lines = [("PASS " if v else "FAIL ") + k for k, v in res.items()]
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT[:-4] + "_numbers.txt", "w").write(f"A {a:.2f} m\nB {b:.2f} m\nC control {c:.2f} m\n")  # varies per run: not the artifact
    lines.append("RESULT " + ("PASS" if all(res.values()) else "FAIL"))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    open(OUT, "w").write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
