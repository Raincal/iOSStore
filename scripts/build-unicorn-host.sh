#!/bin/sh
# Build Unicorn 2.1.4 (aarch64 + x86) for the build host, used by the native
# engine's host tests and probe (app/src/main/cpp with -DIPA_HOST=ON).
# Output: build/unicorn-host/build/libunicorn.{dylib,so}
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=2.1.4
SHA256=ea8863f095a0136388694e5a6063afd9bb7650e30243dd6251af59c5ce5601f4
OUT="$ROOT/build/unicorn-host/build"

if { [ -s "$OUT/libunicorn.dylib" ] || [ -s "$OUT/libunicorn.so" ]; } && [ "${FORCE:-0}" != 1 ]; then
  echo "Host Unicorn already built in $OUT"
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
[ -d "$WORK/unicorn-$VERSION" ] || tar -xzf "$ARCHIVE" -C "$WORK"

cmake -S "$WORK/unicorn-$VERSION" -B "$OUT" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DUNICORN_ARCH="aarch64;x86" \
  -DUNICORN_BUILD_TESTS=OFF -DUNICORN_INSTALL=OFF
cmake --build "$OUT" --parallel "$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
echo "Built host Unicorn in $OUT"
