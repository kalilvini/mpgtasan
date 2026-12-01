#!/bin/sh
# Checks that source files compile for Android arm64 (no output files): sh android/cc.sh src/client/x/Y.cpp ...
HERE="$(cd "$(dirname "$0")" && pwd)"
NDK="${ANDROID_NDK_HOME:-$HOME/Library/Android/sdk/ndk/27.3.13750724}"
CXX="$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/bin | head -1)/clang++"
rc=0
for f in "$@"; do
    "$CXX" --target=aarch64-linux-android26 -std=gnu++20 -fsyntax-only -DCOOP_CLIENT -fno-strict-aliasing \
        -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-invalid-offsetof -Wno-unused-function \
        -I"$HERE/../src" -I"$HERE/../src/client" -I"$HERE/../third_party/enet/include" -I"$HERE" -I"$HERE/../src/server" -include "$HERE/compat.h" "$HERE/../$f" || rc=1
done
exit $rc
