#pragma once

#include <Arduino.h>
#include <U8g2_for_Adafruit_GFX.h>

#include "config.h"
#include "protocol.h"

// 交给界面显示的当前车况（由主程序维护）
struct HudState {
  bool     valid = false;         // 数据当前是否有效（收到有效帧且未超时）
  bool     fromTest = false;      // 来自手机测试通道
  bool     adbRecovering = false; // 车机端 ADB 恢复中
  float    speedKmh = 0.0f;
  uint8_t  gear = 255;            // 0=P 1=R 2=N 3=D，255=未知
  uint8_t  soc = 255;             // 0..100，255=未知
  uint16_t rangeKm = 0;
};

#if HUD_DISPLAY == HUD_DISPLAY_ILI9341
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#elif HUD_DISPLAY == HUD_DISPLAY_SSD1306
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#else
#error "config.h: HUD_DISPLAY 必须是 HUD_DISPLAY_ILI9341 或 HUD_DISPLAY_SSD1306"
#endif

// HUD 界面：编译期按 config.h 的 HUD_DISPLAY 选择后端
//   - ILI9341 320x240 彩屏（hud_ui.cpp）：七段数码管大字 + 彩色分区
//   - SSD1306 128x64 OLED（hud_ui_oled.cpp）：紧凑单色布局，只重绘变化区域、按需刷屏
// 两个后端共用同一套公开接口，主程序不需要关心具体屏幕。
class HudUi {
 public:
  HudUi();

  void begin();
  void update(const HudState &state, bool linkUp, uint8_t hz, bool force = false);

 private:
  // 上次绘制的内容，用来判断哪些区域需要重绘
  struct Cached {
    bool     valid = false;
    bool     linkUp = false;
    bool     fromTest = false;
    bool     adbRecovering = false;
    uint8_t  hz = 255;
    int      spd = -1;
    uint8_t  gear = 255;
    uint8_t  soc = 255;
    uint16_t rangeKm = 0xFFFF;
    // ILI9341 防闪烁绘制缓存（OLED 后端不用）
    int16_t  socTextX = -1;    // 上次电量百分比文字最左像素的 x
    int16_t  barW = -1;        // 上次电量条填充宽度
    uint16_t barColor = 0;     // 上次电量条颜色
    int16_t  rangeTextX = -1;  // 上次续航文字最左像素的 x
  } last_;

  U8G2_FOR_ADAFRUIT_GFX u8g2_;

#if HUD_DISPLAY == HUD_DISPLAY_ILI9341
  void drawStatic();
  void drawStatusBar(const HudState &s, bool linkUp, uint8_t hz, bool force);
  void drawSpeed(const HudState &s);
  void drawGear(const HudState &s);
  void drawSoc(const HudState &s);
  void drawRange(const HudState &s);

  void drawCN(int16_t x, int16_t baselineY, const char *text, uint16_t color);
  void drawDigit(int16_t x, int16_t y, int16_t w, int16_t h, int16_t t,
                 int8_t digit, bool lit, uint16_t onColor, uint16_t offColor);

  Adafruit_ILI9341 tft_;

#elif HUD_DISPLAY == HUD_DISPLAY_SSD1306
  void drawStatic();
  void drawStatusBar(const HudState &s, bool linkUp, uint8_t hz);
  void drawSpeed(const HudState &s);
  void drawGear(const HudState &s);
  void drawSoc(const HudState &s);
  void drawRange(const HudState &s);

  void drawCN(int16_t x, int16_t baselineY, const char *text);
  void drawBadge(int16_t right, const char *text);
  void drawText1(int16_t x, int16_t y, const char *text, bool rightAlign);
  void drawDigit(int16_t x, int16_t y, int8_t digit, bool lit);
  void present();

  Adafruit_SSD1306 oled_;
  bool oledFound_ = false;   // 上电是否探测到 OLED（0x3C / 0x3D）
#endif
};
