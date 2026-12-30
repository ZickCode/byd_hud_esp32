#!/usr/bin/env bash
# 脚本公共变量与函数（由 build.sh / flash.sh / monitor.sh 引用）

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SKETCH="$ROOT/firmware/byd_hud_display"
BUILD="$ROOT/build/byd_hud_display"
FQBN="${FQBN:-esp32:esp32:esp32:PartitionScheme=huge_app}"

# arduino-cli 查找顺序：环境变量 > ~/.local/bin > PATH
if [ -n "${ARDUINO_CLI:-}" ]; then
  :
elif [ -x "$HOME/.local/bin/arduino-cli" ]; then
  ARDUINO_CLI="$HOME/.local/bin/arduino-cli"
elif command -v arduino-cli >/dev/null 2>&1; then
  ARDUINO_CLI="$(command -v arduino-cli)"
else
  echo "找不到 arduino-cli。请先按 README.md「环境与烧录」安装，或设置 ARDUINO_CLI=/path/to/arduino-cli" >&2
  exit 1
fi

# 列出候选 USB 串口（排除蓝牙虚拟串口），每行一个
list_serial_ports() {
  for p in /dev/cu.wchusbserial* /dev/cu.usbserial* /dev/cu.SLAB_USBtoUART* /dev/cu.usbmodem* /dev/cu.CH340* /dev/cu.wch*; do
    if [ -e "$p" ]; then
      echo "$p"
    fi
  done
}

# 自动探测串口并输出路径；找不到返回 1，多于一个时把列表打到 stderr 并返回 1
detect_port() {
  local ports count
  ports="$(list_serial_ports | sort -u)"
  count="$(printf '%s\n' "$ports" | grep -c . || true)"
  if [ "$count" -eq 1 ]; then
    printf '%s\n' "$ports"
    return 0
  fi
  if [ "$count" -eq 0 ]; then
    echo "未检测到 USB 串口设备。请确认：" >&2
    echo "  1) ESP32 已用「支持数据」的 USB 线接到电脑（有些线只能充电）" >&2
    echo "  2) 开发板已装好 USB 转串口驱动（CH340 / CP2102，macOS 一般免驱）" >&2
    echo "  3) 手动指定串口：./scripts/flash.sh /dev/cu.xxxx" >&2
    return 1
  fi
  echo "检测到多个串口，请手动指定其中一个：" >&2
  printf '%s\n' "$ports" | sed 's/^/  /' >&2
  echo "例如：./scripts/flash.sh $(printf '%s\n' "$ports" | head -n 1)" >&2
  return 1
}
