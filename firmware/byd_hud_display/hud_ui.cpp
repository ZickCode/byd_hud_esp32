// ILI9341 320x240 彩屏界面后端（HUD_DISPLAY == HUD_DISPLAY_ILI9341 时编译）
// 风格：深色底 + 细字重抗锯齿窄体（Barlow Condensed Light）极简布局。
// 渲染：所有文字/圆角形状先合成到 RGB565 区域缓冲（8-bit alpha 混合、垂直渐变、
//       大号车速带暖色高斯辉光），再一次推送到屏（drawRGBBitmap），无锯齿、无闪烁。
// 布局（横屏 320x240，主体居中 + 四角绝对定位，无分隔线）：
//   主体：大居中车速（2 位更大 / 3 位稍小；>100 纯黄、>144 纯红）+ 底部通栏连续圆角速度条
//   左上：蓝牙状态（绿/红）+ 档位字母；右上：实时接收帧率
//   左下：电量百分比；右下：km/h（两者都在速度条上方）
//   车速采用等宽数字槽，按位脏检测只重绘变化的数字位，数字变化顺滑不整块刷屏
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
constexpr HudRgb C_TEXT      = {236, 240, 248};   // 档位 / 电量百分比
constexpr HudRgb C_DIM       = {92, 100, 116};    // 无数据占位
constexpr HudRgb C_TICK      = {104, 112, 128};   // 速度条刻度
constexpr HudRgb C_HZ        = {120, 128, 144};   // 顶栏帧率
constexpr HudRgb C_TRACK     = {27, 31, 42};      // 速度条底轨
constexpr HudRgb C_UNIT      = {156, 164, 178};   // km/h
constexpr HudRgb C_GREEN     = {70, 218, 136};    // 已连接
constexpr HudRgb C_RED       = {244, 84, 84};     // 未连接

// 车速配色（白渐变 / 警示纯色；黄、红参考红绿灯的纯色）
struct SpeedPalette {
  HudRgb top, bot, glow;
};
constexpr SpeedPalette PAL_NORMAL = {{250, 252, 255}, {224, 230, 242}, {70, 58, 42}};
constexpr SpeedPalette PAL_YELLOW = {{255, 196, 0},   {255, 196, 0},   {78, 58, 0}};
constexpr SpeedPalette PAL_RED    = {{255, 48, 48},   {255, 48, 48},   {84, 12, 12}};
constexpr HudRgb C_NODATA_T  = {150, 158, 173};   // 无效车速（上）
constexpr HudRgb C_NODATA_B  = {112, 120, 136};   // 无效车速（下）

// ---- 版式 ----
constexpr int16_t MARGIN     = 16;    // 屏幕四周留白
constexpr int16_t TOP_RIGHT  = SCREEN_W - MARGIN;
constexpr int16_t STATUS_X   = MARGIN;
constexpr int16_t STATUS_BASE = 20;   // 左上状态基线
constexpr int16_t GEAR_X     = MARGIN;
constexpr int16_t GEAR_BASE  = 72;    // 左上档位基线
constexpr int16_t SOC_X      = MARGIN;
constexpr int16_t SOC_BASE   = 176;   // 左下电量基线（在速度条上方，不重叠）
constexpr int16_t UNIT_BASE  = 176;   // 右下 km/h 基线（与电量同高）
constexpr int16_t HZ_BASE    = 20;    // 右上帧率基线
constexpr int16_t SCX        = SCREEN_W / 2;  // 车速水平居中
constexpr int16_t SPEED_CY   = 106;   // 车速墨迹垂直中心
constexpr int16_t BAR_X      = MARGIN;
constexpr int16_t BAR_W      = SCREEN_W - 2 * MARGIN;  // 通栏 288，到 304
constexpr int16_t BAR_Y      = 188;
constexpr int16_t BAR_H      = 16;
constexpr float   BAR_R      = 8.0f;
constexpr int16_t BAR_MAX    = 180;   // 速度条满量程 km/h
constexpr int16_t TICK_BASE  = 226;

// 区域合成缓冲（最大用途：3 位大号车速 217x148 ≈ 32,116 px）
constexpr int kScratchPx = 34000;
uint16_t s_fb[kScratchPx];

// 顶栏右侧版式（依赖字宽，begin() 里算好）
int16_t g_topHzX = 0;
int16_t g_topNumRight = 0;
int16_t g_topRegionX = 0;
int16_t g_topRegionW = 0;

// 车速分档：0 = 正常（白），1 = 黄（>100），2 = 红（>144）
inline int8_t speedClass(int16_t kmh) {
  if (kmh > 144) return 2;
  if (kmh > 100) return 1;
  return 0;
}

inline const SpeedPalette &paletteOf(int8_t cls) {
  return (cls >= 2) ? PAL_RED : (cls == 1 ? PAL_YELLOW : PAL_NORMAL);
}

