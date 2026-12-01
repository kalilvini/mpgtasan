r"""Start/stop build/release-x64/bin/coop-server.exe for E2E runs in a temp working dir.

    with server.Server(port=7790) as s:   # server.ini written (internet=0), log = <dir>/server-data/server.log
        s.wait_log(r"...")                # regex on the log, raises TimeoutError
        s.log()                           # text so far
Stop = terminate (the console `quit` needs a real console); the temp dir is removed afterwards.
"""
import os, re, shutil, subprocess, tempfile, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE = os.path.join(ROOT, "build", "release-x64", "bin", "coop-server.exe")


class Server:
    def __init__(self, port=7790, max_players=2, extra=(), exe=EXE):
        self.port, self.max, self.extra, self.exe = port, max_players, list(extra), exe
        self.dir = tempfile.mkdtemp(prefix="sacoop_srv_")
        self.ini = os.path.join(self.dir, "server.ini")
        self.data = os.path.join(self.dir, "server-data")
        self.proc = None

    def start(self):
        with open(self.ini, "w", encoding="utf-8") as f:
            f.write(f"[server]\nport = {self.port}\nmax_players = {self.max}\ninternet = 0\nhost =\n")
        self.proc = subprocess.Popen([self.exe, "--config", self.ini, "--data", self.data, "--port", str(self.port), *self.extra],
                                     cwd=self.dir, creationflags=subprocess.CREATE_NEW_CONSOLE, stdin=subprocess.DEVNULL)
        return self

    def log(self):
        try: return open(os.path.join(self.data, "server.log"), encoding="utf-8", errors="replace").read()
        except OSError: return ""

    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def wait_log(self, pattern, timeout=20):
        t0 = time.time()
        while time.time() - t0 < timeout:
            m = re.search(pattern, self.log())
            if m: return m
            if not self.alive(): raise RuntimeError(f"server exited ({self.proc.returncode}) before /{pattern}/:\n{self.log()}")
            time.sleep(0.2)
        raise TimeoutError(f"server log never matched /{pattern}/:\n{self.log()}")

    def stop(self):
        if self.alive():
            self.proc.terminate()
            try: self.proc.wait(5)
            except subprocess.TimeoutExpired: self.proc.kill(); self.proc.wait()
        return self.proc.returncode if self.proc else None

    def close(self):
        self.stop()
        shutil.rmtree(self.dir, ignore_errors=True)

    def __enter__(self): return self.start()
    def __exit__(self, *a): self.close()
