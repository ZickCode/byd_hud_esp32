# BYD HUD ESP32

车机 App → ESP32（BLE 外设，设备名 `BYD-HUD-BLE`；或经典蓝牙 SPP 设备名 `BYD-HUD-SPP`）→ 解析 16 字节定长帧 → **2.4 寸 ILI9341 TFT 彩屏**（或 0.96 寸 OLED）显示车速 / 挡位 / 电量（TFT 界面不显示续航，OLED 保留）。

- 开发板：ESP32-WROOM-32（CP2102 版）等；**BLE 全系列 ESP32 都支持**，经典蓝牙 SPP 只有初代 ESP32 支持（S3/C3/C6 不行）
- 蓝牙链路（编译期二选一，`config.h` 一个宏切换，**默认 BLE**）：
  - **BLE（默认）**：Nordic UART 风格 GATT，无需配对，设备名 `BYD-HUD-BLE`，对接见 [`docs/PROTOCOL_BLE.md`](docs/PROTOCOL_BLE.md)
  - 经典蓝牙 SPP：保留原实现，设备名 `BYD-HUD-SPP`，改宏重新打包即可切回
- 屏幕（二选一，`config.h` 一个宏切换）：
  - **ILI9341 320x240 SPI TFT 彩屏（2.4/2.8 寸）** —— 当前默认，抗锯齿灰度渲染的极简界面（居中大号车速带辉光 + 底部通栏连续速度条；状态/档位/电量/单位/帧率四角定位，车速 >100 纯黄、>144 纯红，详见下文）
  - SSD1306 0.96 寸 I2C OLED 128x64 单色 —— 同时保留，套件配屏，改宏重新打包即可切回
- 协议：载荷与车机端 App 完全一致，见 [`docs/PROTOCOL.md`](docs/PROTOCOL.md)（16 字节帧 + CRC16-CCITT-FALSE，默认 10 Hz），BLE / SPP 共用同一套解析

## 蓝牙链路：BLE（默认）与经典蓝牙 SPP 切换

`firmware/byd_hud_display/config.h`：

```c
#define BT_TRANSPORT BT_TRANSPORT_BLE      // 默认：低功耗蓝牙，设备名 BYD-HUD-BLE
// 切回经典蓝牙 SPP：#define BT_TRANSPORT BT_TRANSPORT_CLASSIC   // 设备名 BYD-HUD-SPP，仅初代 ESP32 可用
```

- BLE 模式走 Nordic UART Service（`6e400001-...` 服务，`6e400002-...` 为 App 写入特征，`6e400003-...` 为 Notify 保留特征），无需配对/绑定，断开后自动重新广播；每次写入推荐 16 字节整帧（默认 ATT MTU 20 字节有效载荷刚好一帧），10 Hz。
- 完整 GATT 表、Android（Kotlin）扫描/连接/串行写入示例、排障见 **[`docs/PROTOCOL_BLE.md`](docs/PROTOCOL_BLE.md)**。
- 蓝牙层已抽成 `bt_link.h/.cpp`（编译期选择实现），帧解析、超时清屏、界面代码与传输方式无关；串口日志格式不变，启动行会显示当前模式 `Bluetooth BLE (NUS) "BYD-HUD-BLE"` 或 `Bluetooth Classic SPP "BYD-HUD-SPP"`。

## 目录结构

