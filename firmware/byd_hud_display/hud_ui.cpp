// ILI9341 320x240 彩屏界面后端（HUD_DISPLAY == HUD_DISPLAY_ILI9341 时编译）
// 风格：深色底 + 白色圆体文字，无七段液晶效果。
// 布局：顶部一行（连接状态 / 实时接收帧率）；左侧大号车速 + 居中 km/h；
//       右侧窄列（档位 / 电量百分比 + 电量条）。
// 字体：由 scripts/gen_hud_fonts.py 从圆体生成的 1bpp 点阵（hud_fonts.h）。
#include "hud_ui.h"

#if HUD_DISPLAY == HUD_DISPLAY_ILI9341

#include <SPI.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "hud_fonts.h"

namespace {

constexpr int16_t SCREEN_W = 320;
constexpr int16_t SCREEN_H = 240;

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

constexpr uint16_t COL_BG    = rgb565(9, 11, 17);
constexpr uint16_t COL_LINE  = rgb565(38, 45, 62);
constexpr uint16_t COL_GHOST = rgb565(28, 33, 47);
constexpr uint16_t COL_TEXT  = rgb565(240, 244, 250);

// ---- 版式 ----
constexpr int16_t DIVIDER_Y   = 38;    // 顶部状态栏下沿
constexpr int16_t DIVIDER_X   = 234;   // 左侧车速区 / 右侧档位电量区 分隔线
constexpr int16_t DIVIDER_Y0  = 54;
constexpr int16_t DIVIDER_H   = 174;
constexpr int16_t TOP_BASE    = 25;    // 顶部文字基线
constexpr int16_t TOP_RIGHT   = 308;   // 顶部右侧对齐边
constexpr int16_t STATUS_X    = 14;
constexpr int16_t LEFT_CX     = 117;   // 左侧区域水平中心（0..234）
constexpr int16_t RIGHT_CX    = 277;   // 右侧列水平中心（246..308）
constexpr int16_t SPEED_BASE  = 170;   // 大号车速基线（墨迹约 y=60..172）
constexpr int16_t UNIT_BASE   = 222;   // km/h 基线
constexpr int16_t GEAR_BASE   = 120;
constexpr int16_t SOC_BASE    = 162;
constexpr int16_t BAR_X = 246, BAR_Y = 178, BAR_W = 62, BAR_H = 10;

// 顶部右侧版式（依赖字宽，begin() 里算好）
int16_t g_topLabelX = 120;
int16_t g_topNumRight = 276;
int16_t g_topHzX = 278;

// ---- 点阵字工具 ----
uint32_t nextUtf8(const char *&s) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(s);
  uint32_t cp;
  if (p[0] < 0x80) {
    cp = p[0];
    s += 1;
  } else if ((p[0] & 0xE0) == 0xC0) {
    cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    s += 2;
  } else if ((p[0] & 0xF0) == 0xE0) {
    cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    s += 3;
  } else {
    cp = 0;
    s += 4;
  }
  return cp;
}

const HudGlyph *findGlyph(const HudFont &f, uint32_t cp) {
  for (uint8_t i = 0; i < f.count; ++i) {
    if (f.glyphs[i].cp == cp) return &f.glyphs[i];
  }
  return nullptr;
}

int16_t textWidth(const HudFont &f, const char *s) {
  int16_t w = 0;
  while (*s) {
    const HudGlyph *g = findGlyph(f, nextUtf8(s));
    if (g) w += g->adv;
  }
  return w;
}

// 把 1bpp 字形按行拆成连续 1 段，用 drawFastHLine 输出（SPI 调用少、速度快）
void drawGlyphInk(Adafruit_ILI9341 &tft, const HudGlyph &g, int16_t penX, int16_t baseline, uint16_t color) {
  if (g.w == 0) return;
  const uint8_t rowBytes = (uint8_t)((g.w + 7) >> 3);
  for (uint8_t y = 0; y < g.h; ++y) {
    const uint8_t *row = g.bits + (uint16_t)y * rowBytes;
    int16_t x = 0;
    while (x < g.w) {
      while (x < g.w && !(row[x >> 3] & (0x80 >> (x & 7)))) ++x;
      const int16_t start = x;
      while (x < g.w && (row[x >> 3] & (0x80 >> (x & 7)))) ++x;
      if (x > start) {
        tft.drawFastHLine(penX + g.xoff + start, baseline + g.yoff + y, x - start, color);
      }
    }
  }
}

