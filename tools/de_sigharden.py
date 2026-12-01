#!/usr/bin/env python3
"""Rewrite docs/de/map_*.tsv sigs so they resolve in both builds of SanAndreas.exe (Rockstar Launcher = current, Steam).

Build-specific bytes become ??: rel8/rel32 branch and call targets, rip-relative disp32, image-RVA disp32 (non-rip,
>= 0x10000), large imm32/imm64. Struct offsets (small disps) stay literal: the mod depends on those layouts anyway.
A row whose sig is unique in both exes is kept. Otherwise:
  1. direct: the sig is rebuilt from whole instructions at its start, growing until unique in both;
  2. xref: when the code at the row differs in Steam or has a twin (identical getters), the target is reached through
     another instruction that references it (call rel32 for a fn, rip/image disp for a global). The row becomes a
     global_ref on that instruction (the runtime follows its disp/rel32) with notes global=<target>. A pick needs a
     second xref that lands on the same Steam target, unless it is the only one.

    python tools/de_sigharden.py [map_x.tsv ...]   then   python tools/de_sigcheck.py && python tools/build.py --arch x64 client
(file names: rewrite only those maps; agents working in parallel each pass their own map so no one rewrites another's rows)
"""
import re
import struct
import sys
from collections import Counter
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capstone
from de_sigcheck import CS, EXES, ROOT, image

MAX_LEN = 96
MAX_BACK = 6  # instructions before the referencing one a sig may start at


def masked(insn):
    """insn bytes as sig tokens with the build-specific fields wildcarded"""
    wild = set()
    if insn.disp_size == 4:
        rip = any(op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP for op in insn.operands)
        big = any(op.type == capstone.x86.X86_OP_MEM and abs(op.mem.disp) >= 0x10000 for op in insn.operands)
        if rip or big:
            wild.update(range(insn.disp_offset, insn.disp_offset + 4))
    if insn.imm_size:
        imm = next((op.imm for op in insn.operands if op.type == capstone.x86.X86_OP_IMM), 0)
        if insn.group(capstone.x86.X86_GRP_BRANCH_RELATIVE) or (insn.imm_size >= 4 and abs(imm) >= 0x10000):
            wild.update(range(insn.imm_offset, insn.imm_offset + insn.imm_size))
    return ["??" if i in wild else f"{b:02X}" for i, b in enumerate(insn.bytes)]


class Exe:
    def __init__(self, path):
        self.img, self.pdata = image(path)
        raw = path.read_bytes()
        pe = struct.unpack_from("<I", raw, 0x3C)[0]
        nsec, optsz = struct.unpack_from("<H", raw, pe + 6)[0], struct.unpack_from("<H", raw, pe + 20)[0]
        self.code = []
        for i in range(nsec):
            s = pe + 24 + optsz + 40 * i
            vsz, va = struct.unpack_from("<II", raw, s + 8)
            if struct.unpack_from("<I", raw, s + 36)[0] & 0x20000000:
                self.code.append((va, va + vsz))
        self.starts = [b for b, _ in self.pdata]

    def hits(self, sig, limit=2):
        """match starts of sig in the code sections (at most limit)"""
        toks = sig.split()
        lits = [(i, int(t, 16)) for i, t in enumerate(toks) if t != "??"]
        best, run, s = (0, 0), [], None  # longest literal run as the find anchor
        for i, t in enumerate(toks + ["??"]):
            if t != "??":
                s = i if s is None else s
            elif s is not None:
                best = max(best, (i - s, s), key=lambda x: x[0])
                s = None
        alen, aoff = best
        anchor = bytes(int(t, 16) for t in toks[aoff:aoff + alen])
        out, img = [], self.img
        for b, e in self.code:
            p = img.find(anchor, b + aoff, e)
            while p != -1:
                st = p - aoff
                if st + len(toks) <= e and all(img[st + i] == v for i, v in lits):
                    out.append(st)
                    if len(out) >= limit:
                        return out
                p = img.find(anchor, p + 1, e)
        return out

    def insns(self, rva):
        """the instructions of the .pdata function containing rva"""
        import bisect
        k = bisect.bisect_right(self.starts, rva) - 1
        if k < 0 or not self.pdata[k][0] <= rva < self.pdata[k][1]:
            return []
        b, e = self.pdata[k]
        return list(CS.disasm(self.img[b:e], b))

    def xrefs(self, target):
        """addresses of instructions whose rip disp / rel32 / image-RVA disp32 reaches target"""
        found = set()
        for b, e in self.code:
            seg = np.frombuffer(self.img, dtype=np.uint8, count=e - b, offset=b)
            for sh in range(4):
                n = (len(seg) - sh) // 4
                v = seg[sh:sh + 4 * n].view("<i4").astype(np.int64)
                pos = b + sh + 4 * np.arange(n, dtype=np.int64)
                for tail in (0, 1, 2, 4):  # bytes of imm after the disp
                    found.update((pos[pos + 4 + tail + v == target]).tolist())
                found.update(pos[v == target].tolist())
        out = set()
        for p in found:
            for insn in self.insns(p):
                if insn.address <= p < insn.address + insn.size:
                    if reach(insn) == target:
                        out.add(insn.address)
                    break
        return sorted(out)