```
byd_hud_esp32/
├── firmware/byd_hud_display/     # Arduino 固件（arduino-cli / Arduino IDE 均可编译）
│   ├── byd_hud_display.ino       # 主程序：蓝牙收帧、超时清屏、串口日志
│   ├── bt_link.h / bt_link.cpp   # 蓝牙传输层：BLEStream(NUS) / BluetoothSerial(SPP) 编译期二选一
│   ├── protocol.h / protocol.cpp # 帧协议 + 滑动重同步字节流解析器
│   ├── hud_ui.h                  # 界面统一接口（HudState / HudUi），编译期选后端
│   ├── hud_ui_oled.cpp           # SSD1306 128x64 OLED 界面（单色紧凑布局）
│   ├── hud_ui.cpp                # ILI9341 320x240 彩屏界面（区域缓冲合成 + 一次推送）
│   ├── hud_gfx.h / hud_gfx.cpp   # 抗锯齿绘制核心（alpha 混合/渐变/辉光/圆角，主机预览共用）
│   ├── hud_fonts.h               # 8-bit 抗锯齿灰度字库（scripts/gen_hud_fonts.py 生成）
│   └── config.h                  # 屏幕选择、引脚、旋转、频率、超时等全部可调参数
├── scripts/
│   ├── build.sh                  # 编译
│   ├── flash.sh                  # 编译并烧录（自动探测串口）
│   ├── flash_manual.sh           # 兜底烧录：手动下载模式 + merged.bin @0x0, 115200
│   └── monitor.sh                # 串口监视器 115200
├── tests/protocol_test.cpp       # 协议解析主机端单测（10 项，已通过）
├── docs/PROTOCOL.md              # 帧协议说明（载荷）
├── docs/PROTOCOL_BLE.md          # BLE GATT 传输规范 + Android 对接示例
└── build/                        # 编译产物（已 gitignore）
```

## 硬件接线

### 0.96 寸 OLED（SSD1306 128x64 I2C 4 针，可选，`HUD_DISPLAY` 改成 `HUD_DISPLAY_SSD1306` 时生效）

| OLED 引脚 | ESP32 GPIO | 说明 |
|---|---|---|
| GND | GND | 共地 |
| VDD（≡VCC） | 3V3 | 模块丝印写 VDD 就是电源正极，接开发板的 3V3 针脚（不要接 VIN/5V） |
| SCK（≡SCL） | GPIO22 | I2C 时钟，板子上丝印可能是 `D22` / `22` / `IO22` / `SCL` |
| SDA | GPIO21 | I2C 数据，板子上丝印可能是 `D21` / `21` / `IO21` / `SDA` |

- ESP32 DevKit 的丝印一般写 `D22`/`D21` 而不是 `GPIO22`/`GPIO21`；30/38 针常见布局里 `D22` 紧挨着 `TXD`，`D21` 紧挨着 `RXD`；
- 4 针模块没有 RESET 脚，驱动用软件复位，不需要额外接线；
- 上电自动探测 I2C 地址 `0x3C`（多数）和 `0x3D`，不用手动改；
- 串口会打印 `[OLED] SSD1306 128x64 at 0x3C ready`；如果显示 `not found` 见下方常见问题（蓝牙仍会正常收帧，只是不显示）。

### ILI9341 320x240 SPI TFT（2.4/2.8 寸，当前默认）

| 2.4 寸模块丝印（11 针） | ESP32 板丝印 | 说明 |
|---|---|---|
| VCC | 3V3 | 模块逻辑 3.3V；不要接 5V/VIN |
| GND | GND | 必须共地 |
| CLK | G18 | 硬件 VSPI SCK |
| MOSI | G23 | 硬件 VSPI MOSI |
| MISO | G19 | 屏的 SDO，读控制器 ID 用；可不接 |
| CS1 | G5 | **LCD 片选**（不是 CS2） |
| RES | G4 | 复位；不接时把 `TFT_RST` 改为 `-1` |
| DC | G27 | 命令 / 数据选择 |
| BLK | G32 | 背光；模块 BLK 直连 3.3V 时把 `TFT_BL` 改为 `-1` |
| CS2 | 不接 | 触摸芯片片选（XPT2046），本项目不用 |
| PEN | 不接 | 触摸中断脚，本项目不用 |

> 所有引脚都定义在 `firmware/byd_hud_display/config.h`，改线只需改那里。
> 供电提示：用开发板 3.3V 给屏幕供电即可；ILI9341 若出现屏幕发白、ESP32 反复重启，说明 3.3V 被拉低，换独立 3.3V 稳压或给带 LDO 的模块 VCC 接 5V（逻辑仍是 3.3V），OLED 同理换短线/换 3.3V 来源。

