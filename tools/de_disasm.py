r"""Ad-hoc disassembly of a known-VA function in the DE exe without an IDB.

Windows PE tools chain uses .pdata RUNTIME_FUNCTION to find the function bounds of any VA, so we
need no function_start heuristics: `py -3.12 tools/de_disasm.py <exe> <VA> [VA...] > out.txt`.
Call targets, rip-relative globals and known-name globals are annotated. Read-only.

Requires: pip install capstone pefile.
"""
import sys

import capstone
import pefile

BASE = 0x140000000

# known names from docs/de/de_core_probe.md (current-build addresses; disasm tool annotates these only)
GLOBAL_NAMES = {
    0x1453EA730: "CWorld::Players",
    0x1453EA8F0: "CWorld::Players[1]",
    0x14521E79A: "CWorld::PlayerInFocus",
    0x1453E7820: "Pads[0]",
    0x1453E79A8: "Pads[1]",
    0x14572A598: "CPools::ms_pPedPool",
    0x14572A590: "CPools::ms_pVehiclePool",
    0x14572A520: "CPools::ms_pPedIntelligencePool",
    0x1456221D0: "CPedGroups[0]",
    0x14523AB78: "CPedGroups::active",
    0x145724750: "g_singleton (Gameface)",
    0x145725108: "UE input devices",
    0x145725128: "UE input mode idx",
    0x1457E9B80: "UE mouse-look state",
    0x1452397F8: "CTimer::m_snTimeInMilliseconds",
    0x14523944C: "CTimer time-step float",
    0x1451BDAE0: "CTheScripts::ScriptSpace",
    0x145211F90: "CTheScripts::ScriptParams",
    0x144306BB0: "opcode handler table",
    0x1451AF0D8: "cutscene time",
    0x1453BF960: "UE cutscene hash map",
    0x1454297C0: "ms_RadarTrace",
    0x145241FE0: "ms_modelInfoPtrs",
    0x14521A948: "negative model table",
}
FUNC_NAMES = {
    0x141146380: "CGame::Process",
    0x14124D660: "CPlayerPed::ProcessControl",
    0x14121C7D0: "CPed::ProcessControl_body",
    0x14116EF00: "FindPlayerPed",
    0x141103410: "CPad::GetPad (inlined helper)",
    0x141153770: "CPad::UpdatePads",
    0x141153ED0: "CPad::Update",
    0x14115532E0: "CPad::ReconcileTwoControllersInput",
    0x140C171B0: "CPad::UE_look_pump",
    0x141159800: "CPad getter",
    0x14115AAF0: "CPad getter",
    0x14115B070: "CPad getter",
    0x141155970: "CPad stick getter",
    0x141158830: "CPad getter",
    0x1411579D0: "CPad getter",
    0x141157420: "CPad getter",
    0x1411572B0: "CPad getter",
    0x141157BB0: "CPad getter",
    0x141157230: "CPad getter",
    0x1410B54E0: "opcode group handler (CREATE_PLAYER=0x53)",
    0x141039940: "CClothes::RebuildPlayer",
    0x141221500: "GiveWeapon(ped,type,ammo)",
    0x1412217D0: "SetWeapon(ped,slot)",
}


def load_pdata(exe):
    """Return the sorted list of (start_rva, size) RUNTIME_FUNCTION entries in .pdata."""
    sec = next(s for s in exe.sections if b".pdata" in s.Name)
    data = exe.get_memory_mapped_image()[sec.VirtualAddress: sec.VirtualAddress + sec.Misc_VirtualSize]
    out = []
    for i in range(0, len(data) - 11, 12):
        a, b = int.from_bytes(data[i:i + 4], "little"), int.from_bytes(data[i + 4:i + 8], "little")
        if a == b == 0 or a < 0x1000 or a > b:
            continue
        out.append((a, b - a))
    return out


def find_fn(rdata, rva):
    lo, hi = 0, len(rdata) - 1
    while lo <= hi:
        m = (lo + hi) // 2
        s, n = rdata[m]
        if rva < s:
            hi = m - 1
        elif rva >= s + n:
            lo = m + 1
        else:
            return s, n
    return None


def label(va):
    fn = FUNC_NAMES.get(va)
    if fn:
        return "%s (%X)" % (fn, va)
    gl = GLOBAL_NAMES.get(va)
    if gl:
        return "%s [%s]" % (gl, hex(va))
    return hex(va)


def disasm(mem, rva, out):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    code = memory(mem, rva)
    for ins in md.disasm(code, rva):
        va = BASE + ins.address
        sb = "%X  %-8s %s" % (va, ins.mnemonic, ins.op_str)
        extra = []
        for opnd in ins.operands:
            if opnd.type == capstone.x86.X86_OP_MEM and opnd.mem.base == capstone.x86.X86_REG_RIP:
                extra.append("[%s]" % label(va + ins.size + opnd.mem.disp))
            if ins.mnemonic in ("call", "jmp") and opnd.type == capstone.x86.X86_OP_IMM:
                extra.append("-> %s" % label(BASE + opnd.imm))
        out.write(sb + ("   ; " + ", ".join(extra) if extra else "") + "\n")


def memory(mem, rva):
    return mem[rva: rva + min(0x4000, len(mem) - rva)]


def main():
    path = sys.argv[1]
    mem = None
    try:
        pe = pefile.PE(path, fast_load=True)
        mem = pe.get_memory_mapped_image()
        pdata = load_pdata(pe)
    except OSError as e:
        sys.exit("open failed: %s" % e)
    for arg in sys.argv[2:]:
        # form VA@END: dump every .pdata chunk starting in [VA, END) (big functions are chunked)
        if "@" in arg:
            lo, hi = (int(x, 16) for x in arg.split("@", 1))
            lo -= BASE
            hi -= BASE
            dumped = 0
            for s, n in sorted(pdata):
                if lo <= s < hi:
                    print("=== chunk %X..%X (%d bytes) — in range %X@%X" % (
                        BASE + s, BASE + s + n, n, BASE + lo, BASE + hi))
                    disasm(mem, s, sys.stdout)
                    dumped += 1
            print("(chunks dumped: %d)\n" % dumped)
            continue
        va = int(arg, 16) if arg.lower().startswith("0x") else int(arg, 0)
        rva = va - BASE
        fn = find_fn(pdata, rva)
        if not fn:
            print("!! %X: not in .pdata, dumping 64 bytes raw" % va)
            print("%X  %s" % (va, mem[rva:rva + 64].hex()))
            continue
        s, n = fn
        print("=== func %X..%X (%d bytes) target %X %s" % (
            BASE + s, BASE + s + n, n, va, "" if rva == s else "[MID-FUNCTION]"))
        disasm(mem, s, sys.stdout)
        print()


if __name__ == "__main__":
    main()