inline int16_t barFillWidth(int16_t kmh) {
  if (kmh <= 0) return 0;
  if (kmh >= BAR_MAX) return BAR_W;
  int32_t fw = ((int32_t)kmh * BAR_W + BAR_MAX / 2) / BAR_MAX;
  return (int16_t)fw;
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
  g_topNumRight = g_topHzX - 4;
  g_topRegionX = g_topNumRight - 3 * digitW - 4;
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
  // 速度条刻度 0 / 60 / 120 / 180
  const int16_t rx = 10, ry = 214, rw = 300, rh = 18;
  hudFill(s_fb, rw, rh, C_BG);
  const int16_t vals[4] = {0, 60, 120, 180};
  for (uint8_t k = 0; k < 4; ++k) {
    char buf[6];
    snprintf(buf, sizeof(buf), "%d", (int)vals[k]);
    const int16_t w = hudTextWidth(hud_font_tick, buf);
    int16_t px;
    if (k == 0) {
      px = BAR_X;
    } else if (k == 3) {
      px = BAR_X + BAR_W - w;
    } else {
      const int16_t cx = BAR_X + (int16_t)lroundf((float)BAR_W * vals[k] / (float)BAR_MAX);
      px = cx - w / 2;
    }
    hudDrawText(s_fb, rw, rh, rx, ry, hud_font_tick, px, TICK_BASE, buf, C_TICK, C_TICK);
  }
  push(rx, ry, rw, rh);
}

void HudUi::drawUnit() {
  const int16_t textW = hudTextWidth(hud_font_unit, "km/h");
  const int16_t rx = TOP_RIGHT - textW - 8;
  const int16_t ry = 155;
  const int16_t rw = textW + 16;
  const int16_t rh = 26;
  hudFill(s_fb, rw, rh, C_BG);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_unit, TOP_RIGHT - textW, UNIT_BASE,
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
    drawSpeed(s, force);
    drawSpeedBar(spd, force);
    drawUnit();
    drawHz(last_.hz);
    // 大号车速区域可能压到顶栏状态/档位/电量的边缘，补画一遍保证不被擦掉
    drawStatusText(last_.linkUp);
    drawGear(s);
    drawSoc(s);
    last_.spd = spd;
  }

  // ---- 档位（左上角单个字母）----
  if (force || validChanged || s.gear != last_.gear) {
    drawGear(s);
    last_.gear = s.gear;
  }

  // ---- 电量百分比（左下角）----
  if (force || validChanged || s.soc != last_.soc) {
    drawSoc(s);
    last_.soc = s.soc;
  }

  last_.valid = s.valid;
  last_.fromTest = s.fromTest;
  last_.adbRecovering = s.adbRecovering;
}

void HudUi::drawStatusText(bool linkUp) {
  const int16_t rx = 10, ry = 4, rw = 80, rh = 24;
  const HudRgb col = linkUp ? C_GREEN : C_RED;
  hudFill(s_fb, rw, rh, C_BG);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_cn, STATUS_X, STATUS_BASE,
              linkUp ? "蓝牙已连接" : "等待连接", col, col);
  push(rx, ry, rw, rh);
}

void HudUi::drawHz(uint8_t hz) {
  char buf[8];
  snprintf(buf, sizeof(buf), "%u", (unsigned)hz);
  const int16_t nw = hudTextWidth(hud_font_top, buf);
  const int16_t rx = g_topRegionX, ry = 4, rw = g_topRegionW, rh = 22;
  hudFill(s_fb, rw, rh, C_BG);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_top, g_topNumRight - nw, HZ_BASE, buf, C_HZ, C_HZ);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_top, g_topHzX, HZ_BASE, "Hz", C_HZ, C_HZ);
  push(rx, ry, rw, rh);
}

void HudUi::drawSpeedSlot(const HudFont &f, int16_t blockX, int16_t slotW, int16_t idx,
                          int16_t base, char ch, int8_t cls, bool withGlyph) {
  const int16_t pad = 12;
  int16_t rx = blockX + idx * slotW - pad;
  int16_t ry = base - f.ascent - pad;
  int16_t rw = slotW + 2 * pad;
  int16_t rh = f.ascent + f.descent + 2 * pad;
  clampRect(rx, ry, rw, rh);
  if (rw <= 0 || rh <= 0) return;
  if (rw * rh > kScratchPx) return;  // 防御：单槽区域约 1.3万~1.8万像素

  hudFill(s_fb, rw, rh, C_BG);
  if (withGlyph) {
    char b[2] = {ch, 0};
    const int16_t gw = hudTextWidth(f, b);
    const int16_t penX = blockX + idx * slotW + (slotW - gw) / 2;
    if (cls <= 2) {
      const SpeedPalette &pal = paletteOf(cls);
      hudDrawTextGlow(s_fb, rw, rh, rx, ry, f, penX, base, b, pal.glow, 230);
      hudDrawText(s_fb, rw, rh, rx, ry, f, penX, base, b, pal.top, pal.bot);
    } else {
      hudDrawText(s_fb, rw, rh, rx, ry, f, penX, base, b, C_NODATA_T, C_NODATA_B);
    }
  }
  push(rx, ry, rw, rh);
}