### 切换屏幕

只改 `firmware/byd_hud_display/config.h` 这一行，另一块屏的引脚配置保持不动：

```c
#define HUD_DISPLAY HUD_DISPLAY_ILI9341   // 2.4 寸彩屏（默认）
// 换 0.96 寸 OLED 时改成：#define HUD_DISPLAY HUD_DISPLAY_SSD1306
```

改完重新 `./scripts/build.sh`（或 `flash.sh`）即可。两种配置都已实测编译通过。

## 屏幕界面

### 0.96 寸 OLED 128x64（`HUD_DISPLAY_SSD1306` 时）

```
┌──────────────────────────────┐
│ ● 蓝牙已连接         10Hz    │  ← 状态栏：空心圈=等待 / 实心圈=已连接；右侧 测试通道 / ADB恢复中 角标或 Hz
├──────────────────────────────┤
│  ▊▊ ▊▊        ┌───────────┐  │
│  ▊▊ ▊▊        │     D     │  │  ← 左侧七段数码管车速（22x36/位），右侧挡位方框（字母 3 倍大）
│  ▊▊ ▊▊        └───────────┘  │
│  km/h  ▮▮▮▯ 78%     420 km   │  ← km/h + 电池图标&百分比 + 右对齐续航
└──────────────────────────────┘
```

- 中文字体用 U8g2 `wqy12`：状态栏「等待蓝牙连接 / 已连接 无数据 / 蓝牙已连接 / 已连接」，「测试通道」「ADB恢复中」为白底黑字角标（角标出现时状态文字缩短为「已连接」，避免挤压）；
- 车速大字为自绘七段数码管，前导零隐藏（88 显示「 88」），无效/超时显示三个「-」；挡位未知显示「-」；
- 电量：电池图标内部按 0–100% 填充 12 像素宽的格子 + 百分比数字；续航「420 km」右对齐；
- 单色 1-bit：屏幕内容先画进 1KB 显存，**只有内容变化时才 `display()` 刷屏**（I2C 400kHz 整帧约 25ms），不变化不占 I2C 总线；数码管、挡位、电量、续航各自按缓存比较后局部重画；
- 未检测到 OLED 时只打日志、不刷屏，其余功能照常。

### ILI9341 320x240 彩屏（默认）

```
┌──────────────────────────────────────────────────────┐
│ 蓝牙已连接（绿/红）                      49Hz         │  ← 左上：连接状态（已连接绿、未连接红）；右上：实时接收帧率
│ D                                                     │  ← 左上：仅当前档位一个字母（白色）
│                                                       │
│                     1 2 8                             │  ← 主体居中：大号 Barlow Condensed Medium 车速
│                                                       │     （2 位更大 / 3 位稍小，带辉光；>100 纯黄、>144 纯红）
│ 78%                                            km/h   │  ← 左下：电量百分比；右下：km/h（均在速度条上方）
│  ████████████████░░░░░░░░░░░░░░░░░░░░░░░░░░░░        │  ← 底部通栏连续圆角速度条（0~180 km/h）
│  0                60                120           180 │  ← 速度条刻度
└──────────────────────────────────────────────────────┘
```

两块屏共享的行为（与 `docs/PROTOCOL.md` 约定一致）：

