// ILI9341 320x240 彩屏界面后端（HUD_DISPLAY == HUD_DISPLAY_ILI9341 时编译）
// 风格：深色底 + 白色抗锯齿窄体（Barlow Condensed）极简布局，参考 WatchHud。
// 渲染：所有文字/圆角形状先合成到 RGB565 区域缓冲（8-bit alpha 混合、垂直渐变、
//       大号车速带暖色高斯辉光），再一次推送到屏（drawRGBBitmap），无锯齿、无闪烁。
// 布局（横屏 320x240）：
//   顶栏：左「蓝牙已连接 / 等待连接」小字，右帧率数字 + Hz（小号）
//   左窄栏：P R N D 四个档位（当前档白色 + 下划线）、电池图标、电量百分比
//   右大区：大号车速（2 位更大 / 3 位稍小）+ km/h + 30 段 0~180 km/h 速度条 + 刻度
// 字体：scripts/gen_hud_fonts.py 生成的抗锯齿灰度点阵（hud_fonts.h）。
#include "hud_ui.h"

#if HUD_DISPLAY == HUD_DISPLAY_ILI9341

#include <SPI.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "hud_gfx.h"

namespace {

constexpr int16_t SCREEN_W = 320;
constexpr int16_t SCREEN_H = 240;

// ---- 配色 ----
constexpr HudRgb C_BG        = {8, 10, 16};
constexpr HudRgb C_TEXT_TOP  = {250, 252, 255};   // 大号车速渐变（上）
constexpr HudRgb C_TEXT_BOT  = {222, 228, 241};   // 大号车速渐变（下）
constexpr HudRgb C_TEXT      = {236, 240, 248};   // 档位激活 / 百分比 / 电池
constexpr HudRgb C_DIM       = {96, 104, 120};    // 未激活档位
constexpr HudRgb C_TICK      = {105, 113, 128};   // 刻度 / Hz 单位
constexpr HudRgb C_TOPBAR    = {186, 194, 210};   // 顶栏状态与帧率数字
constexpr HudRgb C_TRACK     = {27, 31, 42};      // 速度条底轨
constexpr HudRgb C_UNIT      = {160, 168, 182};   // km/h
constexpr HudRgb C_GLOW      = {70, 58, 42};      // 车速暖色辉光（加色）
constexpr HudRgb C_NODATA_T  = {150, 158, 173};   // 无效车速（上）
constexpr HudRgb C_NODATA_B  = {112, 120, 136};   // 无效车速（下）

// ---- 版式 ----
constexpr int16_t TOP_BASE   = 21;
constexpr int16_t TOP_RIGHT  = 308;
constexpr int16_t STATUS_X   = 12;
constexpr int16_t RCX        = 208;   // 右大区水平中心
constexpr int16_t SPEED_CY   = 100;   // 车速墨迹垂直中心
constexpr int16_t UNIT_BASE  = 190;   // km/h 基线
constexpr int16_t BAR_SEGS   = 30;    // 0..180 km/h，每段 6 km/h
constexpr int16_t BAR_MAX    = 180;
constexpr int16_t BAR_SEG_W  = 5;
constexpr int16_t BAR_PITCH  = 7;
constexpr int16_t BAR_X0     = 104;
constexpr int16_t BAR_Y      = 202;
constexpr int16_t BAR_H      = 13;
constexpr int16_t TICK_BASE  = 233;
constexpr int16_t LCX        = 48;    // 左窄栏水平中心
constexpr int16_t GEAR_BASE  = 84;
constexpr int16_t GEAR_UL_Y  = 92;
constexpr int16_t GEAR_UL_W  = 16;
constexpr int16_t GEAR_UL_H  = 3;
constexpr int16_t BATT_X = 16, BATT_Y = 124, BATT_W = 56, BATT_H = 30, BATT_R = 8;
constexpr int16_t BATT_NUB_X = 72, BATT_NUB_Y = 132, BATT_NUB_W = 6, BATT_NUB_H = 14;
constexpr int16_t BATT_IN_X = 22, BATT_IN_Y = 130, BATT_IN_W = 44, BATT_IN_H = 18;
constexpr int16_t SOC_BASE   = 208;

// 区域合成缓冲（最大用途：2 位大号车速 202x164 ≈ 33,128 px）
constexpr int kScratchPx = 34000;
uint16_t s_fb[kScratchPx];

// 顶栏右侧版式（依赖字宽，begin() 里算好）
int16_t g_topHzX = 293;
int16_t g_topNumRight = 291;
int16_t g_topSlotX = 267;
int16_t g_topRegionX = 265;
int16_t g_topRegionW = 46;

int16_t speedBarCount(int16_t kmh) {
  if (kmh <= 0) return 0;
  if (kmh >= BAR_MAX) return BAR_SEGS;
  return (int16_t)(((int32_t)kmh * BAR_SEGS + BAR_MAX / 2) / BAR_MAX);
}

// 直接走 SPI 读控制器寄存器（tft_ 库初始化前调用，只读不改屏状态）
uint32_t readControllerId(uint8_t cmd, uint8_t dummyBytes) {
  pinMode(TFT_CS, OUTPUT);
  pinMode(TFT_DC, OUTPUT);
  digitalWrite(TFT_CS, HIGH);
  SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
  digitalWrite(TFT_CS, LOW);
  digitalWrite(TFT_DC, LOW);   // 命令
  SPI.transfer(cmd);
  digitalWrite(TFT_DC, HIGH);  // 数据
  while (dummyBytes--) SPI.transfer(0);
  uint32_t id = 0;
  for (uint8_t i = 0; i < 3; ++i) id = (id << 8) | SPI.transfer(0);
  digitalWrite(TFT_CS, HIGH);
  SPI.endTransaction();
  return id;
}

void clampRect(int16_t &x, int16_t &y, int16_t &w, int16_t &h) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > SCREEN_W) w = SCREEN_W - x;
  if (y + h > SCREEN_H) h = SCREEN_H - y;
  if (w < 0) w = 0;
  if (h < 0) h = 0;
}

}  // namespace

