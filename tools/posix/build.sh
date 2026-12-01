#!/bin/sh
# Builds coop-server and coop-bot for macOS (and other POSIX hosts) into build/posix/.
# usage: sh tools/posix/build.sh   (env: CXX, CC override the compilers)
set -eu

HERE=$(cd "$(dirname "$0")/../.." && pwd)
cd "$HERE"

CXX=${CXX:-clang++}
CC=${CC:-clang}
OUT=build/posix
OBJ=$OUT/obj
rm -rf "$OUT"
mkdir -p "$OBJ"

CXXFLAGS="-std=gnu++20 -O2 -Wall -Wno-unused-parameter -DHAS_SOCKLEN_T -I src -I src/server -I third_party/enet/include"
CFLAGS="-O2 -Wall -DHAS_SOCKLEN_T -I third_party/enet/include"

# compile <prefix> <source>: object goes to $OBJ/<prefix>_<flattened path>.o
compile() {
    o="$OBJ/$1_$(echo "$2" | tr '/' '_').o"
    case "$2" in
        *.c) $CC $CFLAGS -c "$2" -o "$o" ;;
        *) $CXX $CXXFLAGS -c "$2" -o "$o" ;;
    esac
}

# common: shared protocol, log, util, net code (the Windows-only parts are guarded inside the sources)
for f in $(find src/common -name '*.cpp' ! -name NatTraversal.cpp | sort); do compile c "$f"; done

# enet: the ENet C library (the Windows backend is excluded)
for f in $(ls third_party/enet/*.c | grep -v win32); do compile e "$f"; done

# server: everything except the Windows entry point (main.cpp). The POSIX entry point is main_posix.cpp.
for f in \
    src/server/app/server/Server.cpp \
    src/server/app/server/InProcess.cpp \
    src/server/features/internet/Internet.cpp \
    src/server/shared/api/turn-relay/TurnRelay.cpp \
    src/server/shared/api/turn-relay/Digest_posix.cpp \
    src/server/app/entry/main_posix.cpp; do
    compile s "$f"
done

$CXX -o "$OUT/coop-server" $OBJ/c_*.o $OBJ/e_*.o $OBJ/s_*.o

# bot: a headless test client that speaks the real protocol
compile b tools/posix/bot/bot.cpp
$CXX -o "$OUT/coop-bot" $OBJ/c_*.o $OBJ/e_*.o $OBJ/b_*.o

echo "built $OUT/coop-server and $OUT/coop-bot"
