#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds the iPhone key maker (ipadecrypt's credential minting plus
# minter/main.go) for Android arm64:
#   -> app/src/main/jniLibs/arm64-v8a/libiosstore_mint.so
# It ships as a "library" only so Android installs it somewhere it may run;
# the app starts it as a normal program. Needs Go, git and the Android NDK
# (ANDROID_NDK_HOME, or the newest NDK under ANDROID_HOME/ndk).
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
IPADECRYPT_REPO="https://github.com/londek/ipadecrypt"
IPADECRYPT_COMMIT="0623c6c71f6af2da7e826e136094253bbd616ed7"
SRC="$ROOT/build/ipadecrypt-$IPADECRYPT_COMMIT"
OUT="$ROOT/app/src/main/jniLibs/arm64-v8a"
TARGET="$OUT/libiosstore_mint.so"

if [ -s "$TARGET" ] && [ "${FORCE:-0}" != 1 ]; then
  STALE=0
  for dep in "$ROOT/scripts/build-minter.sh" "$ROOT/minter/main.go" "$ROOT/minter/device.go" "$ROOT/minter/credmint-progress.patch"; do
    if [ "$dep" -nt "$TARGET" ]; then
      STALE=1
      break
    fi
  done
  if [ "$STALE" = 0 ]; then
    echo "iPhone key maker already up to date: $TARGET"
    exit 0
  fi
fi

command -v go >/dev/null 2>&1 || { echo "Go not found; install it from https://go.dev/dl/" >&2; exit 1; }

if [ ! -d "$SRC/.git" ]; then
  rm -rf "$SRC"
  git clone --quiet "$IPADECRYPT_REPO" "$SRC"
fi
git -C "$SRC" checkout --quiet "$IPADECRYPT_COMMIT"

NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}"
if [ -z "$NDK" ]; then
  SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}"
  if [ -z "$SDK" ] && [ -f "$ROOT/local.properties" ]; then
    SDK=$(sed -n 's/^sdk\.dir=//p' "$ROOT/local.properties" | head -n 1 | sed 's/\\:/:/g; s/\\\\/\\/g')
  fi
  [ -n "$SDK" ] || SDK="$HOME/Library/Android/sdk"
  if [ -d "$SDK/ndk" ]; then
    NDK=$(ls -d "$SDK"/ndk/*/ 2>/dev/null | sed 's:/$::' | sort -V | tail -n 1)
  fi
fi
CC=$(ls "$NDK"/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android26-clang 2>/dev/null | head -n 1)
[ -n "$CC" ] || { echo "Android NDK not found; set ANDROID_NDK_HOME" >&2; exit 1; }

# credmint only needs ipadecrypt's Device settings type, but the package that
# holds it pulls in the whole App Store client. Point credmint at a small copy
# of just that type to keep the binary small.
git -C "$SRC" checkout --quiet -- internal/credmint
# Report each step so the app can show what's happening on the iPhone.
git -C "$SRC" apply "$ROOT/minter/credmint-progress.patch"
mkdir -p "$SRC/internal/iosstoredevice" "$SRC/cmd/iosstore-mint"
cp "$ROOT/minter/device.go" "$SRC/internal/iosstoredevice/device.go"
for f in "$SRC"/internal/credmint/*.go; do
  sed -i.orig 's#"github.com/londek/ipadecrypt/internal/config"#config "github.com/londek/ipadecrypt/internal/iosstoredevice"#' "$f"
  rm -f "$f.orig"
done
cp "$ROOT/minter/main.go" "$SRC/cmd/iosstore-mint/main.go"

mkdir -p "$OUT"
(cd "$SRC" && CGO_ENABLED=1 CC="$CC" GOOS=android GOARCH=arm64 \
  go build -trimpath -ldflags "-s -w -buildid=" -o "$OUT/libiosstore_mint.so" ./cmd/iosstore-mint)
echo "Built $OUT/libiosstore_mint.so"