HudUi::HudUi() : tft_(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCK, TFT_RST, TFT_MISO) {}

void HudUi::push(int16_t x, int16_t y, int16_t w, int16_t h) {
  if (w <= 0 || h <= 0) return;
  tft_.drawRGBBitmap(x, y, s_fb, w, h);
}

void HudUi::begin() {
  // 先初始化屏幕并铺底色，再开背光，避免上电白屏闪烁
  SPI.begin(TFT_SCK, TFT_MISO, TFT_MOSI, TFT_CS);

  // 打印屏控制器 ID，方便判断手里这块屏到底是 ILI9341 还是 ST7789/ST7735
  //   ILI9341  读 0xD3（4 个 dummy）→ 00 93 41
  //   ST7789/ST7735 读 0x04（1 个 dummy）→ 85 85 52 / 7C 89 F0 等
  Serial.printf("[TFT] controller ID: D3=%06lX  04=%06lX  (ILI9341 expects 009341)\n",
                (unsigned long)readControllerId(0xD3, 4),
                (unsigned long)readControllerId(0x04, 1));

  tft_.begin(TFT_SPI_FREQUENCY);
  tft_.setRotation(TFT_ROTATION);
  tft_.fillScreen(hudPack565(C_BG));
  tft_.setTextWrap(false);

  // 顶栏右侧：3 位帧率数字槽（右对齐）+ Hz 的固定版式
  const int16_t hzW = hudTextWidth(hud_font_top, "Hz");
  const int16_t digitW = hudTextWidth(hud_font_top, "0");
  g_topHzX = TOP_RIGHT - hzW;
  g_topNumRight = g_topHzX - 2;
  g_topSlotX = g_topNumRight - 3 * digitW;
  g_topRegionX = g_topSlotX - 3;
  g_topRegionW = (TOP_RIGHT + 2) - g_topRegionX;

  drawStatic();

  if (TFT_BL >= 0) {
    pinMode(TFT_BL, OUTPUT);
    digitalWrite(TFT_BL, TFT_BL_ON);
  }

  // 首帧先画成「等待连接 / ---」
  HudState empty;
  update(empty, false, 0, true);
}

void HudUi::drawStatic() {
  // 单位 km/h
  drawUnit();
  // 刻度 0 / 60 / 120 / 180
  {
    const int16_t rx = 96, ry = 218, rw = 224, rh = 22;
    hudFill(s_fb, rw, rh, C_BG);
    const int16_t x1 = BAR_X0 + BAR_SEGS * BAR_PITCH - 2 - 1;
    const int16_t vals[4] = {0, 60, 120, 180};
    for (uint8_t k = 0; k < 4; ++k) {
      char buf[6];
      snprintf(buf, sizeof(buf), "%d", (int)vals[k]);
      const int16_t w = hudTextWidth(hud_font_tick, buf);
      int16_t px;
      if (k == 0) {
        px = BAR_X0;
      } else if (k == 3) {
        px = x1 - w + 1;
      } else {
        const int16_t cx = BAR_X0 + (int16_t)lroundf((float)(x1 - BAR_X0) * vals[k] / (float)BAR_MAX);
        px = cx - w / 2;
      }
      hudDrawText(s_fb, rw, rh, rx, ry, hud_font_tick, px, TICK_BASE, buf, C_TICK, C_TICK);
    }
    push(rx, ry, rw, rh);
  }
  // 电池外框（极柱 + 挖空；内部填充由 drawSoc 绘制）
  {
    const int16_t rx = 12, ry = 120, rw = 72, rh = 40;
    hudFill(s_fb, rw, rh, C_BG);
    hudPaintRoundRect(s_fb, rw, rh, BATT_X - rx, BATT_Y - ry, BATT_W, BATT_H, BATT_R, C_TEXT, C_TEXT);
    hudPaintRoundRect(s_fb, rw, rh, BATT_NUB_X - rx, BATT_NUB_Y - ry, BATT_NUB_W, BATT_NUB_H, 2.5f, C_TEXT, C_TEXT);
    hudPaintRoundRect(s_fb, rw, rh, (BATT_X + 3) - rx, (BATT_Y + 3) - ry, BATT_W - 6, BATT_H - 6, 5.5f, C_BG, C_BG);
    push(rx, ry, rw, rh);
  }
}