- 收到 `flags.bit0=0` 的无效帧，立刻显示 `--` / `-`，不保留旧值；
- 超过 **300 ms** 没有有效帧，同样清空（防止蓝牙断连/对端停发后 HUD 卡在旧车速）；
- 蓝牙断开自动回到「等待连接」状态并清空，重连后无需重启 ESP32；
- 测试通道帧（`flags.bit1=1`）/ ADB 恢复中（`flags.bit2=1`）在 OLED 上显示对应角标；TFT 界面为极简风格不显示角标；
- 界面最高 20 fps，按区域脏检测只重绘变化部分，不阻塞 100 Hz 收帧；TFT 每个元素都在自己的缓冲区域里清底重画后整块推送，无闪白、无残影。
- TFT 车速配色：正常白色，车速 >100 km/h 变为纯黄（#FFC400），>144 km/h 变为纯红（#FF3030），车速数字与速度条同步变色（不加渐变）。
- TFT 车速数字采用**整串合成后再推送**：同一时刻所有数字画在同一张区域画布上（先整串辉光、再整串字形），相邻数字的辉光/字形不再互相擦除或遮挡；数值变化而位数/字号不变时，只把已合成画布中发生变化数字位的列区间（宽约 87~112 px、高 134~165 px）截取出来一次连续推送，视觉上数字原地跳动；只有位数、字号或警示色切换时才清旧块、整块推送。手机端把发送频率调到 20Hz 并开启测试通道自动扫频即可看到连续跳动的效果。
- 排查卡顿用：`config.h` 里 `HUD_UI_PROFILE` 默认 `1`，串口每秒会打印一行 `[UI] speed render=..us push=..us bar=..us block=WxH`（最近一次车速重绘的渲染/推送/速度条耗时）；正式使用可改为 `0` 关闭。
- **SPI 必须走硬件 VSPI**：`hud_ui.cpp` 用 `Adafruit_ILI9341(cs, dc, rst)` 三参构造（ESP32 默认 VSPI：SCK=18/MISO=19/MOSI=23/CS=5，正好是接线引脚）。不要换成 `(cs, dc, mosi, sck, rst, miso)` 六参构造——那是软件 SPI 位带（GPIO 逐位翻转），每像素约 30µs，一帧车速要推 ~1 秒，表现为画面从上到下慢慢刷。换硬件 SPI 后实测（40 MHz）：车速整块推送 7~19 ms、速度条 ~12 ms，加上渲染 16~32 ms，20 fps 轻松达标。
- **演示驾驶模式（无需手机/车机）**：串口发 `demo` 启动，ESP32 以 20Hz 注入模拟车况：0 → 100 → 120 → 144 → 150（变红）→ 0 → 停车挂 P，共 3 圈约 84 秒，结束后回 `--`；发 `stop` 可中止。电脑端一键跑：`python3 scripts/auto_test.py`（默认串口 `/dev/cu.usbserial-0001`，自动触发并汇总 `[UI]` 耗时与车速/档位/帧率样本）。
- TFT 字体由 `scripts/gen_hud_fonts.py` 生成 `hud_fonts.h`：数字/字母用开源 **Barlow Condensed**（车速数字 Medium 加粗、其余 Regular，SIL OFL，字体与许可证在 `scripts/fonts/`），中文用 Yuanti SC Regular 小字；输出 8-bit 覆盖度点阵（非 1-bit 阈值），大号车速另带半分辨率高斯辉光图。仅改字体/字号时需重新生成；不依赖运行时字体库。当前字号：2 位车速 196 px、3 位车速 150 px（避免 3 位数字与左下电量/右下单位重叠）。
- 渲染方式：每个变化区域先合成到 RGB565 区域缓冲（8-bit alpha 混合、垂直渐变、暖色辉光加色、SDF 抗锯齿圆角），再整块推送到屏（车速变化位用 `setAddrWindow` + 按行 `writePixels` 从整串缓冲截取子矩形，其余用 `drawRGBBitmap`）；因此文字边缘平滑、无锯齿，刷新无闪白。静态 34,000 像素区域缓冲约占 68 KB RAM（编译后全局变量约 112 KB）。

## 环境与烧录（本机已配置好）

本机已安装并验证：

| 组件 | 版本 | 位置 |
|---|---|---|
| arduino-cli | 1.6.1 | `~/.local/bin/arduino-cli` |
| esp32 Arduino core | 4.0.0 | `~/Library/Arduino15/packages/esp32` |
| Adafruit SSD1306 | 2.5.18 | `~/Documents/Arduino/libraries` |
| Adafruit ILI9341 | 1.7.1 | 同上 |
| Adafruit GFX Library | 2.0.1 | 同上 |
| U8g2_for_Adafruit_GFX | 1.8.0 | 同上（中文字库 `u8g2_font_wqy12_t_gb2312`） |

