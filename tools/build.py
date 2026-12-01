#!/usr/bin/env python3
"""
SA:COOP build script (llvm-mingw; i686 by default, x64 with --arch x64).

    python tools/build.py              build everything (release, i686)
    python tools/build.py client       build only coop.dll (x64: coop.asi)
    python tools/build.py --debug      build with -O0
    python tools/build.py --arch x64   build common + server + the ported part of the client for x86_64 (build/release-x64)
    python tools/build.py --arch x64 --compile-only src/client/foo/Bar.cpp ...   compile just those files (slice check)
    python tools/build.py --clean      remove the build output (build/{release,debug}[-x64])
    python tools/build.py dist         build everything and assemble dist/ (ready-to-play package, i686 only)
    python tools/build.py --with DIR   also compile the .cpp files of DIR into coop.dll (the test bot)

The toolchain is expected in toolchain/llvm-mingw (see tools/get-toolchain.ps1).
"""
import argparse
import concurrent.futures as futures
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TC = ROOT / "toolchain" / "llvm-mingw" / "bin"
BUILD = ROOT / "build"

# minhook's HDE decoder must match the target: MinHook picks the decoder by the arch macro.
ARCHS = {
    "i686": {"prefix": "i686-w64-mingw32", "cflags": ["-m32", "-march=i686"], "ldflags": ["-m32"], "hde": "hde32.c"},
    "x64": {"prefix": "x86_64-w64-mingw32", "cflags": ["-m64"], "ldflags": ["-m64"], "hde": "hde64.c"},
}

COMMON_DEFS = ["-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-D_WIN32_WINNT=0x0601", "-D_CRT_SECURE_NO_WARNINGS"]
WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers",
        "-Wno-invalid-offsetof", "-Wno-unused-function"]


def lib(name, sources, includes=(), defines=(), cflags=()):
    return {"name": name, "kind": "objs", "sources": sources, "includes": list(includes),
            "defines": list(defines), "cflags": list(cflags)}


def glob(base, *patterns):  # *_android.cpp / *_posix.cpp belong to the Android and POSIX builds (android/, tools/posix/)
    out = []
    for p in patterns:
        out += sorted(str(x.relative_to(ROOT)).replace("\\", "/") for x in (ROOT / base).glob(p)
                      if not x.stem.endswith(("_android", "_posix")))
    return out


def tool(arch, name):  # name: clang, clang++ or windres (no .exe on a macOS/Linux llvm-mingw)
    return TC / f"{ARCHS[arch]['prefix']}-{name}{'.exe' if os.name == 'nt' else ''}"


def out_dir(arch, debug):  # build/release, build/debug-x64, ...
    return BUILD / (("debug" if debug else "release") + ("" if arch == "i686" else f"-{arch}"))


ENET = lib("enet", [f"third_party/enet/{f}.c" for f in
                    ("callbacks", "compress", "host", "list", "packet", "peer", "protocol", "win32")],
           includes=["third_party/enet/include"], cflags=["-w"])


def minhook(arch):
    return lib("minhook", ["third_party/minhook/src/buffer.c", "third_party/minhook/src/hook.c",
                           "third_party/minhook/src/trampoline.c", f"third_party/minhook/src/hde/{ARCHS[arch]['hde']}"],
               includes=["third_party/minhook/include"], cflags=["-w"])

COMMON_INC = ["src", "third_party/enet/include"]  # src/common: code of all three binaries


# x64 (Definitive Edition) client manifest: ported code only. Un-ported code is ABSENT from the binary (never stubbed);
# a slice adds its paths here once it compiles on x64. Directories are compiled recursively.
# Not listed on purpose: slices not ported yet.
X64_CLIENT = [
    "src/client/app/entry", "src/client/app/core/Core.cpp", "src/client/app/crash-handler", "src/client/app/diagnostics",
    "src/client/shared/lib", "src/client/shared/game/de", "src/client/shared/game/Game.cpp", "src/client/shared/game/Script.cpp", "src/client/shared/config", "src/client/shared/api",
    "src/client/shared/ui/renderer",
    "src/client/shared/ui/chat", "src/client/shared/ui/widgets", "src/client/shared/ui/input", "src/client/pages/connect-menu", "src/client/pages/players-menu", "src/client/features/money", "src/client/widgets/overlay",  # UIWidgets
    "src/client/entities/player",  # Players
    "src/client/features/teleport",  # Players 0.3.2
    "src/client/features/shots",  # Shots 0.3.2
    "src/client/entities/session",  # SessionSave
    "src/client/entities/vehicle",  # Vehicles
    "src/client/entities/ped", "src/client/features/population",  # Peds
    "src/client/features/story/missions", "src/client/features/story/mission-speech", "src/client/features/progress", "src/client/features/mission-objects",  # Missions
    "src/client/features/story/jobs", "src/client/features/story/courier", "src/client/features/story/contest",  # Story 0.3.2 S5a
    "src/client/features/story/minigames", "src/client/features/story/pool",  # Story 0.3.2 S5b
    "src/client/features/story/cutscene-partner", "src/client/features/story/cutscene-clips",  # Cutscenes
    "src/client/features/time-weather", "src/client/features/zones", "src/client/features/waypoint", "src/client/features/entrances", "src/client/features/cheats", "src/client/features/garages", "src/client/features/pickups", "src/client/features/property",  # WorldA
    "src/client/features/ped-speech", "src/client/features/voice", "src/client/features/anims", "src/client/features/trains",  # WorldB2
    "src/client/features/fire", "src/client/features/damage", "src/client/features/world-objects", "src/client/features/props",  # WorldB1
    "src/client/app/patches",  # Patches
    "src/client/pages/anims-menu", "src/client/features/weapon-gift", "src/client/features/radio",  # 0.3.3
    "src/client/features/story/mission-rules", "src/client/features/story/exports", "src/client/features/story/race", "src/client/features/story/rc-toys",  # 0.3.3
]


