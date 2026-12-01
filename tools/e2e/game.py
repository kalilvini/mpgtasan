r"""E2E helpers for GTA SA DE (py -3.12; Pillow + ctypes only). Hold tools/e2e/gamelock.py while a game runs.

    with game.install({"coop.asi": built_asi, "coop/coop.ini": ini}):    # copies in, ALWAYS restores (backup/remove)
        g = game.launch(args=["-windowed"], env={"SACOOP_CONFIG": ...})     # Game(pid)
        g.wait_log(r"regex", path=game.GAME + r"\SkyGfxDE.log", timeout=240)   # only text written after launch counts
        g.focus(); g.key(0x57, hold=1.0); g.click(1, 1280, 720); g.screenshot("x.png"); g.kill()
    game.crashes_since(before)  # new dump dirs under Documents\Rockstar Games\...\Crashes
    game.tree_snapshot() / game.tree_diff(a, b)   # game dir name+size, *.log/imgui.ini ignored (the game rewrites them)

Gameplay signal without a mod of ours: SkyGfxDE.log line `game thread <tid>` (printed once the world runs) = GAMEPLAY_LOG.
"""
import contextlib, ctypes, ctypes.wintypes as W, os, re, shutil, subprocess, tempfile, time
from PIL import ImageGrab

GAME = r"D:\GTA SA\GTA San Andreas - Definitive Edition\Gameface\Binaries\Win64"
EXE = "SanAndreas.exe"
CRASH_DIR = os.path.expandvars(r"%USERPROFILE%\Documents\Rockstar Games\GTA San Andreas Definitive Edition\Crashes")
GAMEPLAY_LOG = (os.path.join(GAME, "SkyGfxDE.log"), r"game thread \d+")

u32, k32 = ctypes.windll.user32, ctypes.windll.kernel32
u32.SetProcessDPIAware()
_ENUM = ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)


# ---- the user's saves ---------------------------------------------------------------------------------------------
SAVES = os.path.expandvars(r"%USERPROFILE%\Documents\Rockstar Games\GTA San Andreas Definitive Edition\SaveGames")
SAVES_BACKUP = os.path.join(tempfile.gettempdir(), "sacoop_saves_backup")
TEST_SAVE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures", "test.sav")  # CJ on foot, outside, no mission
TEST_SLOT = "GTASAsf10.sav"  # Resume loads the NEWEST file: the fixture takes the autosave slot's name with a fresh mtime (the real file is backed up)


def restore_saves():
    """Put SaveGames back exactly as backed up (bytes + mtimes), if a backup exists (also left by a killed run)."""
    if not os.path.isdir(SAVES_BACKUP): return
    shutil.rmtree(SAVES, ignore_errors=True)
    shutil.copytree(SAVES_BACKUP, SAVES, copy_function=shutil.copy2)
    shutil.rmtree(SAVES_BACKUP)


@contextlib.contextmanager
def test_saves():
    """Back SaveGames up to %TEMP%\\sacoop_saves_backup, plant the fixture as the newest save; restore in finally."""
    restore_saves()
    shutil.copytree(SAVES, SAVES_BACKUP, copy_function=shutil.copy2)
    try:
        shutil.copyfile(TEST_SAVE, os.path.join(SAVES, TEST_SLOT))
        yield
    finally:
        restore_saves()


# ---- files --------------------------------------------------------------------------------------------------------
@contextlib.contextmanager
def install(files, game_dir=GAME):
    """files: {dest relative to game_dir: source path}. Existing dests are backed up and put back; new ones removed
    (with the directories we created), also when the body raises or the process is killed by an exception.
    Also wraps test_saves(): every script that launches the game runs on the fixture save, SaveGames is restored after."""
    with test_saves(): yield from _install(files, game_dir)


def _install(files, game_dir):
    done = []  # (dest, backup or None, created dirs)
    try:
        for rel, src in files.items():
            dst = os.path.join(game_dir, rel)
            dirs = []
            d = os.path.dirname(dst)
            while not os.path.isdir(d): dirs.append(d); d = os.path.dirname(d)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            bak = None
            if os.path.exists(dst): bak = dst + ".e2ebak"; shutil.move(dst, bak)
            done.append((dst, bak, dirs))
            shutil.copy2(src, dst)
        yield
    finally:
        for dst, bak, dirs in reversed(done):
            with contextlib.suppress(FileNotFoundError): os.remove(dst)
            if bak: shutil.move(bak, dst)
            for d in dirs:
                with contextlib.suppress(OSError): os.rmdir(d)