编译结果（两种屏都已编译通过，无警告）：

| 配置 | Flash | 静态 RAM |
|---|---|---|
| BLE + `ILI9341`（当前默认） | 1,396,297 字节（44%） | 44,304 字节（13%） |
| BLE + `SSD1306` | 1,395,137 字节（44%） | 44,232 字节（13%） |
| 经典 SPP + `SSD1306` | 1,332,973 字节（42%） | 43,776 字节（13%） |

> 两种蓝牙链路 × 两种屏均已编译验证通过。

因固件超过默认 1.2 MB APP 分区，脚本固定使用 `PartitionScheme=huge_app`（3 MB APP 分区），不需要手动改分区。

常用命令（在项目根目录）：

```bash
./scripts/build.sh            # 只编译（按 config.h 当前 HUD_DISPLAY / BT_TRANSPORT）
./scripts/flash.sh            # 编译并烧录（自动探测 /dev/cu.* 串口）
./scripts/flash.sh /dev/cu.wchusbserialXXXX   # 手动指定串口（CP2102 常见 /dev/cu.SLAB_USBtoUART 或 /dev/cu.usbserial-xxxx）
./scripts/flash_manual.sh     # 自动下载不灵时的兜底：手动进下载模式后整片烧 merged.bin
./scripts/monitor.sh          # 串口监视器 115200，Ctrl-C 退出
```

如果电脑上没有任何 Arduino 环境，重装只需：

```bash
brew install arduino-cli   # 或下载官方二进制放到 ~/.local/bin
arduino-cli config init
arduino-cli config add board_manager.additional_urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core update-index && arduino-cli core install esp32:esp32
arduino-cli lib install "Adafruit SSD1306" "Adafruit ILI9341" "Adafruit GFX Library" "U8g2_for_Adafruit_GFX"
```

> 也可以用 Arduino IDE 打开 `firmware/byd_hud_display/byd_hud_display.ino`：开发板选 **ESP32 Dev Module**，Partition Scheme 选 **Huge APP (3MB No OTA/1MB SPIFFS)**，装好上面库后直接上传。

协议解析主机端单测（不需要硬件）：

```bash
clang++ -std=c++17 -Wall -Wextra -I firmware/byd_hud_display \
    tests/protocol_test.cpp firmware/byd_hud_display/protocol.cpp -o /tmp/protocol_test && /tmp/protocol_test
# 输出：all protocol tests passed
```

## 到货后的首次联调清单

1. **断电接 ILI9341 彩屏（默认）**：按上面彩屏表接 9 根线（VCC/GND/CS/RESET/DC/MOSI/SCK/MISO/LED→GPIO5/4/27/23/18/19/32）；用 0.96 寸 OLED 则按 OLED 表接 4 根线，并把 `HUD_DISPLAY` 改成 `HUD_DISPLAY_SSD1306`；
2. **烧录**：插上「能传数据」的 USB 线（不是只能充电的线），运行 `./scripts/flash.sh`。
   - 看到 `Connecting...` 卡住时：按住开发板 **BOOT** 键 1~2 秒再松开，或检查 USB 转串口驱动（CH340 / CP2102，macOS 一般免驱）；
3. **看日志与屏幕**：`./scripts/monitor.sh`，正常应看到：
   ```
   [BYD-HUD] boot
   [BYD-HUD] display: ILI9341 320x240 TFT (SPI)
   [BYD-HUD] Bluetooth BLE (NUS) "BYD-HUD-BLE" started, waiting for client...
   ```
   （OLED 模式第二行是 `[OLED] SSD1306 128x64 at 0x3C ready` + `display: SSD1306 128x64 OLED (I2C)`；经典 SPP 模式最后一行是 `Bluetooth Classic SPP "BYD-HUD-SPP" started...`）
   屏幕此时应显示：等待蓝牙连接、车速 `---`、挡位 `-`、电量/续航 `--`；
