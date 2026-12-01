#!/bin/sh
# Builds android/libs/arm64-v8a/libcoop.so. Env: ANDROID_NDK_HOME (default: NDK r27d of the Android SDK), ANDROID_HOME.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
NDK="${ANDROID_NDK_HOME:-$SDK/ndk/27.3.13750724}"
# the Java text box (java/net/sacoop/TextInput.java) as a dex linked into the .so (RcBlobs_android.S)
BT="$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)"
JAR="$(ls -d "$SDK"/platforms/android-* | sort -V | tail -1)/android.jar"
OUT="$HERE/obj/java"
rm -rf "$OUT" && mkdir -p "$OUT"
javac --release 8 -nowarn -Xlint:-options -cp "$JAR" -d "$OUT" "$HERE"/java/net/sacoop/*.java
"$BT/d8" --min-api 26 --lib "$JAR" --output "$OUT" $(find "$OUT" -name '*.class')
cd "$HERE" && "$NDK/ndk-build" NDK_PROJECT_PATH=. APP_BUILD_SCRIPT=Android.mk NDK_APPLICATION_MK=Application.mk -j8 "$@"
