#!/usr/bin/env python3
"""Convert a PC DE save (format 41) to Android 1.87 format (35). See android/STORY_PLAN.md.

Only the header and the METADATA block differ in format:
  * header: words at +4, +0x18, +0x30, +0x34 are the format; +8..+0x18 is MD5 of the file with its first 24 bytes zeroed;
  * METADATA: UE chunked zlib (tag 0x9E2A83C1, 128 KiB chunks, level 9) of u32 length + CSV text + NUL. Android's text
    has 5-column locals (no Type/ScopeStart/ScopeEnd; used = 1 when PC's used != 0), other header wording and no
    SyncPoints section. Labels, globals and script tables keep PC's values: the game moves script positions with them.
Usage: pc_save_to_android.py in.sav out.sav     |     pc_save_to_android.py --selftest android.sav
"""
import hashlib, struct, sys, zlib

TAG, CHUNK = 0x9E2A83C1, 0x20000
ANDROID_FORMAT = 35


def blocks(d):
    """[(name, offset)] of the save's named blocks after the 276-byte header area."""
    out, o = [], 0
    names = (b"METADATA", b"SCRIPTS", b"POOLS", b"GARAGES", b"GAMELOGIC", b"PATHS", b"PICKUPS", b"RESTART", b"RADAR",
             b"ZONES", b"GANGS", b"CARGENERATORS", b"PLAYERINFO", b"STATS", b"SETPIECES", b"STREAMING", b"PEDTYPE",
             b"TAGS", b"IPLS", b"SHOPPING", b"GANGWARS", b"STUNTJUMPS", b"ENTRYEXIT", b"RADIO", b"USER_3DMARKERS",
             b"POSTEFFECTS", b"BRIEFS", b"SEARCHLIGHTS")
    o = 276
    for n in names:
        tag = struct.pack("<I", len(n) + 1) + n + b"\0"
        o = d.index(tag, o)
        out.append((n.decode(), o))
        o += len(tag)
    return out


def decompress(blk, o):
    parts = []
    while o < len(blk):
        tag, bs, ct, ut = struct.unpack_from("<QQQQ", blk, o)
        assert tag == TAG and bs == CHUNK, "not a UE compressed chunk"
        n = (ut + bs - 1) // bs
        sizes = [struct.unpack_from("<QQ", blk, o + 32 + 16 * i) for i in range(n)]
        o += 32 + 16 * n
        for c, u in sizes:
            parts.append(zlib.decompress(blk[o:o + c]))
            o += c
    return b"".join(parts)


def compress(data):
    out = []
    for i in range(0, len(data), CHUNK):
        u = data[i:i + CHUNK]
        c = zlib.compress(u, 9)
        out.append(struct.pack("<QQQQQQ", TAG, CHUNK, len(c), len(u), len(c), len(u)) + c)
    return b"".join(out)


def convert_text(text):
    lines = text.split(b"\n")
    out, section = [], None
    for l in lines:
        if l.startswith(b"//SyncPoints"):
            break  # Android has none: the rest of the PC text is that section and the closing NUL
        if l.startswith(b"//"):
            section = l
            if l.startswith(b"//MissionName, VariableName, ArrayCount, Index, Used, Type, ScopeStart"):
                l = b"//MissionName, Variable, Size, Index, used"
            elif l.startswith(b"//MissionName, VariableName, ArrayCount, Index, Used, Type"):
                l = b"//MissionName, VariableName, arrayCount, index, used"
        elif section == b"//MissionName, VariableName, ArrayCount, Index, Used, Type, ScopeStart, ScopeEnd":
            f = l.split(b",")
            l = b",".join(f[:4] + [b"1" if f[4] != b"0" else b"0"])
        out.append(l)
    return b"\n".join(out).rstrip(b"\n") + b"\n\0"


def object_chain(b, extra):
    """(count offset, count) of the object list: u32 n, then n x {handle, model, size 0x58, blob[0x58], PC: +1 byte}."""
    for o in range(10, len(b) - 16):
        n = struct.unpack_from("<I", b, o)[0]
        if not 0 < n < 5000 or struct.unpack_from("<I", b, o + 12)[0] != 0x58:
            continue
        q, ok = o + 4, True
        for _ in range(n):
            if q + 12 > len(b) or struct.unpack_from("<I", b, q + 8)[0] != 0x58:
                ok = False
                break
            q += 12 + 0x58 + extra
        if ok and q == len(b):
            return o, n
    raise ValueError("POOLS: no object list reaching the block's end")