4. **BLE 链路验证**：先用手机 **nRF Connect** 扫 `BYD-HUD-BLE`（按 NUS 服务 UUID 过滤更准），连上后向 RX 特征 `6e400002-b5a3-f393-e0a9-e50e24dcca9e` 写一条 16 字节测试帧（格式见 `docs/PROTOCOL.md`，BLE 侧细节见 `docs/PROTOCOL_BLE.md`）；串口 `ok` 计数增长、屏幕数字更新即通；
5. **车机 App 测试通道**：用改好 BLE 的 `BYD-HUD-Bridge`（App 侧默认 BLE、可切换经典蓝牙）连 `BYD-HUD-BLE`；无需系统配对弹框。连接成功后状态变实心圆 +「已连接」，测试通道出现白底「测试通道」角标，车速数码管、挡位、电量、续航应实时变化；断开或停发后 300 ms 内全部回到 `-` / `--`；
6. **车机实连**：车机装同一个 APK 连 `BYD-HUD-BLE`，确认屏幕能跟车况变化；需要验证经典 SPP 时把 `config.h` 的 `BT_TRANSPORT` 改成 `BT_TRANSPORT_CLASSIC` 重新烧录，App 侧切到经典蓝牙连 `BYD-HUD-SPP`；
7. 方向不对：ILI9341 把 `config.h` 里 `TFT_ROTATION` 在 `1` / `3` 之间切换；OLED 把 `OLED_ROTATE` 在 `0` / `2` 之间切换，然后重新烧录。

串口每秒打印一行状态，便于排查链路：

```
[HUD] link=1 ok=1234 inv=0 bad=0 gap=0 10Hz | 88.6 km/h gear=D soc=78% range=420 km [TEST]
[HUD] link=1 ok=1245 inv=11 bad=0 gap=0 0Hz | no valid data (show --)
```

字段：`link` 蓝牙是否已连接、`ok` 校验通过总帧数、`inv` 其中无效帧数、`bad` 重同步/校验失败次数、`gap` 序号不连续次数（丢帧）、`Hz` 最近 1 秒有效帧数。

## 常见问题