def x64_client_sources():
    out = []
    for p in X64_CLIENT:
        out += [p] if p.endswith(".cpp") else glob(p, "**/*.cpp")
    return out


def gen_addresses():
    """docs/de/map_*.tsv -> Addresses.inc (needs capstone; without it the committed table is used)."""
    sys.path.insert(0, str(ROOT / "tools"))
    try:
        import gen_addresses as g
    except ImportError as e:
        print(f"gen_addresses skipped ({e}): using the committed Addresses.inc")
        return True
    return g.main() == 0


def targets(arch, extra=()):
    common = lib("common", glob("src/common", "**/*.cpp"), includes=COMMON_INC)
    client = {
        "name": "client", "kind": "dll", "out": "coop.dll",
        "sources": glob("src/client", "**/*.cpp") + list(extra),
        "rc": glob("src/client", "*.rc"),
        "includes": COMMON_INC + ["src/client", "third_party/minhook/include"],
        "defines": ["-DCOOP_CLIENT"], "cflags": [],
        "deps": [common, ENET, minhook(arch)],
        "libs": ["-lws2_32", "-lwinmm", "-lgdi32", "-luser32", "-lkernel32", "-lole32", "-loleaut32", "-lshell32", "-luuid",
                 "-ldbghelp", "-lwinhttp"],
    }
    server = {
        "name": "server", "kind": "exe", "out": "coop-server.exe",
        "sources": glob("src/server", "**/*.cpp"),
        "rc": glob("src/server", "*.rc"),
        "includes": COMMON_INC + ["src/server"],
        "defines": ["-DCOOP_SERVER"], "cflags": [],
        "deps": [common, ENET],
        "libs": ["-lws2_32", "-lwinmm", "-lwinhttp", "-lbcrypt"],
        "ldflags": ["-municode"],
    }
    # vorbisFile.dll: ASI loader for a game that has none (installed by "install.bat" of the package)
    loader = {
        "name": "loader", "kind": "dll", "out": "vorbisFile.dll",
        "sources": glob("src/loader", "**/*.cpp"),
        "includes": ["src"], "defines": [], "cflags": [], "deps": [],
        "libs": ["-lkernel32", "-luser32"],
        "ldflags": [str(ROOT / "src" / "loader" / "app" / "entry" / "vorbisFile.def")],
    }
    if arch == "x64":  # the loader only serves the 1.0 game: DE has Ultimate ASI Loader (version.dll), coop.asi goes in Win64
        client["out"] = "coop.asi"
        client["sources"] = x64_client_sources() + list(extra)
        return {"common": common, "client": client, "server": server}
    return {"common": common, "client": client, "server": server, "loader": loader}


def parse_depfile(text: str):
    """Parse a make-style dependency file. Handles 'E:/' drive colons and '\\ ' escaped spaces."""
    text = text.replace("\\\r\n", " ").replace("\\\n", " ")
    m = re.search(r":\s", text)  # the rule separator is a colon followed by whitespace
    if not m:
        return []
    body = text[m.end():]
    files, cur, i = [], "", 0
    while i < len(body):
        c = body[i]
        if c == "\\" and i + 1 < len(body) and body[i + 1] == " ":
            cur += " "
            i += 2
            continue
        if c.isspace():
            if cur:
                files.append(cur)
                cur = ""
        else:
            cur += c
        i += 1
    if cur:
        files.append(cur)
    return files


def needs_rebuild(obj: Path, dep: Path, src: Path) -> bool:
    if not obj.exists() or not dep.exists():
        return True
    t = obj.stat().st_mtime
    if src.stat().st_mtime > t:
        return True
    for f in parse_depfile(dep.read_text(errors="ignore")):
        fp = Path(f)
        if not fp.is_absolute():
            fp = ROOT / fp
        try:
            if fp.stat().st_mtime > t:
                return True
        except OSError:
            return True
    return False