def convert_pools(blk):
    """PC writes one more byte after each ped, vehicle and object save structure (always 0 in the saves compared)."""
    b = bytearray(blk)
    drop = []
    npeds = struct.unpack_from("<I", b, 10)[0]
    if npeds != 1:  # shortcut: the player ped's tail is not parsed, so a second ped's start is unknown; seen only 1
        raise ValueError(f"POOLS: {npeds} peds, only 1 is handled")
    drop.append(30 + struct.unpack_from("<I", b, 26)[0])  # handle, model, type, size, blob
    objects, nobj = object_chain(b, 1)
    # vehicles sit between the ped and the objects: {handle, model 400..611, size 208, blob[208], PC: +1, type's tail}
    vehicles = [k for k in range(drop[0], objects - 12)
                if b[k] and 400 <= struct.unpack_from("<I", b, k + 4)[0] <= 611 and struct.unpack_from("<I", b, k + 8)[0] == 208]
    if vehicles and struct.unpack_from("<I", b, vehicles[0] - 4)[0] != len(vehicles):
        raise ValueError("POOLS: vehicle records do not match their count")
    drop += [k + 12 + 208 for k in vehicles]
    q = objects + 4
    for _ in range(nobj):
        drop.append(q + 12 + 0x58)
        q += 12 + 0x58 + 1
    for k in sorted(drop, reverse=True):
        del b[k]
    assert object_chain(bytes(b), 0)[1] == nobj
    return bytes(b)


def convert(d):
    d = bytearray(d)
    fmt = struct.unpack_from("<I", d, 4)[0]
    if fmt == ANDROID_FORMAT:
        return bytes(d)
    assert fmt == 41 and d[:4] == b"\0\xff\0\xff", "not a PC DE save"
    bl = blocks(d)
    start, end = bl[0][1], bl[1][1]
    blk = bytes(d[start:end])
    head = 4 + len(b"METADATA") + 1  # u32 name length + name, then u32 compressed size
    text = decompress(blk, head + 4)
    n = struct.unpack_from("<I", text)[0]
    assert n == len(text) - 4
    body = convert_text(text[4:])
    packed = compress(struct.pack("<I", len(body)) + body)
    new = blk[:head] + struct.pack("<I", len(packed)) + packed
    d[start:end] = new
    bl = blocks(d)
    pools = [i for i, (n, _) in enumerate(bl) if n == "POOLS"][0]
    ps, pe = bl[pools][1], bl[pools + 1][1]
    d[ps:pe] = convert_pools(bytes(d[ps:pe]))
    for off in (4, 0x18, 0x30, 0x34):  # the file header's format and SIMPLE_VARIABLES' two copies of it
        assert struct.unpack_from("<I", d, off)[0] == 41, f"format word expected at {off:#x}"
        struct.pack_into("<I", d, off, ANDROID_FORMAT)
    # SIMPLE_VARIABLES also names the format as CRC32 of "GTASA<n>" (GetSavedVersionNumber's lookup)
    crc = lambda n: (zlib.crc32(b"GTASA%d" % n) ^ 0xFFFFFFFF) & 0xFFFFFFFF
    at = d.index(struct.pack("<I", crc(41)), 0, 276)
    struct.pack_into("<I", d, at, crc(ANDROID_FORMAT))
    d[8:24] = hashlib.md5(bytes(24) + bytes(d[24:])).digest()
    return bytes(d)


def selftest(path):
    """An Android save's METADATA re-packs to the same bytes and its MD5 checks out."""
    d = open(path, "rb").read()
    bl = blocks(d)
    blk = d[bl[0][1]:bl[1][1]]
    assert compress(decompress(blk, 17)) == blk[17:], "re-pack differs"
    z = bytearray(d)
    z[:24] = bytes(24)
    assert hashlib.md5(z).digest() == d[8:24], "MD5 rule differs"
    print("selftest ok")


if __name__ == "__main__":
    if sys.argv[1] == "--selftest":
        selftest(sys.argv[2])
    else:
        open(sys.argv[2], "wb").write(convert(open(sys.argv[1], "rb").read()))