| 现象 | 排查 |
|---|---|
| OLED 全黑不亮，串口出现 `[OLED] SSD1306 not found` | 查 4 根线是否接错位（SDA=GPIO21、SCL=GPIO22 最容易反）、VCC 是否 3.3V、GND 是否共地；代码会自动试 `0x3C` / `0x3D`；杜邦线太长把 `OLED_I2C_HZ` 从 `400000UL` 降到 `100000UL`；若屏背面丝印是 SH1106（不是 SSD1306）需换 SH110X 库，发我丝印 |
| OLED 画面倒置 | `config.h` 的 `OLED_ROTATE` 在 `0` 和 `2` 之间切换（128x64 该库只支持这两种旋转） |
| OLED 只亮一部分 / 花屏 | 多数是供电或接触问题：换短线、换 3.3V 来源；降低 `OLED_I2C_HZ` 到 `100000UL` 再试 |
| 烧录报 `Failed to connect to ESP32: No serial data received` | 说明串口通了但板子没进下载模式：**按住 BOOT 键直到出现 `Writing at 0x...` 再松开**；仍不行就手动进下载模式（按住 BOOT → 点按一下 EN/RST → 松开 BOOT），再跑 `./scripts/flash_manual.sh`（整片烧 `merged.bin`，115200，不做自动复位）；另外先拔掉 OLED 排除接线短路/拉低供电，换数据线、换 USB 口 |
| ILI9341 全白 / 全黑但串口正常 | 检查 VCC/GND/背光 LED；`TFT_RST` 是否正确；**降低 SPI 频率**：`config.h` 里 `TFT_SPI_FREQUENCY` 改为 `20000000UL` 再试（杜邦线长时常见花屏） |
| 2.4 寸屏花屏 / 颜色异常 / 分辨率不对 | 先确认屏背面丝印的控制器型号：本项目默认按 **ILI9341 320x240** 驱动；若丝印是 **ST7789（常见 240x320 或 240x240）** 或 **ILI9342 / GC9A01**，驱动不一样，把丝印发我补对应后端 |
| ILI9341 颜色反了（像底片） | 在 `hud_ui.cpp` 的 `begin()` 里 `tft_.begin(...)` 后加一行 `tft_.invertDisplay(true);` |
| ILI9341 文字倒立 / 竖屏 | `config.h` 中 `TFT_ROTATION` 在 `1` 和 `3` 之间切换 |
| 手机 / 车机搜不到 `BYD-HUD-BLE`（BLE 模式） | 确认固件是 BLE 模式（串口启动日志 `Bluetooth BLE (NUS)`）；确认是 BLE 扫描而非经典蓝牙扫描；Android 12+ 检查 `BLUETOOTH_SCAN` 权限、Android 11 及以下检查定位权限与定位开关；距离拉近重试；先用 nRF Connect 确认硬件在广播 |
| BLE 连上但 `ok` 不增 | App 写到了 TX 特征（只读/Notify，写不进）；确认写入 RX 特征 `6e400002-...`；确认 GATT 写是串行执行（BLE 同时只允许一个操作） |
| BLE 数据正常但断续 / 跳变 | App 增加发送队列并串行写 GATT，10 Hz 每条 16 字节；队列满丢最旧帧；见 `docs/PROTOCOL_BLE.md` 第 4 节 |
| 手机搜不到 `BYD-HUD-SPP`（经典模式） | 确认烧录的是初代 ESP32 开发板（S3/C3/C6 无经典蓝牙）且 `BT_TRANSPORT` 为 `CLASSIC`；手机蓝牙已开；先把之前配对的同名设备「取消配对/忽略」再重新扫描 |
| 连上但屏幕一直 `--` | 看串口 `ok` 是否增加：`ok` 不增 → 车机/手机没连上或发的不是这套协议的帧；`inv` 增 → 对方发的是无效帧（ADB 掉线或不在测试通道）；`bad` 增 → 线路干扰/协议版本不一致 |
| 车速跳变或有延迟 | 正常串口日志 `gap` 应为 0；`gap` 持续增加检查手机/车机端发送队列是否阻塞；蓝牙未连接时 App 会降到 1 Hz 属正常 |

## 与原参考固件的差异

原工程 `byd-hud-bridge/esp32/byd_hud_spp/byd_hud_spp.ino` 是「串口打印验证版」。本工程在其基础上：

- 增加两套显示后端并共用一套接口：0.96 寸 SSD1306 128x64 OLED（单色紧凑 HUD）与 ILI9341 320x240 彩屏（七段数码管 + 彩色分区）；
- 蓝牙传输层抽象为 `bt_link.h/.cpp`：默认 BLE（`BLEStream` / Nordic UART Service，设备名 `BYD-HUD-BLE`），保留经典蓝牙 SPP（`BluetoothSerial`，设备名 `BYD-HUD-SPP`）由 `BT_TRANSPORT` 宏编译期切换；两种模式共用帧解析与界面；
- 解析器改为滑动窗口重同步（CRC 失败或帧尾不符时只滑动 1 字节继续找 `AA 55`，不会把嵌在坏帧里的真帧一起丢掉），并补充 10 项主机端单测；
- 蓝牙断开/重连自动复位解析状态与显示；界面按区域脏检测重绘，限帧 20 fps；OLED 按需整帧刷屏、自动探测 I2C 地址；
- 配对兼容 esp32 core 4.x：显式开启 SSP（Just Works 免 PIN）并设置 PIN `1234` 兼容传统配对；
- 协议细节、超时、引脚、旋转方向全部集中在 `config.h` / `docs/PROTOCOL.md`，换屏只改 `HUD_DISPLAY` 一行。