def compile_one(src, obj, flags, compiler):
    obj.parent.mkdir(parents=True, exist_ok=True)
    dep = obj.with_suffix(".d")
    cmd = [str(compiler)] + flags + ["-MMD", "-MF", str(dep), "-c", str(ROOT / src), "-o", str(obj)]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    return src, r.returncode, (r.stdout + r.stderr).strip(), cmd


def build_flags(t, arch, debug):
    opt = ["-O0", "-g"] if debug else ["-O2", "-g"]
    inc = [f"-I{ROOT / i}" for i in t["includes"]]
    return opt + ["-gcodeview"] + ARCHS[arch]["cflags"] + ["-mfpmath=sse", "-msse2", "-fno-strict-aliasing",
                  "-ffunction-sections", "-fdata-sections"] + COMMON_DEFS + t.get("defines", []) + inc + t.get("cflags", [])


def compile_target(t, arch, debug, pool, compdb):
    cc, cxx = tool(arch, "clang"), tool(arch, "clang++")
    flags_c = build_flags(t, arch, debug) + ["-std=c11"] + (["-w"] if "-w" in t.get("cflags", []) else WARN)
    flags_cpp = build_flags(t, arch, debug) + ["-std=c++20"] + WARN
    objdir = out_dir(arch, debug) / "obj" / t["name"]
    jobs, objs = [], []
    for src in t["sources"]:
        is_c = src.endswith(".c")
        obj = objdir / (re.sub(r"[\\/:\s]+", "_", src).rsplit(".", 1)[0] + ".o")
        objs.append(obj)
        flags = flags_c if is_c else flags_cpp
        compiler = cc if is_c else cxx
        compdb.append({"directory": str(ROOT), "file": str(ROOT / src),
                       "arguments": [str(compiler)] + flags + ["-c", str(ROOT / src)]})
        if needs_rebuild(obj, obj.with_suffix(".d"), ROOT / src):
            jobs.append(pool.submit(compile_one, src, obj, flags, compiler))
    ok = True
    for j in jobs:
        src, rc, out, cmd = j.result()
        status = "ok" if rc == 0 else "FAILED"
        print(f"  [{t['name']}] {src} {status}")
        if out:
            print(out)
        if rc != 0:
            ok = False
    return ok, objs


def file_version():
    """COOP_VERSION_STR of Version.h as the four numbers of a version resource: "0.2.7" -> "0,2,7,0"."""
    text = (ROOT / "src" / "common" / "config" / "version" / "Version.h").read_text(encoding="utf-8")
    nums = re.search(r'#define\s+COOP_VERSION_STR\s+"([\d.]+)"', text).group(1).split(".")
    return ",".join((nums + ["0"] * 4)[:4])


def link_target(t, arch, debug, objs, dep_objs):
    outdir = out_dir(arch, debug) / "bin"
    outdir.mkdir(parents=True, exist_ok=True)
    out = outdir / t["out"]
    res_objs = []
    for rc in t.get("rc", []):
        res = out_dir(arch, debug) / "obj" / t["name"] / (Path(rc).stem + ".res.o")
        res.parent.mkdir(parents=True, exist_ok=True)
        r = subprocess.run([str(tool(arch, "windres")), "-I", str(ROOT / "src"), "-D", f"COOP_FILEVERSION={file_version()}",
                            str(ROOT / rc), "-O", "coff", "-o", str(res)], cwd=ROOT, capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stdout + r.stderr)
            return False
        res_objs.append(res)
    all_objs = objs + dep_objs + res_objs
    newest = max((o.stat().st_mtime for o in all_objs), default=0)
    listing = out.with_name(out.name + ".objs")  # what it was linked from: a build --with and one without differ
    linked = "\n".join(sorted(str(o) for o in all_objs))
    if out.exists() and out.stat().st_mtime >= newest and listing.exists() and listing.read_text() == linked:
        return True
    pdb = out.with_suffix(".pdb")
    cmd = [str(tool(arch, "clang++")), *ARCHS[arch]["ldflags"], "-static", "-g", "-gcodeview", f"-Wl,--pdb={pdb}", "-Wl,--gc-sections",
           "-o", str(out)] + t.get("ldflags", []) + [str(o) for o in all_objs] + t["libs"]
    if t["kind"] == "dll":
        cmd.insert(1, "-shared")
    if t.get("gui"):
        cmd.insert(1, "-mwindows")
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
        print(f"  [{t['name']}] link FAILED")
        return False
    listing.write_text(linked)
    print(f"  [{t['name']}] -> {out.relative_to(ROOT)}")
    return True


