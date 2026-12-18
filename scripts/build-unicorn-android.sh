#!/bin/sh
# Build the pinned Unicorn 2.1.4 engine as an Android arm64-v8a shared library.
#
# ipatool-rs runs Apple's SAP / Store guest code through Unicorn. Desktop builds
# download a prebuilt wheel; Android cannot load those, so the APK bundles its
# own libunicorn.so built with the NDK.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=2.1.4
SHA256=ea8863f095a0136388694e5a6063afd9bb7650e30243dd6251af59c5ce5601f4
API=${ANDROID_API:-26}
ABI=arm64-v8a

SDK=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Library/Android/sdk}}
if [ -z "${ANDROID_NDK_HOME:-}" ]; then
  ANDROID_NDK_HOME=$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -1)
fi
[ -d "$ANDROID_NDK_HOME" ] || { echo "Android NDK not found; set ANDROID_NDK_HOME" >&2; exit 1; }

OUT_DIR="$ROOT/build/unicorn-android-$VERSION-$ABI"
LIBRARY="$OUT_DIR/libunicorn.so"
if [ -s "$LIBRARY" ] && [ "${FORCE:-0}" != 1 ]; then
  echo "Unicorn already built: $LIBRARY"
  exit 0
fi

WORK="$ROOT/build/unicorn-src"
mkdir -p "$WORK"
ARCHIVE="$WORK/unicorn-$VERSION.tar.gz"
if [ ! -s "$ARCHIVE" ]; then
  curl -fL --retry 3 "https://github.com/unicorn-engine/unicorn/archive/refs/tags/$VERSION.tar.gz" -o "$ARCHIVE.tmp"
  mv "$ARCHIVE.tmp" "$ARCHIVE"
fi
echo "$SHA256  $ARCHIVE" | shasum -a 256 -c -

rm -rf "$WORK/unicorn-$VERSION" "$WORK/build"
tar -xzf "$ARCHIVE" -C "$WORK"

cmake -S "$WORK/unicorn-$VERSION" -B "$WORK/build" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-$API \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=ON -DUNICORN_ARCH="aarch64;x86" \
  -DUNICORN_BUILD_TESTS=OFF -DUNICORN_INSTALL=OFF \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384"
cmake --build "$WORK/build" --parallel "$(sysctl -n hw.ncpu 2>/dev/null || nproc)"

mkdir -p "$OUT_DIR"
BUILT=$(find "$WORK/build" -maxdepth 1 -name 'libunicorn.so*' -type f | head -1)
[ -n "$BUILT" ] || { echo "libunicorn.so was not produced" >&2; exit 1; }
STRIP=$(ls -d "$ANDROID_NDK_HOME"/toolchains/llvm/prebuilt/*/bin/llvm-strip 2>/dev/null | head -1)
[ -n "$STRIP" ] || { echo "llvm-strip not found under $ANDROID_NDK_HOME" >&2; exit 1; }
"$STRIP" --strip-unneeded -o "$LIBRARY.tmp" "$BUILT"
mv "$LIBRARY.tmp" "$LIBRARY"
echo "Built $LIBRARY"
