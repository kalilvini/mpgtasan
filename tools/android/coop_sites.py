#!/usr/bin/env python3
"""Every load of CWorld::Players[1].ped (`ldr xN, [xB, #0x1c0]` off the Players array, by adrp+add or through its GOT slot)
in the Android libUE4.so, and the table Patches.cpp patches: the loads whose value is only tested against null (an inlined
CGameLogic::IsCoopGameGoingOn or another "is there a second player" test). The other loads use the pointer and stay.

    python3 tools/android/coop_sites.py [--lib ~/gtamod/device/lib/libUE4.so] [--symbols ~/gtamod/coop-re/android_symbols.txt]
"""
import argparse
import bisect
import re
import struct
import subprocess
from pathlib import Path

import numpy as np

OBJDUMP = Path.home() / "Library/Android/sdk/ndk/27.3.13750724/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-objdump"
TOFF, TVA, TSZ = 0x4146000, 0x4147000, 0x6057f80  # .text file offset, address, size
PLAYERS, PLAYERS_GOT, SLOT1 = 0xAB22DA0, 0xA8B7B80, 0x1C0
NULL_TESTS = ("cmp", "ccmp", "cbz", "cbnz", "tst")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lib", default=str(Path.home() / "gtamod/device/lib/libUE4.so"))
    ap.add_argument("--symbols", default=str(Path.home() / "gtamod/coop-re/android_symbols.txt"))
    a = ap.parse_args()
    lib = open(a.lib, "rb").read()
    code = np.frombuffer(lib, dtype="<u4", count=TSZ // 4, offset=TOFF).astype(np.int64)
    pc = TVA + np.arange(len(code), dtype=np.int64) * 4
    imm = (((code >> 5) & 0x7FFFF) << 2) | ((code >> 29) & 3)
    imm = np.where(imm >= 1 << 20, imm - (1 << 21), imm)
    page = (pc & ~0xFFF) + (imm << 12)
    adrp = (code & 0x9F000000) == 0x90000000
    rows = []
    for line in open(a.symbols, errors="replace"):
        p = line.split()
        try:
            rows.append((int(p[0], 16), int(p[1]), p[2]))
        except (ValueError, IndexError):
            pass
    rows.sort()
    starts = [r[0] for r in rows]

    def owner(addr):
        r = rows[bisect.bisect_right(starts, addr) - 1]
        return (r[2], addr - r[0]) if addr < r[0] + r[1] else (None, 0)

    sites = set()
    for target, via_got in ((PLAYERS, False), (PLAYERS_GOT, True)):
        for i in np.nonzero(adrp & (page == (target & ~0xFFF)))[0]:
            rd, base = int(code[i] & 31), None
            for j in range(i + 1, min(i + 6, len(code))):
                w = int(code[j])
                if ((w >> 5) & 31) != rd:
                    continue
                if via_got and (w & 0xFFC00000) == 0xF9400000 and ((w >> 10) & 0xFFF) * 8 == (target & 0xFFF):
                    base, start = w & 31, j
                    break
                if not via_got and (w & 0xFF800000) == 0x91000000 and ((w >> 10) & 0xFFF) == (target & 0xFFF):
                    base, start = w & 31, j
                    break
            if base is None:
                continue
            for j in range(start + 1, min(start + 24, len(code))):
                w = int(code[j])
                if (w & 0xFFC00000) == 0xF9400000 and ((w >> 5) & 31) == base and ((w >> 10) & 0xFFF) * 8 == SLOT1:
                    sites.add(int(pc[j]))
                    break
    patch, keep = [], []
    for addr in sorted(sites):
        word = struct.unpack_from("<I", lib, addr - TVA + TOFF)[0]
        rd = word & 31
        out = subprocess.run([str(OBJDUMP), "-d", "--no-show-raw-insn", f"--start-address={addr + 4}", f"--stop-address={addr + 64}", a.lib],
                             capture_output=True, text=True).stdout
        used, ok = False, True
        for line in out.splitlines():
            parts = line.split("\t")
            if len(parts) < 3:
                continue
            op, args = parts[1].strip(), parts[2].split("//")[0]
            ops = [x.strip() for x in re.split(r",(?![^\[]*\])", args)]
            reads = ops if op in NULL_TESTS else ops[1:]
            if any(re.search(rf"\b[xw]{rd}\b", s) for s in reads):
                used = True
                if op not in NULL_TESTS + ("cset",) or (op in ("cmp", "ccmp") and not re.search(r"#0x0\b|xzr", args)):
                    ok = False
                    break
            if re.fullmatch(rf"[xw]{rd}", ops[0]) and op not in NULL_TESTS:
                break
        sym, off = owner(addr)
        (patch if ok and used else keep).append((sym, off, word))
    for sym, off, word in patch:
        print(f'    {{"{sym}", 0x{off:X}, 0x{word:08X}u}},')
    print(f"// {len(patch)} null-tested loads; {len(keep)} pointer uses left alone: " + ", ".join(sorted({s for s, _, _ in keep})))


if __name__ == "__main__":
    main()