void HudUi::drawUnit() {
  const int16_t textW = hudTextWidth(hud_font_unit, "km/h");
  const int16_t rx = RCX - textW / 2 - 6;
  const int16_t ry = 168;
  const int16_t rw = textW + 12;
  const int16_t rh = 28;
  hudFill(s_fb, rw, rh, C_BG);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_unit, RCX - textW / 2, UNIT_BASE,
              "km/h", C_UNIT, C_UNIT);
  push(rx, ry, rw, rh);
}

void HudUi::update(const HudState &s, bool linkUp, uint8_t hz, bool force) {
  const bool validChanged = (s.valid != last_.valid);

  // ---- 顶栏：连接状态 / 帧率 ----
  if (force || linkUp != last_.linkUp) {
    drawStatusText(linkUp);
    last_.linkUp = linkUp;
  }
  if (force || hz != last_.hz) {
    drawHz(hz);
    last_.hz = hz;
  }

  // ---- 车速 + 速度条（重绘后补画可能被大区域覆盖的 km/h 与顶栏帧率）----
  int spd = -1;
  if (s.valid) {
    spd = (int)lroundf(s.speedKmh);
    if (spd < 0) spd = 0;
    if (spd > 999) spd = 999;
  }
  if (force || validChanged || spd != last_.spd) {
    drawSpeed(s);
    drawSpeedBar(spd);
    drawUnit();
    drawHz(last_.hz);
    last_.spd = spd;
  }

  // ---- 档位（P R N D）----
  if (force || validChanged || s.gear != last_.gear) {
    drawGear(s);
    last_.gear = s.gear;
  }

  // ---- 电量（电池填充 + 百分比）----
  if (force || validChanged || s.soc != last_.soc) {
    drawSoc(s);
    last_.soc = s.soc;
  }

  last_.valid = s.valid;
  last_.fromTest = s.fromTest;
  last_.adbRecovering = s.adbRecovering;
}

void HudUi::drawStatusText(bool linkUp) {
  const int16_t rx = 6, ry = 4, rw = 88, rh = 24;
  hudFill(s_fb, rw, rh, C_BG);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_cn, STATUS_X, TOP_BASE,
              linkUp ? "蓝牙已连接" : "等待连接", C_TOPBAR, C_TOPBAR);
  push(rx, ry, rw, rh);
}

void HudUi::drawHz(uint8_t hz) {
  char buf[8];
  snprintf(buf, sizeof(buf), "%u", (unsigned)hz);
  const int16_t nw = hudTextWidth(hud_font_top, buf);
  const int16_t rx = g_topRegionX, ry = 4, rw = g_topRegionW, rh = 22;
  hudFill(s_fb, rw, rh, C_BG);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_top, g_topNumRight - nw, TOP_BASE, buf, C_TOPBAR, C_TOPBAR);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_top, g_topHzX, TOP_BASE, "Hz", C_TICK, C_TICK);
  push(rx, ry, rw, rh);
}

void HudUi::drawSpeed(const HudState &s) {
  char buf[8];
  const bool ok = s.valid;
  const HudFont *f = &hud_font_big3;
  if (ok) {
    int spd = (int)lroundf(s.speedKmh);
    if (spd < 0) spd = 0;
    if (spd > 999) spd = 999;
    snprintf(buf, sizeof(buf), "%d", spd);
    f = (spd >= 100) ? &hud_font_big3 : &hud_font_big2;
  } else {
    strcpy(buf, "---");
  }

  const int16_t w = hudTextWidth(*f, buf);
  const int16_t penX = RCX - w / 2;
  const int16_t base = SPEED_CY + (f->ascent - f->descent) / 2;
  // 区域：文字包围盒 + 辉光/抗锯齿余量 14px
  int16_t rx = penX - 14;
  int16_t ry = base - f->ascent - 14;
  int16_t rw = w + 28;
  int16_t rh = f->ascent + f->descent + 28;
  clampRect(rx, ry, rw, rh);
  if (rw <= 0 || rh <= 0) return;
  if (rw * rh > kScratchPx) return;  // 防御：不应发生

  hudFill(s_fb, rw, rh, C_BG);
  if (ok) {
    hudDrawTextGlow(s_fb, rw, rh, rx, ry, *f, penX, base, buf, C_GLOW, 230);
    hudDrawText(s_fb, rw, rh, rx, ry, *f, penX, base, buf, C_TEXT_TOP, C_TEXT_BOT);
  } else {
    hudDrawText(s_fb, rw, rh, rx, ry, *f, penX, base, buf, C_NODATA_T, C_NODATA_B);
  }
  push(rx, ry, rw, rh);
}

