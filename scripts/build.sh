#!/usr/bin/env bash
# 编译固件（不烧录）
#   ./scripts/build.sh
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

mkdir -p "$BUILD"
"$ARDUINO_CLI" compile \
  --fqbn "$FQBN" \
  --build-path "$BUILD" \
  --warnings default \
  "$SKETCH"

echo
echo "编译成功："
echo "  固件  $BUILD/byd_hud_display.ino.bin"
echo "  整包  $BUILD/byd_hud_display.ino.merged.bin（可从 0x0 地址整片烧录）"
echo "烧录请运行：./scripts/flash.sh"