def tree_snapshot(game_dir=GAME):
    out = {}
    for root, _, names in os.walk(game_dir):
        for n in names:
            if n.lower().endswith(".log") or n.lower() == "imgui.ini": continue
            p = os.path.join(root, n)
            with contextlib.suppress(OSError): out[os.path.relpath(p, game_dir)] = os.path.getsize(p)
    return out


def tree_diff(a, b):
    return sorted([f"+{k}" for k in b.keys() - a.keys()] + [f"-{k}" for k in a.keys() - b.keys()] +
                  [f"~{k}" for k in a.keys() & b.keys() if a[k] != b[k]])


def crashes():
    return set(os.listdir(CRASH_DIR)) if os.path.isdir(CRASH_DIR) else set()


def crashes_since(before):
    return sorted(crashes() - before)


# ---- processes ----------------------------------------------------------------------------------------------------
def pids(name=EXE):
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {name}", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    return [int(m) for m in re.findall(r'"%s","(\d+)"' % re.escape(name), out)]


def _windows(pid):
    found = []

    def cb(hw, _):
        p = W.DWORD(); u32.GetWindowThreadProcessId(hw, ctypes.byref(p))
        if p.value == pid and u32.IsWindowVisible(hw):
            r = W.RECT(); u32.GetWindowRect(hw, ctypes.byref(r))
            found.append(((r.right - r.left) * (r.bottom - r.top), hw))
        return True
    u32.EnumWindows(_ENUM(cb), 0)
    return [hw for _, hw in sorted(found, reverse=True)]  # biggest first = the game window


def launch(args=(), env=None, cwd=GAME, exe=EXE, settle=2.0):
    """Start the game, return a Game bound to the new pid (the exe is the game process; no launcher relaunch)."""
    old = set(pids(exe))
    subprocess.Popen([os.path.join(GAME, exe), *args], cwd=cwd, env=dict(os.environ, **(env or {})))
    t0 = time.time()
    while time.time() - t0 < 30:
        new = set(pids(exe)) - old
        if new: return Game(new.pop(), launched=time.time() - settle)
        time.sleep(0.2)
    raise RuntimeError("SanAndreas.exe did not start")


class GameFatal(RuntimeError):
    """The game (or UE's crash reporter) shows a fatal-error dialog; the process usually stays alive behind it."""


_FATAL = re.compile(r"Fatal|LowLevelFatalError|Crash|has stopped|Assertion failed|Unhandled Exception", re.I)
CRASH_REPORTERS = ("CrashReportClient.exe", "CrashReportClientEditor.exe", "WerFault.exe")


u32.SendMessageTimeoutW.argtypes = [W.HWND, W.UINT, ctypes.c_size_t, ctypes.c_void_p, W.UINT, W.UINT, ctypes.c_void_p]


def _text(hw):
    """WM_GETTEXT with a 300 ms timeout (a hung dialog must not hang the harness)."""
    buf, res = ctypes.create_unicode_buffer(2048), ctypes.c_size_t()
    ok = u32.SendMessageTimeoutW(hw, 0x000D, 2048, ctypes.addressof(buf), 2, 300, ctypes.byref(res))  # SMTO_ABORTIFHUNG
    return buf.value if ok else ""


def fatal_text(pid):
    """Text of a fatal-error dialog owned by `pid` (any dialog-class window, or a window whose title/text matches), or
    of a crash-reporter window; "" if none. Child control texts are included (message boxes keep the message there)."""
    found = []

    def kids(hw):
        out = []
        u32.EnumChildWindows(hw, _ENUM(lambda c, _: (out.append(_text(c)) or True)), 0)
        return " | ".join(t for t in out if t)

    def cb(hw, _):
        if not u32.IsWindowVisible(hw): return True
        p = W.DWORD(); u32.GetWindowThreadProcessId(hw, ctypes.byref(p))
        cls = ctypes.create_unicode_buffer(64); u32.GetClassNameW(hw, cls, 64)
        title, body = _text(hw), None
        mine = p.value == pid
        if mine and cls.value != "UnrealWindow" or p.value in rep_pids:
            body = kids(hw)
            if cls.value == "#32770" or p.value in rep_pids or _FATAL.search(title) or _FATAL.search(body):
                found.append(f"[{cls.value}] {title}: {body}")
        return True
    rep_pids = {x for n in CRASH_REPORTERS for x in pids(n)}
    u32.EnumWindows(_ENUM(cb), 0)
    if rep_pids and not found: found.append(f"crash reporter running (pids {sorted(rep_pids)}); see {CRASH_DIR}")
    return "\n".join(found)