void HudUi::drawSpeedBar(int spd) {
  const int16_t lit = (spd < 0) ? 0 : speedBarCount((int16_t)(spd > 999 ? 999 : spd));
  if (lit == last_.barLit) return;
  const int16_t rx = 100, ry = 198, rw = 216, rh = 22;
  hudFill(s_fb, rw, rh, C_BG);
  for (int16_t i = 0; i < BAR_SEGS; ++i) {
    hudPaintRoundRect(s_fb, rw, rh, (float)(BAR_X0 - rx + i * BAR_PITCH), (float)(BAR_Y - ry),
                      BAR_SEG_W, BAR_H, 2.5f, C_TRACK, C_TRACK);
  }
  for (int16_t i = 0; i < lit; ++i) {
    hudPaintRoundRect(s_fb, rw, rh, (float)(BAR_X0 - rx + i * BAR_PITCH), (float)(BAR_Y - ry),
                      BAR_SEG_W, BAR_H, 2.5f, C_TEXT_TOP, C_TEXT_BOT);
  }
  push(rx, ry, rw, rh);
  last_.barLit = lit;
}

void HudUi::drawGear(const HudState &s) {
  const int16_t rx = 0, ry = 50, rw = 96, rh = 50;
  hudFill(s_fb, rw, rh, C_BG);
  const int8_t active = (s.valid && s.gear <= 3) ? (int8_t)s.gear : -1;
  const char *names = "PRND";
  const int16_t totalW = hudTextWidth(hud_font_gear, names);
  int16_t x = LCX - totalW / 2;
  for (int8_t i = 0; i < 4; ++i) {
    char ch[2] = {names[i], 0};
    const int16_t adv = hudTextWidth(hud_font_gear, ch);
    const HudRgb col = (i == active) ? C_TEXT : C_DIM;
    hudDrawText(s_fb, rw, rh, rx, ry, hud_font_gear, x, GEAR_BASE, ch, col, col);
    if (i == active) {
      hudPaintRoundRect(s_fb, rw, rh, (float)(x + adv / 2 - GEAR_UL_W / 2), (float)(GEAR_UL_Y - ry),
                        GEAR_UL_W, GEAR_UL_H, 1.5f, C_TEXT, C_TEXT);
    }
    x += adv;
  }
  push(rx, ry, rw, rh);
}

void HudUi::drawSoc(const HudState &s) {
  const bool ok = s.valid && s.soc <= 100;

  // ---- 电量百分比 ----
  {
    char buf[8];
    if (ok) {
      snprintf(buf, sizeof(buf), "%u%%", (unsigned)s.soc);
    } else {
      strcpy(buf, "--");
    }
    const int16_t rx = 8, ry = 180, rw = 80, rh = 36;
    const int16_t w = hudTextWidth(hud_font_soc, buf);
    hudFill(s_fb, rw, rh, C_BG);
    hudDrawText(s_fb, rw, rh, rx, ry, hud_font_soc, LCX - w / 2, SOC_BASE, buf, C_TEXT, C_TEXT);
    push(rx, ry, rw, rh);
  }

  // ---- 电池内部填充（区域限制在挖空内部，不碰外框）----
  {
    int16_t fw = 0;
    if (ok && s.soc > 0) {
      fw = (int16_t)((uint32_t)BATT_IN_W * s.soc / 100);
      if (fw < 5) fw = 5;
    }
    const int16_t rx = 21, ry = 129, rw = 46, rh = 21;
    hudFill(s_fb, rw, rh, C_BG);
    if (fw > 0) {
      hudPaintRoundRect(s_fb, rw, rh, (float)(BATT_IN_X - rx), (float)(BATT_IN_Y - ry),
                        fw, BATT_IN_H, 3.5f, C_TEXT_TOP, C_TEXT_BOT);
    }
    push(rx, ry, rw, rh);
  }
}

#endif  // HUD_DISPLAY == HUD_DISPLAY_ILI9341
