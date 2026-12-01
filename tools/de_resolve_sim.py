#!/usr/bin/env python3
"""Replay the runtime resolver (src/client/shared/game/de/Addr.cpp) offline on every known SanAndreas.exe build, from
the generated Addresses.inc: hinted RVA first, else a unique scan of the code sections; global_ref rows follow their
disp. Writes docs/de/resolve_sim.txt (one line per build: resolved count, then each row's resolved RVA).

    python tools/de_resolve_sim.py
"""
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from de_sigcheck import EXES, ROOT
from de_sigharden import Exe

INC = ROOT / "src" / "client" / "shared" / "game" / "de" / "Addresses.inc"
OUT = ROOT / "docs" / "de" / "resolve_sim.txt"
ROW = re.compile(r'DE_ROW\((\w+), (\d), 0x([0-9A-F]+), "([^"]*)", (-?\d+), (\d+), (\d+), (\d)\)')


def resolve(exe, rows):
    out = {}
    for name, kind, rva, sig, off, d_off, d_len, d_abs in rows:
        start = rva - off
        toks = sig.split()
        hinted = all(t == "??" or exe.img[start + i] == int(t, 16) for i, t in enumerate(toks))
        if not hinted:
            hits = exe.hits(sig)
            if len(hits) != 1:
                out[name] = None
                continue
            start = hits[0]
        insn = start + off
        if kind == 1:
            disp = struct.unpack_from("<i", exe.img, insn + d_off)[0]
            out[name] = (disp & 0xFFFFFFFF) if d_abs else insn + d_len + disp
        else:
            out[name] = insn
    return out


def main():
    rows = [(m[1], int(m[2]), int(m[3], 16), m[4], int(m[5]), int(m[6]), int(m[7]), int(m[8]))
            for m in ROW.finditer(INC.read_text())]
    lines, ok = [], True
    for build in ("current", "steam"):
        if not EXES[build].exists():
            continue
        res = resolve(Exe(EXES[build]), rows)
        miss = [n for n, v in res.items() if v is None]
        ok &= not miss
        lines.append(f"{build}: resolved {len(res) - len(miss)}/{len(rows)}" + (f" missing {' '.join(miss)}" if miss else ""))
        lines += [f"  {n} {v:X}" for n, v in sorted(res.items()) if v is not None]
    OUT.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(l for l in lines if not l.startswith("  ")))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
