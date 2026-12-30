#!/usr/bin/env bash
# 打开 ESP32 串口监视器（115200 波特率，Ctrl-C 退出）
#   ./scripts/monitor.sh                 # 自动探测串口
#   ./scripts/monitor.sh /dev/cu.xxxx
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

PORT="${1:-${PORT:-}}"
if [ -z "$PORT" ]; then
  PORT="$(detect_port)" || exit 1
fi
echo ">> 监视 $PORT @ 115200（Ctrl-C 退出）"
exec "$ARDUINO_CLI" monitor -p "$PORT" -c baudrate=115200
