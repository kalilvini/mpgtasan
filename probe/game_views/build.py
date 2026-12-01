#!/usr/bin/env python3
"""Builds probe/game_views/bin/GameViews.asi (x64, llvm-mingw): GameViews.cpp + the game views + the address layer.
    py -3.12 probe/game_views/build.py"""
import subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
TC = ROOT / "toolchain" / "llvm-mingw" / "bin"
CXX = TC / "x86_64-w64-mingw32-clang++.exe"
CC = TC / "x86_64-w64-mingw32-clang.exe"
OBJ, BIN = HERE / "obj", HERE / "bin"
OBJ.mkdir(exist_ok=True), BIN.mkdir(exist_ok=True)
FLAGS = ["-O2", "-m64", "-mfpmath=sse", "-msse2", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-invalid-offsetof",
         "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-D_WIN32_WINNT=0x0601", "-D_CRT_SECURE_NO_WARNINGS",
         f"-I{ROOT / 'src'}", f"-I{ROOT / 'src' / 'client'}", f"-I{ROOT / 'third_party' / 'minhook' / 'include'}"]
CPP = [HERE / "GameViews.cpp", ROOT / "src/client/shared/game/Game.cpp", ROOT / "src/client/shared/game/Script.cpp",
       ROOT / "src/client/shared/game/de/Addr.cpp", ROOT / "src/common/lib/log/Log.cpp"]
MH = ROOT / "third_party" / "minhook" / "src"
C = [MH / "buffer.c", MH / "hook.c", MH / "trampoline.c", MH / "hde" / "hde64.c"]


def run(cmd):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    if r.returncode or r.stdout.strip() or r.stderr.strip():
        print((r.stdout + r.stderr).strip())
    if r.returncode:
        sys.exit(r.returncode)


objs = []
for s in CPP:
    o = OBJ / (s.stem + ".o")
    run([CXX, *FLAGS, "-std=c++20", "-c", s, "-o", o])
    objs.append(o)
for s in C:
    o = OBJ / (s.stem + ".o")
    run([CC, *FLAGS, "-w", "-c", s, "-o", o])
    objs.append(o)
run([CXX, "-m64", "-static", "-shared", "-o", BIN / "GameViews.asi", *objs, "-luser32", "-lkernel32"])
print("built", BIN / "GameViews.asi")
