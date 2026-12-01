#!/usr/bin/env python3
"""Verify every DE signature in docs/de/map_*.tsv against the DE executables.

TSV columns: name, kind, de_rva (hex, current build), sig (hex bytes, ?? wildcard), sig_off (hex/int: target = match + sig_off), notes
A row passes when its sig matches exactly once in the current exe and match+sig_off == de_rva, and:
  fn          de_rva is not strictly inside a .pdata range (catches sigs landing mid-function; leaf fns have no entry)
  global_ref  the instruction at de_rva references notes `global=RVA` (rip-relative, or image-base-relative disp)
  callsite    the byte at de_rva is E8 (call rel32; hooked with mem::RedirectCall)
  insn        a patch site: sig match only (keep the original bytes in notes)
Rows with sig `-` (offset/inlined/missing) are SKIPped. Day1 is informational.

    python tools/de_sigcheck.py   -> writes docs/de/sigcheck.txt
"""
import re, struct, sys
from pathlib import Path

import capstone

ROOT = Path(__file__).resolve().parent.parent
GTA = ROOT.parent
EXES = {"current": GTA / "SanAndreas_current.exe", "day1": GTA / "SanAndreas_Day1_edition.exe",
        "steam": GTA / "SanAndreas_steam.exe"}  # current = Rockstar Launcher build; steam = Steam build (other offsets)
OUT = ROOT / "docs" / "de" / "sigcheck.txt"
CS = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
CS.detail = True


def image(path):
    """Map the PE's sections to a flat RVA-indexed buffer; also return sorted .pdata (begin, end) ranges."""
    raw = path.read_bytes()
    pe = struct.unpack_from("<I", raw, 0x3C)[0]
    nsec, optsz = struct.unpack_from("<H", raw, pe + 6)[0], struct.unpack_from("<H", raw, pe + 20)[0]
    size = struct.unpack_from("<I", raw, pe + 24 + 56)[0]
    img = bytearray(size)
    for i in range(nsec):
        s = pe + 24 + optsz + 40 * i
        vsz, va, rsz, rp = struct.unpack_from("<IIII", raw, s + 8)
        n = min(vsz or rsz, rsz)
        img[va:va + n] = raw[rp:rp + n]
    exc_rva, exc_sz = struct.unpack_from("<II", raw, pe + 24 + 112 + 3 * 8)  # data directory 3 = exception
    ranges = sorted(struct.unpack_from("<II", img, exc_rva + i) for i in range(0, exc_sz, 12))
    return bytes(img), ranges


def mid_function(ranges, rva):
    lo, hi = 0, len(ranges)
    while lo < hi:
        mid = (lo + hi) // 2
        if ranges[mid][0] <= rva: lo = mid + 1
        else: hi = mid
    return lo > 0 and ranges[lo - 1][0] < rva < ranges[lo - 1][1]


def mem_targets(img, rva):
    """RVAs referenced by the instruction at rva: memory operands (rip-relative or absolute RVA disp), call/jmp rel32."""
    insn = next(CS.disasm(img[rva:rva + 16], rva), None)
    if not insn:
        return []
    out = []
    for op in insn.operands:
        if op.type == capstone.x86.X86_OP_IMM and insn.group(capstone.x86.X86_GRP_BRANCH_RELATIVE):
            out.append(op.imm)
        if op.type != capstone.x86.X86_OP_MEM:
            continue
        out.append(insn.address + insn.size + op.mem.disp if op.mem.base == capstone.x86.X86_REG_RIP else op.mem.disp)
    return out


def pattern(sig):
    return re.compile(b"".join(b"." if t == "??" else re.escape(bytes([int(t, 16)])) for t in sig.split()), re.S)


def rows():
    for f in sorted((ROOT / "docs" / "de").glob("map_*.tsv")):
        for ln, line in enumerate(f.read_text(encoding="utf-8").splitlines(), 1):
            if not line.strip() or line.startswith("#") or line.startswith("name\t"):
                continue
            c = line.split("\t")
            yield f.name, ln, (c if len(c) >= 5 else None)


def check(imgs, c):
    """-> (ok, message suffix)"""
    name, kind, rva, sig, off = c[:5]
    rva, off, pat = int(rva, 16), int(off, 0), pattern(sig)
    hits = {k: [m.start() for m in pat.finditer(img)][:3] for k, (img, _) in imgs.items()}
    cur, d1, st = hits.get("current", []), hits.get("day1", []), hits.get("steam", [])
    msg = (f"current={len(cur)}hit{'' if len(cur) != 1 else f' @0x{cur[0] + off:X}'} expect=0x{rva:X} "
           f"day1={len(d1)}hit{'' if len(d1) != 1 else f' @0x{d1[0] + off:X}'} "
           f"steam={len(st)}hit{'' if len(st) != 1 else f' @0x{st[0] + off:X}'}")
    if len(cur) != 1 or cur[0] + off != rva:
        return False, msg
    if "steam" in imgs and len(st) != 1:
        return False, msg + " not unique in the Steam build"
    img, ranges = imgs["current"]
    if kind == "fn" and mid_function(ranges, rva):
        return False, msg + " lands inside a .pdata function"
    if kind == "callsite" and img[rva] != 0xE8:
        return False, msg + f" byte at de_rva is {img[rva]:02X}, not E8"
    if kind == "global_ref":
        g = re.search(r"global=([0-9A-Fa-f]+)", c[5] if len(c) > 5 else "")
        tg = mem_targets(img, rva)
        if not g or int(g.group(1), 16) not in tg:
            return False, msg + f" references {[hex(t) for t in tg]}, notes say global={g.group(1) if g else '?'}"
    return True, msg


def main():
    imgs = {k: image(p) for k, p in EXES.items() if p.exists()}
    out, bad, total, skip = [], 0, 0, 0
    for fname, ln, c in rows():
        total += 1
        if c is None:
            bad += 1; out.append(f"FAIL {fname}:{ln} malformed row"); continue
        if c[3].strip() == "-":
            skip += 1; out.append(f"SKIP {c[0]} [{c[1]}]"); continue
        try:
            ok, msg = check(imgs, c)
        except ValueError as e:
            ok, msg = False, str(e)
        bad += not ok
        out.append(f"{'PASS' if ok else 'FAIL'} {c[0]} [{c[1]}] {msg}")
    out.append(f"{total - bad - skip}/{total - skip} pass, {skip} skipped")
    OUT.write_text("\n".join(out) + "\n", encoding="utf-8")
    print("\n".join(l for l in out if not l.startswith(("PASS", "SKIP"))))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
