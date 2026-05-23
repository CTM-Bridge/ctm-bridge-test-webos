#!/usr/bin/env bash
set -euo pipefail

SOURCE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ROOT_DIST_DIR="$(cd "$SOURCE_DIR/.." && pwd)/dist"
WORK_DIR="${WORK_DIR:-/private/tmp/cmu-bridge-test-webos-build}"
SDK="${SDK:-$HOME/webos-sdk/arm-webos-linux-gnueabi_sdk-buildroot}"
TOOLCHAIN_FILE="${TOOLCHAIN_FILE:-$SDK/share/buildroot/toolchainfile.cmake}"
MOONLIGHT_TV_DIR="${MOONLIGHT_TV_DIR:-$(cd "$SOURCE_DIR/../moonlight-tv" && pwd)}"

for tool in cmake cpack ares-package rsync pkg-config; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "Missing required tool: $tool" >&2
    exit 1
  fi
done

if [[ ! -f "$TOOLCHAIN_FILE" ]]; then
  echo "Missing webOS ARM toolchain file: $TOOLCHAIN_FILE" >&2
  echo "Set SDK=/path/to/arm-webos-linux-gnueabi_sdk-buildroot or TOOLCHAIN_FILE=/path/to/toolchainfile.cmake" >&2
  exit 1
fi

if [[ ! -x "$SDK/bin/arm-webos-linux-gnueabi-gcc" ]]; then
  echo "Missing webOS ARM compiler: $SDK/bin/arm-webos-linux-gnueabi-gcc" >&2
  exit 1
fi

if [[ ! -f "$MOONLIGHT_TV_DIR/third_party/lvgl/src/lvgl.h" ]]; then
  echo "Missing Moonlight LVGL source: $MOONLIGHT_TV_DIR/third_party/lvgl" >&2
  echo "Set MOONLIGHT_TV_DIR=/path/to/moonlight-tv" >&2
  exit 1
fi

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR"
rsync -a --exclude build --exclude dist "$SOURCE_DIR/" "$WORK_DIR/"

cd "$WORK_DIR"
mkdir -p assets
if [[ ! -f icon.png ]]; then
  printf '%s' 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/p9sAAAAASUVORK5CYII=' | base64 -d > icon.png
fi
if [[ ! -f assets/font.ttf ]]; then
  curl -fsSL -o assets/font.ttf 'https://github.com/dejavu-fonts/dejavu-fonts/raw/version_2_37/ttf/DejaVuSans.ttf'
fi

font_bytes="$(wc -c < assets/font.ttf | tr -d '[:space:]')"
if [[ "$font_bytes" -lt 32768 ]]; then
  echo "assets/font.ttf missing or invalid ($font_bytes bytes)" >&2
  exit 1
fi

cmake -B build \
  -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN_FILE" \
  -DMOONLIGHT_TV_DIR="$MOONLIGHT_TV_DIR" \
  -DCMAKE_AR="$SDK/bin/arm-webos-linux-gnueabi-ar" \
  -DCMAKE_RANLIB="$SDK/bin/arm-webos-linux-gnueabi-ranlib"
cmake --build build --target package

mkdir -p "$ROOT_DIST_DIR"
find "$WORK_DIR/dist" -maxdepth 1 -type f -name '*.ipk' -exec cp -f {} "$ROOT_DIST_DIR/" \;

echo "IPK output:"
find "$ROOT_DIST_DIR" -maxdepth 1 -type f -name 'com.local.cmubridge_*_arm.ipk' -print
