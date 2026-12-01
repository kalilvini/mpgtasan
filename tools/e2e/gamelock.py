r"""One game install, many agents: hold this lock while SanAndreas.exe runs for a test.

    py -3.12 tools/e2e/gamelock.py acquire <owner>   waits (polls 10 s) until free, then takes it
    py -3.12 tools/e2e/gamelock.py refresh <owner>   call at least every 15 min during long runs
    py -3.12 tools/e2e/gamelock.py release <owner>   frees it (only the owner's lock)
    py -3.12 tools/e2e/gamelock.py status
In Python:  `with gamelock.hold("owner"): ...` (refreshes automatically while held).

Lock = %TEMP%\sacoop_game.lock (created exclusively; text: owner, pid, epoch of last refresh). Stale = not refreshed for
20 min while no SanAndreas.exe runs, or 60 min regardless (holder died). Only then is it taken over.
Release also kills a SanAndreas.exe left running. Never install files into the game dir without holding the lock.
"""
import contextlib, os, subprocess, sys, tempfile, threading, time

LOCK = os.path.join(tempfile.gettempdir(), "sacoop_game.lock")
STALE, DEAD = 20 * 60, 60 * 60


def _read():
    try:
        owner, pid, t = open(LOCK, encoding="utf-8").read().split("\n")[:3]
        return owner, int(pid), float(t)
    except (OSError, ValueError):
        return None


def _game_running():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq SanAndreas.exe", "/NH"], capture_output=True, text=True).stdout
    return "SanAndreas.exe" in out


def acquire(owner, timeout=3 * 3600):
    t0 = time.time()
    while True:
        try:
            fd = os.open(LOCK, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
            os.write(fd, f"{owner}\n{os.getpid()}\n{time.time()}\n".encode()); os.close(fd)
            return True
        except FileExistsError:
            cur = _read()
            age = time.time() - cur[2] if cur else DEAD + 1
            if age > DEAD or (age > STALE and not _game_running()):
                print(f"gamelock: taking over stale lock of {cur[0] if cur else '?'} ({age / 60:.0f} min)")
                with contextlib.suppress(FileNotFoundError): os.remove(LOCK)
                continue
            if time.time() - t0 > timeout:
                return False
            time.sleep(10)


def refresh(owner):
    cur = _read()
    if not cur or cur[0] != owner:
        return False
    with open(LOCK, "w", encoding="utf-8") as f: f.write(f"{owner}\n{os.getpid()}\n{time.time()}\n")
    return True


def release(owner):
    cur = _read()
    if cur and cur[0] != owner:
        print(f"gamelock: held by {cur[0]}, not {owner}"); return False
    subprocess.run("taskkill /IM SanAndreas.exe /F", shell=True, capture_output=True)
    with contextlib.suppress(FileNotFoundError): os.remove(LOCK)
    return True


@contextlib.contextmanager
def hold(owner):
    if not acquire(owner): raise TimeoutError("gamelock: timed out")
    stop = threading.Event()
    def beat():
        while not stop.wait(300): refresh(owner)
    threading.Thread(target=beat, daemon=True).start()
    try: yield
    finally:
        stop.set(); release(owner)


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "status"
    if cmd == "status": print(_read() or "free")
    elif cmd == "acquire": sys.exit(0 if acquire(sys.argv[2]) else 1)
    elif cmd == "refresh": sys.exit(0 if refresh(sys.argv[2]) else 1)
    elif cmd == "release": sys.exit(0 if release(sys.argv[2]) else 1)
