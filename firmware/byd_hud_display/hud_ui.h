#pragma once

#include <Arduino.h>
#include <U8g2_for_Adafruit_GFX.h>

#include "config.h"
#include "protocol.h"

struct HudFont;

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
//   - ILI9341 320x240 彩屏（hud_ui.cpp）：抗锯齿灰度渲染 + 居中大车速 + 通栏速度条
//       （左上状态/档位、右上帧率、左下电量、右下 km/h；车速 >100 纯黄、>144 纯红）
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
    int16_t barKey = -1;   // ILI9341：速度条上次状态（填充宽度*4 + 颜色档，-1=尚未绘制）
    // ILI9341：车速逐位缓存（等宽数字槽，只重绘变化的数字位，避免整块大区域重刷）
    int16_t spdCount = -1;     // 上次数字位数
    int8_t  spdFontId = -1;    // 0=big2 1=big3
    int8_t  spdCls = -1;       // 0 白 / 1 黄 / 2 红 / 3 无效
    int16_t spdSlotW = 0;
    int16_t spdBase = 0;
    int32_t spdSlot[3] = {-1, -1, -1};  // 槽位内容键（字体/颜色/字符）
  } last_;

  U8G2_FOR_ADAFRUIT_GFX u8g2_;

#if HUD_DISPLAY == HUD_DISPLAY_ILI9341
  void push(int16_t x, int16_t y, int16_t w, int16_t h);
  void drawStatic();
  void drawUnit();
  void drawStatusText(bool linkUp);
  void drawHz(uint8_t hz);
  void drawSpeed(const HudState &s, bool force);
  void drawSpeedSlot(const HudFont &f, int16_t blockX, int16_t slotW, int16_t idx,
                     int16_t base, char ch, int8_t cls, bool withGlyph);
  void drawSpeedBar(int spd, bool force);
  void drawGear(const HudState &s);
  void drawSoc(const HudState &s);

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
