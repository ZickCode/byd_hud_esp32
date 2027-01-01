#!/usr/bin/env python3
"""BYD HUD 自动驾驶演示测试（无需手机）

用法：
    ./scripts/auto_test.py                # 默认串口 /dev/cu.usbserial-0001
    ./scripts/auto_test.py /dev/cu.XXX    # 指定串口

流程：
    1. 打开 ESP32 串口（不主动拉 DTR/RTS，避免把板子打进复位）；
    2. 发送 "demo" 启动固件内置演示驾驶：0 -> 100 -> 120 -> 144 -> 150 -> 0，共 3 圈约 83 秒；
    3. 实时打印串口日志，直到 [DEMO] done；
    4. 汇总 [UI] 性能日志（车速重绘渲染/推送耗时）与 [HUD] 状态行，判断刷新是否跟手。

屏幕上会同步显示：白 -> 黄(>100) -> 红(>144) -> 减速回白 -> "--"，重复 3 次。
"""

import fcntl
import os
import re
import struct
import sys
import termios
import time

PORT_DEFAULT = "/dev/cu.usbserial-0001"
BAUD = 115200
DEMO_TOTAL_S = 27.5 * 3 + 10  # 3 圈 + 余量
UI_RE = re.compile(r"render=(\d+)us push=(\d+)us bar=(\d+)us")
HUD_RE = re.compile(r"(\d+)Hz \| ([\d.]+) km/h gear=([PRND?])")


def open_port(port):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0  # iflag
    attrs[1] = 0  # oflag
    attrs[2] = (attrs[2] & ~(termios.CSIZE | termios.PARENB | termios.CSTOPB |
                             termios.CRTSCTS)) | termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0  # lflag: raw
    attrs[4] = termios.B115200
    attrs[5] = termios.B115200
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    # 明确拉低 DTR/RTS，避免 CP2102 的自动复位把板子重启
    try:
        fcntl.ioctl(fd, termios.TIOCMBIC, struct.pack("I", termios.TIOCM_DTR | termios.TIOCM_RTS))
    except OSError:
        pass
    return fd


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else PORT_DEFAULT
    fd = open_port(port)
    print(f"[auto_test] opened {port} @ {BAUD}")

    def read_all():
        out = b""
        while True:
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                break
            if not chunk:
                break
            out += chunk
        return out

    time.sleep(0.3)
    read_all()  # 清掉历史输出

    os.write(fd, b"stop\ndemo\n")
    print("[auto_test] sent 'demo', watching for ~%.0fs ..." % DEMO_TOTAL_S)

    start = time.time()
    buf = ""
    ui_rows = []
    hud_seen = []
    done = False
    while time.time() - start < DEMO_TOTAL_S:
        data = read_all()
        if data:
            buf += data.decode("utf-8", "replace")
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                line = line.strip()
                if not line:
                    continue
                print(f"  {time.strftime('%H:%M:%S')} {line}")
                if "[DEMO] done" in line:
                    done = True
                m = UI_RE.search(line)
                if m:
                    ui_rows.append(tuple(int(x) for x in m.groups()))
                m = HUD_RE.search(line)
                if m:
                    hud_seen.append((int(m.group(1)), float(m.group(2)), m.group(3)))

        if done and time.time() - start > 5:
            break
        time.sleep(0.05)

    os.write(fd, b"stop\n")
    os.close(fd)

    print("\n===== 汇总 =====")
    print(f"演示完成: {'是' if done else '否（超时）'}")
    if hud_seen:
        max_spd = max(s for _, s, _ in hud_seen)
        gears = sorted(set(g for _, _, g in hud_seen))
        print(f"车速日志范围: 0 ~ {max_spd} km/h, 档位: {' '.join(gears)}")
        print(f"右上角帧率样本: {sorted(set(h for h, _, _ in hud_seen))} Hz")
    if ui_rows:
        mx_r = max(r[0] for r in ui_rows)
        mx_p = max(r[1] for r in ui_rows)
        mx_b = max(r[2] for r in ui_rows)
        print(f"车速重绘耗时: render 最大 {mx_r}us, push 最大 {mx_p}us, bar 最大 {mx_b}us")
        print("（push 越小越跟手；若 push 长期 > 50ms 说明 SPI 推送仍是瓶颈）")
    sys.exit(0 if done else 1)


if __name__ == "__main__":
    main()
