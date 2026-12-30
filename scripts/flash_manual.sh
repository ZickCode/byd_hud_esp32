#!/usr/bin/env bash
# 兜底烧录：手动下载模式 + 整片 merged.bin（自动复位/自动下载不灵时用）
# 用法：
#   1) 按住开发板 BOOT 键 → 点按一下 EN(RST) 键 → 松开 BOOT（进入下载模式）
#   2) ./scripts/flash_manual.sh [串口]
#   若仍连不上，就按住 BOOT 不松再执行一次，看到 Writing 后再松开
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

PORT="${1:-${PORT:-}}"
if [ -z "$PORT" ]; then
  PORT="$(detect_port)" || exit 1
fi
BIN="$BUILD/byd_hud_display.ino.merged.bin"
if [ ! -f "$BIN" ]; then
  echo "找不到 ${BIN}，请先运行 ./scripts/build.sh" >&2
  exit 1
fi

ESPTOOL="${ESPTOOL:-}"
if [ -z "$ESPTOOL" ]; then
  ESPTOOL="$(find "$HOME/Library/Arduino15/packages/esp32/tools/esptool_py" -type f -name esptool 2>/dev/null | sort -V | tail -n 1 || true)"
fi
if [ -z "$ESPTOOL" ] || [ ! -x "$ESPTOOL" ]; then
  echo "找不到 esptool，请确认 esp32:esp32 core 已安装" >&2
  exit 1
fi

echo ">> 手动模式烧录 ${BIN}"
echo ">> 串口 ${PORT} @115200，不做自动复位（请确认已进入下载模式：按住 BOOT → 点按 EN → 松开 BOOT）"
"$ESPTOOL" --chip esp32 --port "$PORT" --baud 115200 --before no-reset --after hard-reset \
  write-flash 0x0 "$BIN"

echo
echo ">> 烧录完成。查看运行日志：./scripts/monitor.sh ${PORT}"