// 静态文字（只画墨迹，背景由调用方保证）
void drawText(Adafruit_ILI9341 &tft, const HudFont &f, int16_t x, int16_t baseline,
              const char *s, uint16_t color) {
  while (*s) {
    const HudGlyph *g = findGlyph(f, nextUtf8(s));
    if (!g) continue;
    drawGlyphInk(tft, *g, x, baseline, color);
    x += g->adv;
  }
}

// 动态文字重绘（防闪 + 无残影）：
//  - 逐字先擦掉自己的前进格（背景色）再画新墨迹，避免整段先清空造成的闪白；
//  - 新旧文字宽度不同时，额外擦掉旧文字左右多出来的部分。
void drawTextTracked(Adafruit_ILI9341 &tft, const HudFont &f, int16_t penX, int16_t baseline,
                     const char *s, uint16_t color, uint16_t bg,
                     int16_t &oldL, int16_t &oldR, bool &oldOk) {
  const int16_t bandTop = baseline - f.ascent;
  const int16_t bandH = f.ascent + f.descent;
  const int16_t newL = penX;
  const int16_t newR = penX + textWidth(f, s);
  if (oldOk) {
    if (oldL < newL) tft.fillRect(oldL, bandTop, newL - oldL, bandH, bg);
    if (oldR > newR) tft.fillRect(newR, bandTop, oldR - newR, bandH, bg);
  }
  int16_t x = penX;
  const char *p = s;
  while (*p) {
    const HudGlyph *g = findGlyph(f, nextUtf8(p));
    if (!g) continue;
    if (g->adv > 0) tft.fillRect(x, bandTop, g->adv, bandH, bg);
    drawGlyphInk(tft, *g, x, baseline, color);
    x += g->adv;
  }
  oldL = newL;
  oldR = newR;
  oldOk = true;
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

}  // namespace

HudUi::HudUi() : tft_(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCK, TFT_RST, TFT_MISO) {}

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
  tft_.fillScreen(COL_BG);
  tft_.setTextWrap(false);

  // 顶部右侧：标签 + 3 位数字槽（右对齐）+ Hz 的版式，固定位置避免每秒跳动
  const int16_t labelW = textWidth(hud_font_cn, "实时接收帧率");
  const int16_t slot3 = 3 * textWidth(hud_font_top, "0");
  const int16_t hzW = textWidth(hud_font_top, "Hz");
  g_topHzX = TOP_RIGHT - hzW;
  g_topNumRight = g_topHzX - 2;
  const int16_t slotX = g_topNumRight - slot3;
  g_topLabelX = slotX - 8 - labelW;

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
  tft_.fillScreen(COL_BG);

  // 分隔线
  tft_.drawFastHLine(0, DIVIDER_Y, SCREEN_W, COL_LINE);
  tft_.drawFastVLine(DIVIDER_X, DIVIDER_Y0, DIVIDER_H, COL_LINE);

  // 顶部静态文字
  drawText(tft_, hud_font_cn, g_topLabelX, TOP_BASE, "实时接收帧率", COL_TEXT);
  drawText(tft_, hud_font_top, g_topHzX, TOP_BASE, "Hz", COL_TEXT);

  // 单位 km/h 居中
  const int16_t unitW = textWidth(hud_font_unit, "km/h");
  drawText(tft_, hud_font_unit, LEFT_CX - unitW / 2, UNIT_BASE, "km/h", COL_TEXT);

  // 电量条底轨（圆角）
  tft_.fillRoundRect(BAR_X, BAR_Y, BAR_W, BAR_H, BAR_H / 2, COL_GHOST);
}

