#!/bin/sh
# Build the prebuilt native dependency of the Android app:
#   Unicorn 2.1.4 (NDK, arm64-v8a) -> app/src/main/jniLibs/arm64-v8a/libunicorn.so
# The engine itself (app/src/main/cpp -> libipaengine.so) is built by Gradle's
# externalNativeBuild (CMake) and links this library by soname.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)

sh "$ROOT/scripts/build-unicorn-android.sh"

OUT="$ROOT/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$OUT"
cp "$ROOT/build/unicorn-android-2.1.4-arm64-v8a/libunicorn.so" "$OUT/libunicorn.so"
rm -f "$OUT/libipacore.so"
echo "Native libraries installed in $OUT"
ls -la "$OUT"