def kill_crash_reporters():
    for n in CRASH_REPORTERS: subprocess.run(["taskkill", "/IM", n, "/F"], capture_output=True)


class Game:
    def __init__(self, pid, launched=None):
        self.pid, self.t0 = pid, launched or time.time()

    def alive(self): return self.pid in pids()

    def check(self):
        """Raise GameFatal (after killing game + crash reporter) if a fatal dialog is up; RuntimeError if the game died."""
        t = fatal_text(self.pid)
        if t:
            self.fatal = t; self.kill(); kill_crash_reporters(); raise GameFatal(t)
        if not self.alive(): raise RuntimeError("game exited")

    def hwnd(self):
        w = _windows(self.pid)
        return w[0] if w else None

    def wait_window(self, timeout=120):
        t0 = time.time()
        while time.time() - t0 < timeout:
            self.check()
            if self.hwnd(): return self.hwnd()
            time.sleep(0.5)
        raise TimeoutError("no game window")

    def wait_log(self, pattern, path=None, timeout=240):
        """Wait until `pattern` matches in a log (default: GAMEPLAY_LOG) written after launch; returns the match."""
        path = path or GAMEPLAY_LOG[0]
        t0 = time.time()
        while time.time() - t0 < timeout:
            if os.path.exists(path) and os.path.getmtime(path) >= self.t0:
                m = re.search(pattern, open(path, encoding="utf-8", errors="replace").read())
                if m: return m
            self.check()
            time.sleep(1)
        raise TimeoutError(f"/{pattern}/ never appeared in {path}")

    def wait_gameplay(self, timeout=240): return self.wait_log(GAMEPLAY_LOG[1], GAMEPLAY_LOG[0], timeout)

    def focus(self):
        """Foreground the game. Verified recipe: foreground-lock timeout 0 + minimize/restore + SetForegroundWindow
        (the Alt-tap trick alone failed: foreground stayed on GameInputServiceWindow)."""
        hw = self.wait_window()
        u32.SystemParametersInfoW(0x2001, 0, 0, 2)  # SPI_SETFOREGROUNDLOCKTIMEOUT = 0 (until reboot/logoff)
        u32.AllowSetForegroundWindow(-1)
        for _ in range(4):
            if u32.GetForegroundWindow() == hw: return True
            u32.ShowWindow(hw, 6); time.sleep(0.4); u32.ShowWindow(hw, 9); time.sleep(0.4)
            u32.SetForegroundWindow(hw); time.sleep(0.4)
        return u32.GetForegroundWindow() == hw

    # synthetic input (real scancodes: the game reads raw/HID input, VK-only events are ignored)
    def key(self, vk, hold=0.1):
        sc = u32.MapVirtualKeyW(vk, 0)
        u32.keybd_event(vk, sc, 0, 0); time.sleep(hold); u32.keybd_event(vk, sc, 2, 0)

    def chord(self, *vks, hold=0.15):
        for v in vks: u32.keybd_event(v, u32.MapVirtualKeyW(v, 0), 0, 0); time.sleep(0.03)
        time.sleep(hold)
        for v in reversed(vks): u32.keybd_event(v, u32.MapVirtualKeyW(v, 0), 2, 0); time.sleep(0.03)

    def click(self, button=1, x=None, y=None, hold=0.08):
        """button 1 left, 2 right, 3 middle; x,y screen coordinates (optional)."""
        d, u = {1: (0x2, 0x4), 2: (0x8, 0x10), 3: (0x20, 0x40)}[button]
        if x is not None: u32.SetCursorPos(x, y); time.sleep(0.1)
        u32.mouse_event(d, 0, 0, 0, 0); time.sleep(hold); u32.mouse_event(u, 0, 0, 0, 0)

    def mouse_move(self, dx, dy): u32.mouse_event(0x1, dx, dy, 0, 0)  # relative (camera)

    def rect(self):
        r = W.RECT(); u32.GetWindowRect(self.wait_window(), ctypes.byref(r))
        return r.left, r.top, r.right, r.bottom

    def screenshot(self, path):
        """The game window only (client area); focus first so nothing overlaps it. Returns the PIL image."""
        hw = self.wait_window(); self.focus()
        r, o = W.RECT(), W.POINT()
        u32.GetClientRect(hw, ctypes.byref(r)); u32.ClientToScreen(hw, ctypes.byref(o))
        img = ImageGrab.grab(bbox=(o.x, o.y, o.x + r.right, o.y + r.bottom), all_screens=True)
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True); img.save(path)
        return img

    def kill(self):
        subprocess.run(["taskkill", "/PID", str(self.pid), "/F"], capture_output=True)
        t0 = time.time()
        while self.alive() and time.time() - t0 < 15: time.sleep(0.3)
        return not self.alive()