def assemble_dist(debug):
    """dist/SA-COOP mirrors the install layout (copied over the game folder) + a zip of it."""
    src = out_dir("i686", debug) / "bin"
    dist = ROOT / "dist" / "SA-COOP"
    shutil.rmtree(dist, ignore_errors=True)
    (dist / "coop").mkdir(parents=True)
    shutil.copy2(src / "coop.dll", dist / "coop.asi")  # any ASI loader picks up *.asi
    for name in ("coop.pdb", "coop-server.exe"):
        if (src / name).exists():
            shutil.copy2(src / name, dist / "coop" / name)
    (dist / "coop" / "loader").mkdir()
    shutil.copy2(src / "vorbisFile.dll", dist / "coop" / "loader" / "vorbisFile.dll")  # install.bat puts it in place
    for f in (ROOT / "package").rglob("*"):
        if f.is_file():
            dst = dist / f.relative_to(ROOT / "package")
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(f, dst)
    licenses = dist / "coop" / "licenses"  # the binaries carry ENet and MinHook: their notices go along
    licenses.mkdir()
    shutil.copy2(ROOT / "LICENSE", licenses / "SA-COOP.txt")
    shutil.copy2(ROOT / "third_party" / "enet" / "LICENSE", licenses / "ENet.txt")
    shutil.copy2(ROOT / "third_party" / "minhook" / "LICENSE.txt", licenses / "MinHook.txt")
    shutil.copy2(ROOT / "third_party" / "fontawesome" / "LICENSE.txt", licenses / "FontAwesome.txt")  # the microphone icon
    archive = shutil.make_archive(str(ROOT / "dist" / "SA-COOP"), "zip", dist)
    print(f"dist assembled in {dist.relative_to(ROOT)} and {Path(archive).relative_to(ROOT)}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("what", nargs="*", default=[])
    ap.add_argument("--arch", choices=list(ARCHS), default="i686")
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--clean", action="store_true")
    ap.add_argument("--with", dest="extra", action="append", default=[], metavar="DIR")
    ap.add_argument("--compile-only", nargs="+", metavar="CPP", help="compile just these .cpp files (no link, last option)")
    args = ap.parse_args()
    if args.clean:
        for arch in ARCHS:  # only the output: build/ may hold other local folders
            for debug in (False, True):
                shutil.rmtree(out_dir(arch, debug), ignore_errors=True)
        print("cleaned")
        return 0
    if "dist" in args.what and args.arch != "i686":
        print("dist is i686 only: the x64 client is not ported yet")
        return 1
    if not tool(args.arch, "clang++").exists():
        print(f"toolchain not found: {tool(args.arch, 'clang++')}\nrun: powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1")
        return 1
    extra = [str(p.resolve()) for d in args.extra for p in sorted(Path(d).glob("**/*.cpp"))]
    all_t = targets(args.arch, extra)
    want = [w for w in args.what if w != "dist"] or list(all_t.keys())
    unknown = [w for w in want if w not in all_t]
    if unknown:
        print(f"not built for {args.arch}: {', '.join(unknown)}")
        return 1
    if args.arch == "x64" and ("client" in want or args.compile_only) and not gen_addresses():
        return 1
    if args.compile_only:
        by_target = {}
        for p in args.compile_only:
            rel = Path(p).resolve().relative_to(ROOT).as_posix()
            name = rel.split("/")[1] if rel.startswith("src/") else ""
            if name not in all_t or name == "loader" or not rel.endswith(".cpp"):
                print(f"--compile-only: not a client/server/common .cpp: {p}")
                return 1
            by_target.setdefault(name, []).append(rel)
        ok = True
        with futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
            for name, srcs in by_target.items():
                ok &= compile_target(dict(all_t[name], sources=srcs), args.arch, args.debug, pool, [])[0]
        print("COMPILE OK" if ok else "COMPILE FAILED")
        return 0 if ok else 1
    compdb = []
    ok = True
    built = {}
    with futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:

        def build_lib(t):  # compiled once per run: targets share common, enet, minhook
            nonlocal ok
            if t["name"] not in built:
                good, objs = compile_target(t, args.arch, args.debug, pool, compdb)
                ok &= good
                built[t["name"]] = objs
            return built[t["name"]]

        for name in want:
            t = all_t[name]
            if not t["sources"]:
                print(f"  [{name}] no sources yet, skipped")
                continue
            dep_objs = [o for d in t.get("deps", []) for o in build_lib(d)]
            objs = build_lib(t)
            if t["kind"] != "objs" and ok:
                ok &= link_target(t, args.arch, args.debug, objs, dep_objs)
    (ROOT / "compile_commands.json").write_text(json.dumps(compdb, indent=1))
    if ok and "dist" in args.what:
        assemble_dist(args.debug)
    print("BUILD OK" if ok else "BUILD FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
