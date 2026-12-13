#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="${1:-v1.0.0}"
TS_KEEPER_BIN="${TS_KEEPER_BIN:-$ROOT_DIR/build/ts-keeper}"
STAGE_DIR="$ROOT_DIR/build/stage"
DIST_DIR="$ROOT_DIR/dist"

mkdir -p "$DIST_DIR"
rm -rf "$STAGE_DIR"
cp -a "$ROOT_DIR/module" "$STAGE_DIR"
mkdir -p "$STAGE_DIR/bin"

if [ ! -x "$TS_KEEPER_BIN" ]; then
  echo "ERROR: ts-keeper binary not found at $TS_KEEPER_BIN" >&2
  echo "Compile it first (ARM64 static): make CC=aarch64-linux-gnu-gcc" >&2
  exit 1
fi
cp -f "$TS_KEEPER_BIN" "$STAGE_DIR/bin/ts-keeper"

# Fetch latest official Tailscale ARM64 static binaries unless provided via TAILSCALE_DIR
if [ -n "${TAILSCALE_DIR:-}" ] && [ -x "$TAILSCALE_DIR/tailscaled" ] && [ -x "$TAILSCALE_DIR/tailscale" ]; then
  cp -f "$TAILSCALE_DIR/tailscaled" "$STAGE_DIR/bin/tailscaled"
  cp -f "$TAILSCALE_DIR/tailscale" "$STAGE_DIR/bin/tailscale"
else
  echo "Fetching latest Tailscale ARM64 static tarball..."
  META_JSON="$(curl -fsSL "https://pkgs.tailscale.com/stable/?mode=json")"
  TAR_NAME="$(echo "$META_JSON" | grep -oE '"arm64"[[:space:]]*:[[:space:]]*"[^"]+"' | head -n1 | cut -d'"' -f4)"
  echo "Downloading $TAR_NAME..."
  curl -fsSL "https://pkgs.tailscale.com/stable/$TAR_NAME" -o "$ROOT_DIR/build/$TAR_NAME"
  tar -xzf "$ROOT_DIR/build/$TAR_NAME" -C "$ROOT_DIR/build"
  TS_EXTRACTED="$(find "$ROOT_DIR/build" -maxdepth 1 -type d -name 'tailscale_*_arm64' | head -n1)"
  cp -f "$TS_EXTRACTED/tailscaled" "$STAGE_DIR/bin/tailscaled"
  cp -f "$TS_EXTRACTED/tailscale" "$STAGE_DIR/bin/tailscale"
fi

chmod 0755 "$STAGE_DIR/bin/ts-keeper" "$STAGE_DIR/bin/tailscaled" "$STAGE_DIR/bin/tailscale"
sed -i "s/^version=.*/version=$VERSION/" "$STAGE_DIR/module.prop"

OUT_ZIP="$DIST_DIR/ksu-tailscale-native-${VERSION}-arm64.zip"
rm -f "$OUT_ZIP"
(cd "$STAGE_DIR" && zip -r9 "$OUT_ZIP" .)
echo "Built module zip: $OUT_ZIP"
ls -lh "$OUT_ZIP"