void HudUi::drawSpeed(const HudState &s, bool force) {
  char buf[8];
  const HudFont *f;
  int8_t fontId, cls;
  if (s.valid) {
    int spd = (int)lroundf(s.speedKmh);
    if (spd < 0) spd = 0;
    if (spd > 999) spd = 999;
    snprintf(buf, sizeof(buf), "%d", spd);
    fontId = (spd >= 100) ? 1 : 0;
    f = fontId ? &hud_font_big3 : &hud_font_big2;
    cls = speedClass((int16_t)spd);
  } else {
    strcpy(buf, "---");
    fontId = 1;
    f = &hud_font_big3;
    cls = 3;
  }

  const int16_t n = (int16_t)strlen(buf);
  const int16_t slotW = hudTextWidth(*f, "0");  // 等宽数字槽（'0' 最宽）
  const int16_t base = SPEED_CY + (f->ascent - f->descent) / 2;

  // 位数或字号变化：清掉旧的所有数字位（极少发生），再全部重画新数字
  const bool layoutChanged = (n != last_.spdCount) || (fontId != last_.spdFontId);
  if (last_.spdCount > 0 && (force || layoutChanged)) {
    const HudFont *of = (last_.spdFontId == 0) ? &hud_font_big2 : &hud_font_big3;
    const int16_t oldBlockX = SCX - (last_.spdCount * last_.spdSlotW) / 2;
    for (int16_t i = 0; i < last_.spdCount; ++i) {
      drawSpeedSlot(*of, oldBlockX, last_.spdSlotW, i, last_.spdBase, 0, 3, false);
    }
    last_.spdSlot[0] = last_.spdSlot[1] = last_.spdSlot[2] = -1;
  }

  const int16_t blockX = SCX - (n * slotW) / 2;
  for (int16_t i = 0; i < n; ++i) {
    const char ch = buf[i];
    const int32_t key = ((int32_t)fontId << 24) | ((int32_t)cls << 20) | (uint8_t)ch;
    if (!force && key == last_.spdSlot[i]) continue;  // 该位没变，不重绘
    drawSpeedSlot(*f, blockX, slotW, i, base, ch, (int8_t)cls, true);
    last_.spdSlot[i] = key;
  }

  last_.spdCount = n;
  last_.spdFontId = fontId;
  last_.spdCls = cls;
  last_.spdSlotW = slotW;
  last_.spdBase = base;
}

void HudUi::drawSpeedBar(int spd, bool force) {
  const int16_t fw = (spd < 0) ? 0 : barFillWidth((int16_t)(spd > 999 ? 999 : spd));
  const int8_t cls = (spd < 0) ? 0 : speedClass((int16_t)spd);
  const int16_t key = (int16_t)(fw * 4 + cls);
  if (!force && key == last_.barKey) return;

  const int16_t rx = BAR_X - 2, ry = BAR_Y - 2;
  const int16_t rw = BAR_W + 4, rh = BAR_H + 4;
  hudFill(s_fb, rw, rh, C_BG);
  // 底轨
  hudPaintRoundRect(s_fb, rw, rh, (float)(BAR_X - rx), (float)(BAR_Y - ry),
                    (float)BAR_W, (float)BAR_H, BAR_R, C_TRACK, C_TRACK);
  // 连续填充（圆角随宽度收缩，短条也不会变形）
  if (fw > 0) {
    const SpeedPalette &pal = paletteOf(cls);
    float r = BAR_R;
    if (fw * 0.5f < r) r = fw * 0.5f;
    hudPaintRoundRect(s_fb, rw, rh, (float)(BAR_X - rx), (float)(BAR_Y - ry),
                      (float)fw, (float)BAR_H, r, pal.top, pal.bot);
  }
  push(rx, ry, rw, rh);
  last_.barKey = key;
}

void HudUi::drawGear(const HudState &s) {
  const int16_t rx = 10, ry = 38, rw = 40, rh = 42;
  hudFill(s_fb, rw, rh, C_BG);
  const bool ok = s.valid && s.gear <= 3;
  const char *names = "PRND";
  char ch[2] = {'-', 0};
  if (ok) ch[0] = names[s.gear];
  const HudRgb col = ok ? C_TEXT : C_DIM;
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_gear, GEAR_X, GEAR_BASE, ch, col, col);
  push(rx, ry, rw, rh);
}

void HudUi::drawSoc(const HudState &s) {
  const bool ok = s.valid && s.soc <= 100;
  char buf[8];
  if (ok) {
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)s.soc);
  } else {
    strcpy(buf, "--");
  }
  const int16_t rx = 10, ry = 152, rw = 60, rh = 32;
  hudFill(s_fb, rw, rh, C_BG);
  const HudRgb col = ok ? C_TEXT : C_DIM;
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_soc, SOC_X, SOC_BASE, buf, col, col);
  push(rx, ry, rw, rh);
}

#endif  // HUD_DISPLAY == HUD_DISPLAY_ILI9341
