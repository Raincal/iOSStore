#!/bin/sh
# Builds the standalone Apple Silicon macOS `.fpauth` exporter CLI (`ipadownload-fpauth`)
# and packages it with a JSON manifest into the Android module's generated assets directory.
set -eu

MODULE_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
RUST_DIR="$MODULE_DIR/rust"
OUT_DIR="${1:-$MODULE_DIR/build/generated/fpauthAssets}"
TARGET_DIR="${2:-$MODULE_DIR/build/cargo-target}"
ASSET_DIR="$OUT_DIR/fpauth"
BIN_NAME="ipadownload-fpauth"
TARGET="aarch64-apple-darwin"

# Ensure cargo is on PATH even when invoked from Android Studio / Gradle daemon.
export PATH="$HOME/.cargo/bin:/opt/homebrew/bin:/usr/local/bin:$PATH"

if [ "$(uname -s)" != "Darwin" ]; then
  if [ -f "$ASSET_DIR/$BIN_NAME" ] && [ -f "$ASSET_DIR/manifest.json" ]; then
    echo "Non-macOS host detected; reusing existing $BIN_NAME asset."
    exit 0
  fi
  echo "Building $BIN_NAME for $TARGET requires a macOS host with Rust installed." >&2
  exit 1
fi

command -v cargo >/dev/null 2>&1 || {
  echo "cargo (Rust) not found in PATH ($PATH). Install Rust from https://rustup.rs" >&2
  exit 1
}

if command -v rustup >/dev/null 2>&1; then
  rustup target list --installed 2>/dev/null | grep -q "^${TARGET}$" || rustup target add "$TARGET"
fi

cargo build \
  --manifest-path "$RUST_DIR/Cargo.toml" \
  --release \
  --locked \
  --target "$TARGET" \
  --target-dir "$TARGET_DIR"

BUILT="$TARGET_DIR/$TARGET/release/$BIN_NAME"
[ -f "$BUILT" ] || { echo "Expected built binary not found at $BUILT" >&2; exit 1; }

mkdir -p "$ASSET_DIR"
cp "$BUILT" "$ASSET_DIR/$BIN_NAME"
chmod 0755 "$ASSET_DIR/$BIN_NAME"

# Ensure the Mach-O arm64 executable carries a valid ad-hoc signature for Apple Silicon macOS.
if command -v codesign >/dev/null 2>&1; then
  if ! codesign --verify --strict "$ASSET_DIR/$BIN_NAME" >/dev/null 2>&1; then
    codesign --force --sign - "$ASSET_DIR/$BIN_NAME"
  fi
fi

SIZE=$(stat -f%z "$ASSET_DIR/$BIN_NAME")
SHA256=$(shasum -a 256 "$ASSET_DIR/$BIN_NAME" | awk '{print $1}')
VERSION=$(sed -n 's/^version = "\(.*\)"/\1/p' "$RUST_DIR/Cargo.toml" | head -n 1)

cat > "$ASSET_DIR/manifest.json" <<EOF
{
  "name": "$BIN_NAME",
  "version": "${VERSION:-1.0.0}",
  "arch": "$TARGET",
  "size": $SIZE,
  "sha256": "$SHA256"
}
EOF

echo "Packaged macOS CLI asset: $ASSET_DIR/$BIN_NAME ($SIZE bytes, sha256=$SHA256)"