# ---- memory + unattended boot -------------------------------------------------------------------------------------
PLAYERS_RVA = 0x53EA730  # CWorld::Players[0].m_pPed (CONTEXT.md / manager); ped+0x18 = matrix ptr, pos row at +0x30
k32.OpenProcess.restype = W.HANDLE


def module_base(pid):
    class ME(ctypes.Structure):
        _fields_ = [("dwSize", W.DWORD), ("th32ModuleID", W.DWORD), ("th32ProcessID", W.DWORD), ("GlblcntUsage", W.DWORD),
                    ("ProccntUsage", W.DWORD), ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", W.DWORD), ("hModule", W.HMODULE),
                    ("szModule", ctypes.c_char * 256), ("szExePath", ctypes.c_char * 260)]
    k32.CreateToolhelp32Snapshot.restype = W.HANDLE
    snap = k32.CreateToolhelp32Snapshot(0x18, pid)
    me = ME(); me.dwSize = ctypes.sizeof(ME)
    ok = k32.Module32First(W.HANDLE(snap), ctypes.byref(me))
    k32.CloseHandle(W.HANDLE(snap))
    return me.modBaseAddr or 0 if ok else 0


def read_mem(pid, addr, n):
    h = k32.OpenProcess(0x0010 | 0x0400, False, pid)  # VM_READ | QUERY_INFORMATION
    if not h: return None
    buf = ctypes.create_string_buffer(n); got = ctypes.c_size_t()
    ok = k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, n, ctypes.byref(got))
    k32.CloseHandle(h)
    return buf.raw if ok and got.value == n else None


def player_pos(pid):
    """CJ's (x, y, z) if CWorld::Players[0].m_pPed and its matrix are live, else None."""
    import struct
    base = module_base(pid)
    if not base: return None
    p = read_mem(pid, base + PLAYERS_RVA, 8)
    ped = struct.unpack("<Q", p)[0] if p else 0
    if not ped: return None
    m = read_mem(pid, ped + 0x18, 8)
    mat = struct.unpack("<Q", m)[0] if m else 0
    pos = read_mem(pid, mat + 0x30, 12) if mat else None
    xyz = struct.unpack("<3f", pos) if pos else None
    return xyz if xyz and any(xyz) and all(abs(c) < 1e5 for c in xyz) else None


def to_gameplay(g, timeout=400, log=print, load="resume"):
    """Launch -> CJ controllable, unattended. Intro movies cannot be skipped (they run ~105 s), so: wait for the main
    menu, then confirm "Resume" (continue the newest save) with Enter and a click, retrying until player_pos() is live.
    Every step goes through log(str). Returns CJ's pos; raises TimeoutError."""
    t0 = time.time()
    L = lambda s: log(f"[{time.time() - t0:6.1f}] {s}")
    L(f"to_gameplay pid={g.pid} timeout={timeout}"); g.wait_window(); L("window up")
    step, last = 0, None
    while time.time() - t0 < timeout:
        g.check()
        pos = player_pos(g.pid)
        if pos and _stable(g.pid, pos):
            L(f"gameplay: CJ at {tuple(round(c, 1) for c in pos)}"); return pos
        g.focus()
        if time.time() - t0 > 100:  # menu is up after the intro; before that the keys are ignored anyway
            step += 1
            what = ("Enter", "click Resume")[step % 2]
            g.key(0x0D, 0.15) if step % 2 else g.click(1, *_resume_xy(g))
            if what != last: L(f"menu: {what}"); last = what
        time.sleep(3)
    g.screenshot(os.path.join(os.path.dirname(os.path.abspath(__file__)), "out", f"no_gameplay_{g.pid}.png"))
    raise TimeoutError("no gameplay (CWorld::Players[0] never became live)")


def _stable(pid, pos, secs=5):
    """Right after Resume a default CJ (Grove St) exists for <1 s before the save replaces him: require the same
    position for `secs` consecutive seconds."""
    for _ in range(secs):
        time.sleep(1)
        q = player_pos(pid)
        if not q or max(abs(a - b) for a, b in zip(pos, q)) > 0.5: return False
    return True


def _resume_xy(g):
    l, t, r, b = g.rect()
    return int(l + (r - l) * 0.125), int(t + (b - t) * 0.725)
