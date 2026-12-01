#!/usr/bin/env python3
"""Android ABI audit: every Call<>(DE(X), ...) and HookFn/RedirectCallFn(DE(X), ...) under src/client against the
demangled Android symbol of X's row (src/client/shared/game/de/android/*.inc).

Flags: a row that is still TODO, an argument count that fits neither the symbol's parameters nor parameters + this,
and struct parameters passed by value (AAPCS64 passes them in registers, MSVC by pointer). A flagged line guarded by
#ifdef __ANDROID__ is still listed: the audit reads text, not the preprocessor. Exit code 0 always: it is a worklist.

    python3 tools/android/abi_audit.py [--symbols ~/gtamod/coop-re/android_symbols.txt]
The symbols file has lines `address size mangled<TAB>demangled` (llvm-nm -D --defined-only -S piped through c++filt).
"""
import argparse
import re
import subprocess
from pathlib import Path

OBJDUMP = Path.home() / "Library/Android/sdk/ndk/27.3.13750724/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-objdump"
LIB = Path.home() / "gtamod/device/lib/libUE4.so"
FLOATS = ("float", "double")


def reads_before_write(addr, reg):
    """Does the function at addr read integer argument register `reg` (0..7) before anything writes it?
    A read means the caller must pass it: a member's `this` sits in x0 ahead of the declared parameters."""
    out = subprocess.run([str(OBJDUMP), "-d", "--no-show-raw-insn", f"--start-address={addr}", f"--stop-address={addr + 160}", str(LIB)],
                         capture_output=True, text=True).stdout
    r = rf"\b[xw]{reg}\b"
    for line in out.splitlines():
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        op, args = parts[1].strip(), parts[2].split("//")[0]
        if op in ("bl", "b", "ret", "br", "blr") or op.startswith("b."):
            return False  # a call or branch before any use: not decided, taken as unused
        ops = [a.strip() for a in re.split(r",(?![^\[]*\])", args)]
        if not ops or not ops[0]:
            continue
        stores = op.startswith(("st", "stp", "stur", "str"))
        dest, srcs = (None, ops) if stores else (ops[0], ops[1:])
        if op in ("ldp", "ldnp"):
            dest, srcs = ops[0] + " " + ops[1], ops[2:]
        if any(re.search(r, s) for s in srcs):
            return True
        if dest and re.search(r, dest):
            return False
    return False

ROOT = Path(__file__).resolve().parent.parent.parent
BYVAL = re.compile(r"(C|Rw|F|t)\w+")  # a class type with no * or &


def split_args(s):
    out, depth, cur = [], 0, ""
    for ch in s.replace("->", "."):  # the > of -> closes nothing
        depth += ch in "(<[{"
        depth -= ch in ")>]}"
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def params_of(sig):
    p = split_args(sig[sig.index("(") + 1:sig.rindex(")")])
    return [] if p in ([], ["void"]) else p


def check(sig, argc, addr=None):
    """Problems of a call or detour with argc arguments against the demangled signature."""
    if "(" not in sig:
        return ["not a function symbol"]
    p = params_of(sig)
    member = "::" in sig.split("(")[0]
    out = []
    if argc is not None and argc not in ((len(p), len(p) + 1) if member else (len(p),)):
        out.append(f"argc {argc}, android {len(p)}{' (+this)' if member else ''}")
    elif member and argc == len(p) and addr is not None:  # static or member? the code tells: one more int register read
        ints = sum(1 for x in p if x not in FLOATS)
        if ints < 8 and reads_before_write(addr, ints):
            out.append(f"called without `this`: the android function reads x{ints} (int params {ints})")
    byval = [x for x in p if BYVAL.fullmatch(x)]
    if byval:
        out.append("by value: " + ", ".join(byval))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--symbols", default=str(Path.home() / "gtamod/coop-re/android_symbols.txt"))
    a = ap.parse_args()
    rows = {}
    for f in (ROOT / "src/client/shared/game/de/android").glob("*.inc"):
        for m in re.finditer(r'^A_(?:ROW|NEW)\((\w+), "([^"]+)"', f.read_text(), re.M):
            rows[m.group(1)] = m.group(2)
    want = set(rows.values())
    dem, addrs = {}, {}
    with open(a.symbols, errors="replace") as fh:
        for line in fh:
            head, _, d = line.rstrip("\n").partition("\t")
            m = head.split(" ")[-1]
            if m in want:
                dem[m] = d
                addrs[m] = int(head.split(" ")[0], 16)
    n = 0
    for f in sorted((ROOT / "src/client").rglob("*.cpp")):
        s = f.read_text(errors="replace")
        rel = f.relative_to(ROOT)
        for m in re.finditer(r"Call<[^;(]*>\(\s*DE\((\w+)\)", s):
            i = j = m.end()
            depth = 1
            while depth and j < len(s):
                depth += s[j] == "("
                depth -= s[j] == ")"
                j += 1
            argc = len(split_args(s[i:j - 1].lstrip(",")))
            probs = check(dem.get(rows[m.group(1)], ""), argc, addrs.get(rows[m.group(1)])) if m.group(1) in rows else ["row is TODO"]
            if probs:
                n += 1
                print(f"{rel}:{s.count(chr(10), 0, m.start()) + 1} call {m.group(1)}: {'; '.join(probs)} | "
                      f"{dem.get(rows.get(m.group(1), ''), '')}")
        for m in re.finditer(r"(HookFn|RedirectCallFn)\(\s*DE\((\w+)\)\s*,\s*&?(\w+)", s):
            kind, idn, det = m.groups()
            if idn not in rows:
                probs = ["row is TODO"]
            elif kind == "RedirectCallFn":
                continue  # a call site: the detour has the callee's signature, checked by hand
            else:
                d = re.search(r"\n[\w:\*& <>,]+?\b" + re.escape(det) + r"\(([^)]*)\)\s*\{", s)
                probs = check(dem.get(rows[idn], ""), len(params_of(f"({d.group(1)})")) if d else None)
            if probs:
                n += 1
                print(f"{rel}:{s.count(chr(10), 0, m.start()) + 1} hook {idn}: {'; '.join(probs)} | "
                      f"{dem.get(rows.get(idn, ''), '')}")
    print(f"{n} flagged")


if __name__ == "__main__":
    assert split_args("a, f(b, c), d<e, f>") == ["a", "f(b, c)", "d<e, f>"]
    assert check("CFont::SetColor(CRGBA)", 1) == ["by value: CRGBA"]
    assert check("CStreaming::LoadAllRequestedModels(bool)", 0) == ["argc 0, android 1 (+this)"]
    assert check("CWorld::Add(CEntity*)", 1) == []
    assert len(split_args("ped->RwObject(), 1, 2")) == 3
    main()
