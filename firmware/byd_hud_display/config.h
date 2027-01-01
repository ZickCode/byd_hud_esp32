#pragma once
// ============================================================
// BYD HUD ESP32 —— 硬件与运行参数
// 开发板：ESP32-WROOM-32(CP2102) 等；经典蓝牙 SPP 仅初代 ESP32 支持，BLE 全系列 ESP32 都支持
// 蓝牙：  编译期二选一，见下方 BT_TRANSPORT（默认 BLE，可切经典 SPP）
// 屏幕：  二选一，见下方 HUD_DISPLAY
//   - ILI9341 320x240 SPI TFT 彩屏（2.4/2.8 寸）
//   - SSD1306 128x64 I2C OLED 单色屏（0.96 寸，多数 ESP32 套件配屏）
// ============================================================

// ---------- 蓝牙链路选择（编译期二选一，改这一行重新打包即可切换）----------
#define BT_TRANSPORT_CLASSIC 1  // 经典蓝牙 SPP：仅初代 ESP32 支持（S3/C3/C6 没有）
#define BT_TRANSPORT_BLE     2  // 低功耗蓝牙 BLE（Nordic UART 服务）：初代 ESP32 / S3 / C3 / C6 均支持
#define BT_TRANSPORT BT_TRANSPORT_BLE

// 经典蓝牙 SPP 设备名（与车机端 APP「蓝牙设备管理」里扫描到的名字保持一致）
#define BT_DEVICE_NAME "BYD-HUD-SPP"
// BLE 广播设备名（建议 <= 29 字节；改它时车机 App 里的扫描过滤也要同步改）
#define BLE_DEVICE_NAME "BYD-HUD-BLE"

// ---------- 显示屏选择 ----------
#define HUD_DISPLAY_ILI9341 1
#define HUD_DISPLAY_SSD1306 2
// 当前使用的屏幕：改这一行即可切换，另一块屏的引脚配置保持不动
// 默认 ILI9341 320x240（2.4 寸彩屏）；0.96 寸 OLED 用 HUD_DISPLAY_SSD1306
#define HUD_DISPLAY HUD_DISPLAY_ILI9341

// ---------- ILI9341 接线（HUD_DISPLAY == HUD_DISPLAY_ILI9341 时生效）----------
#define TFT_SCK    18   // 模块 SCK / CLK  （硬件 VSPI）
#define TFT_MISO   19   // 模块 SDO / MISO （不接也能显示，仅读屏用）
#define TFT_MOSI   23   // 模块 SDI / MOSI （硬件 VSPI）
#define TFT_CS      5   // 模块 CS
#define TFT_DC     27   // 模块 DC / RS
#define TFT_RST     4   // 模块 RESET（模块 RST 若接 ESP32 EN，可把这里设为 -1）
#define TFT_BL     32   // 模块 LED / BL 背光；若 LED 直连 3.3V 则设为 -1
#define TFT_BL_ON  HIGH // 大多数模块高电平点亮；个别低电平点亮的改成 LOW

// ILI9341 屏幕参数
// 1 或 3 = 横屏 320x240；屏幕装反（文字倒立）就把 1 改成 3
#define TFT_ROTATION        1
// SPI 时钟：杜邦线较长/显示花屏时降到 20000000
#define TFT_SPI_FREQUENCY   40000000UL

// ---------- SSD1306 0.96 寸 OLED 接线（HUD_DISPLAY == HUD_DISPLAY_SSD1306 时生效）----------
// 4 针模块：GND / VCC / SCL / SDA；默认走 ESP32 硬件 I2C（VSPI 的 MOSI/MISO 不受影响）
#define OLED_SDA    21   // 模块 SDA
#define OLED_SCL    22   // 模块 SCL
#define OLED_WIDTH  128
#define OLED_HEIGHT 64
#define OLED_I2C_ADDR 0x3C        // 常见地址 0x3C；代码会自动再试 0x3D
#define OLED_I2C_ADDR_ALT 0x3D
#define OLED_I2C_HZ 400000UL      // I2C 时钟；杜邦线长/花屏时降到 100000UL
#define OLED_ROTATE 0             // 0=正常；屏幕倒装看不清时：0=正 / 2=180°（该库对 128x64 仅支持 0 或 2 旋转）

// ---------- 协议与界面时序 ----------
// 协议约定：超过 300ms 没有有效帧，立即显示 "--"，不得保留旧车速
#define FRAME_TIMEOUT_MS    300
// 界面最高刷新间隔（20fps），给蓝牙接收留出时间，不影响 100Hz 收帧
#define UI_MIN_INTERVAL_MS  50
// 界面性能日志：每秒通过串口打印最近一次车速重绘的渲染/推送耗时（排查卡顿用，正式使用可改 0）
#define HUD_UI_PROFILE      1
// 串口日志周期
#define LOG_INTERVAL_MS     1000