void HudUi::update(const HudState &s, bool linkUp, uint8_t hz, bool force) {
  const bool validChanged = (s.valid != last_.valid);

  // ---- 顶部：连接状态 / 实时接收帧率 ----
  if (force || linkUp != last_.linkUp) {
    drawStatusText(linkUp);
    last_.linkUp = linkUp;
  }
  if (force || hz != last_.hz) {
    drawHz(hz);
    last_.hz = hz;
  }

  // ---- 车速 ----
  int spd = -1;
  if (s.valid) {
    spd = (int)lroundf(s.speedKmh);
    if (spd < 0) spd = 0;
    if (spd > 999) spd = 999;
  }
  if (force || validChanged || spd != last_.spd) {
    drawSpeed(s);
    last_.spd = spd;
  }

  // ---- 档位 ----
  if (force || validChanged || s.gear != last_.gear) {
    drawGear(s);
    last_.gear = s.gear;
  }

  // ---- 电量（百分比 + 电量条）----
  if (force || validChanged || s.soc != last_.soc) {
    drawSoc(s);
    last_.soc = s.soc;
  }

  last_.valid = s.valid;
  last_.fromTest = s.fromTest;
  last_.adbRecovering = s.adbRecovering;
}

void HudUi::drawStatusText(bool linkUp) {
  // 连接状态变化不频繁，直接整块清掉左侧状态区再画
  tft_.fillRect(0, 0, g_topLabelX - 8, DIVIDER_Y, COL_BG);
  drawText(tft_, hud_font_cn, STATUS_X, TOP_BASE, linkUp ? "蓝牙已连接" : "等待连接", COL_TEXT);
}

void HudUi::drawHz(uint8_t hz) {
  char buf[8];
  snprintf(buf, sizeof(buf), "%u", (unsigned)hz);
  const int16_t w = textWidth(hud_font_top, buf);
  drawTextTracked(tft_, hud_font_top, g_topNumRight - w, TOP_BASE, buf,
                  COL_TEXT, COL_BG, last_.hzL, last_.hzR, last_.hzOk);
}

void HudUi::drawSpeed(const HudState &s) {
  char buf[8];
  if (s.valid) {
    int spd = (int)lroundf(s.speedKmh);
    if (spd < 0) spd = 0;
    if (spd > 999) spd = 999;
    snprintf(buf, sizeof(buf), "%d", spd);
  } else {
    strcpy(buf, "---");
  }
  const int16_t w = textWidth(hud_font_big, buf);
  drawTextTracked(tft_, hud_font_big, LEFT_CX - w / 2, SPEED_BASE, buf,
                  COL_TEXT, COL_BG, last_.spdL, last_.spdR, last_.spdOk);
}

void HudUi::drawGear(const HudState &s) {
  char buf[2] = {'-', 0};
  if (s.valid && s.gear <= 3) buf[0] = "PRND"[s.gear];
  const int16_t w = textWidth(hud_font_gear, buf);
  drawTextTracked(tft_, hud_font_gear, RIGHT_CX - w / 2, GEAR_BASE, buf,
                  COL_TEXT, COL_BG, last_.gearL, last_.gearR, last_.gearOk);
}

void HudUi::drawSoc(const HudState &s) {
  const bool ok = s.valid && s.soc <= 100;
  char buf[8];
  if (ok) {
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)s.soc);
  } else {
    strcpy(buf, "--");
  }
  const int16_t w = textWidth(hud_font_soc, buf);
  drawTextTracked(tft_, hud_font_soc, RIGHT_CX - w / 2, SOC_BASE, buf,
                  COL_TEXT, COL_BG, last_.socL, last_.socR, last_.socOk);

  // 电量条：面积很小（62x10），整条重绘即可，不闪
  tft_.fillRoundRect(BAR_X, BAR_Y, BAR_W, BAR_H, BAR_H / 2, COL_GHOST);
  if (ok && s.soc > 0) {
    int16_t fw = (int16_t)((uint32_t)BAR_W * s.soc / 100);
    if (fw < BAR_H) fw = BAR_H;
    tft_.fillRoundRect(BAR_X, BAR_Y, fw, BAR_H, BAR_H / 2, COL_TEXT);
  }
}

#endif  // HUD_DISPLAY == HUD_DISPLAY_ILI9341