def reach(insn):
    """the rva an instruction's rip disp / rel32 / image disp32 reaches, else None"""
    for op in insn.operands:
        if op.type == capstone.x86.X86_OP_MEM and insn.disp_size == 4:
            return insn.address + insn.size + op.mem.disp if op.mem.base == capstone.x86.X86_REG_RIP else op.mem.disp
        if op.type == capstone.x86.X86_OP_IMM and insn.group(capstone.x86.X86_GRP_BRANCH_RELATIVE):
            return op.imm
    return None


def grow(cur, steam, start, need_end):
    """masked sig from start, grown by instructions until unique in both exes, or None"""
    toks = []
    for insn in CS.disasm(cur.img[start:start + MAX_LEN + 16], start):
        toks += masked(insn)
        if len(toks) > MAX_LEN:
            return None
        sig = " ".join(toks)
        if start + len(toks) >= need_end and len(toks) >= 8 and cur.hits(sig) == [start] and len(steam.hits(sig)) == 1:
            return sig
    return None


def masked_ok(cur, start, toks):
    """every build-specific byte of the instructions the sig covers is ?? (literal rel32/disp/address = fragile)"""
    want = []
    for insn in CS.disasm(cur.img[start:start + len(toks) + 16], start):
        want += masked(insn)
        if len(want) >= len(toks):
            break
    return all(w != "??" or t == "??" for w, t in zip(want, toks))



def via_xref(cur, steam, target):
    """(sig, sig_off, insn rva, steam target, agreeing xrefs) through a referencing instruction, or None"""
    picks = []
    for a in cur.xrefs(target):
        body = cur.insns(a)
        idx = next(i for i, x in enumerate(body) if x.address == a)
        for back in range(min(MAX_BACK, idx) + 1):
            start = body[idx - back].address
            sig = grow(cur, steam, start, a + body[idx].size)
            if sig:
                s = steam.hits(sig)[0] + (a - start)
                si = next(CS.disasm(steam.img[s:s + 16], s), None)
                picks.append((sig, a - start, a, reach(si) if si else None))
                break
    if not picks:
        return None
    votes = Counter(p[3] for p in picks if p[3] is not None)
    if not votes:
        return None
    st_target, n = votes.most_common(1)[0]
    if n < 2 and len(picks) > 1:
        return None  # xrefs disagree on the Steam address: no safe pick
    sig, off, a, _ = next(p for p in picks if p[3] == st_target)
    return sig, off, a, st_target, n


def main():
    cur, steam = Exe(EXES["current"]), Exe(EXES["steam"])
    stats = Counter()
    only = set(sys.argv[1:])
    for f in sorted((ROOT / "docs" / "de").glob("map_*.tsv")):
        if only and f.name not in only:
            continue
        lines = f.read_text(encoding="utf-8").splitlines()
        for i, line in enumerate(lines):
            c = line.split("\t")
            if line.startswith(("#", "name\t")) or len(c) < 5 or c[3].strip() == "-":
                continue
            stats["rows"] += 1
            name, kind, rva, old, off = c[0], c[1], int(c[2], 16), c[3].strip(), int(c[4], 0)
            start = rva - off
            if cur.hits(old) == [start] and len(steam.hits(old)) == 1 and masked_ok(cur, start, old.split()):
                stats["kept"] += 1
                continue
            sig = grow(cur, steam, start, rva + 1)
            if sig:
                c[3] = sig
                stats["direct"] += 1
            else:
                notes = c[5] if len(c) > 5 else ""
                g = re.search(r"global=([0-9A-Fa-f]+)", notes)
                target = rva if kind == "fn" else int(g.group(1), 16) if g and kind == "global_ref" else None
                r = via_xref(cur, steam, target) if target is not None else None
                if not r:
                    stats["failed"] += 1
                    print(f"FAIL {f.name}:{i + 1} {name}: no sig unique in both builds")
                    continue
                sig, soff, a, st_target, n = r
                if kind == "fn":
                    notes = f"via call at {a:X}: {notes} global={target:X}"
                c[1:5] = ["global_ref", f"{a:X}", sig, str(soff)]
                c[5:] = [notes]
                stats["xref"] += 1
                print(f"xref {name}: via {a:X} (+{soff}) -> steam {st_target:X} ({n} xrefs agree)")
            lines[i] = "\t".join(c)
        f.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(dict(stats))


if __name__ == "__main__":
    main()
