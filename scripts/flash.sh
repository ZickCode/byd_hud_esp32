#!/usr/bin/env bash
# 编译并烧录固件到 ESP32
#   ./scripts/flash.sh                 # 自动探测串口
#   ./scripts/flash.sh /dev/cu.xxxx    # 手动指定串口
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

PORT="${1:-${PORT:-}}"
if [ -z "$PORT" ]; then
  PORT="$(detect_port)" || exit 1
fi
if [ ! -e "$PORT" ]; then
  echo "串口不存在：$PORT" >&2
  echo "当前可用串口：" >&2
  list_serial_ports | sed 's/^/  /' >&2 || true
  exit 1
fi

mkdir -p "$BUILD"
echo ">> 编译（${FQBN}）"
"$ARDUINO_CLI" compile \
  --fqbn "$FQBN" \
  --build-path "$BUILD" \
  --warnings default \
  "$SKETCH"

echo
echo ">> 烧录到 ${PORT}（若卡在 Connecting... 请按住开发板 BOOT 键直到开始写入）"
"$ARDUINO_CLI" upload \
  -p "$PORT" \
  --fqbn "$FQBN" \
  --input-dir "$BUILD" \
  "$SKETCH"

echo
echo "烧录完成。查看运行日志：./scripts/monitor.sh $PORT"
