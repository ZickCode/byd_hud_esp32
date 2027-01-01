// ILI9341 320x240 彩屏界面后端（HUD_DISPLAY == HUD_DISPLAY_ILI9341 时编译）
// 风格：深色底 + 白色圆体文字，极简无彩色（参考 WatchHud v11，适配横屏 320x240）。
// 布局（横屏）：
//   顶栏：左「蓝牙已连接 / 等待连接」小字，右帧率数字（小号 + 静态 Hz）
//   左窄栏：P R N D 四个档位（当前档高亮 + 下划线）、电池图标、电量百分比
//   右大区：大号车速 + km/h + 36 段 0~180 km/h 速度条（带 0/60/120/180 刻度）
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
constexpr uint16_t COL_GHOST = rgb565(28, 33, 47);   // 速度条底轨
constexpr uint16_t COL_DIM   = rgb565(92, 101, 120); // 未选中档位 / 刻度数字
constexpr uint16_t COL_TEXT  = rgb565(240, 244, 250);

// ---- 版式 ----
constexpr int16_t DIV_H_Y      = 30;    // 顶栏下沿横线
constexpr int16_t DIV_V_X      = 96;    // 左窄栏 / 右大区 竖分隔线
constexpr int16_t DIV_V_Y0     = 42;
constexpr int16_t DIV_V_H      = 188;
constexpr int16_t TOP_BASE     = 20;    // 顶栏基线
constexpr int16_t TOP_RIGHT    = 308;   // 顶栏右对齐边
constexpr int16_t STATUS_X     = 12;    // 顶栏左状态文字起点
constexpr int16_t LCX          = 48;    // 左窄栏水平中心（0..96）
constexpr int16_t RCX          = 208;   // 右大区水平中心（96..320）
constexpr int16_t GEAR_BASE    = 84;    // 档位基线（墨迹约 y=60..84）
constexpr int16_t GEAR_CLEAR_Y = 50;
constexpr int16_t GEAR_CLEAR_H = 48;    // 含下划线（到 y=98）
constexpr int16_t GEAR_UL_Y    = 92;    // 当前档下划线
constexpr int16_t GEAR_UL_W    = 14;
constexpr int16_t GEAR_UL_H    = 3;
constexpr int16_t BATT_X = 21, BATT_Y = 126, BATT_W = 50, BATT_H = 30, BATT_R = 6;
constexpr int16_t BATT_NUB_X = 69, BATT_NUB_Y = 134, BATT_NUB_W = 6, BATT_NUB_H = 14;
constexpr int16_t BATT_IN_X = 25, BATT_IN_Y = 130, BATT_IN_W = 42, BATT_IN_H = 22;
constexpr int16_t SOC_BASE     = 208;   // 电量百分比基线（墨迹约 y=188..208）
constexpr int16_t SPEED_BASE   = 150;   // 大号车速基线（墨迹约 y=40..152）
constexpr int16_t UNIT_BASE    = 180;   // km/h 基线
constexpr int16_t BAR_SEGS     = 36;    // 0..180 km/h，每段 5 km/h
constexpr int16_t BAR_MAX_KMH  = 180;
constexpr int16_t BAR_SEG_W    = 4;
constexpr int16_t BAR_PITCH    = 6;     // 段宽 + 2px 间隙
constexpr int16_t BAR_X0       = 101;
constexpr int16_t BAR_Y        = 196;
constexpr int16_t BAR_H        = 14;
constexpr int16_t TICK_BASE    = 227;   // 刻度数字基线（0 / 60 / 120 / 180）

// 顶部右侧版式（依赖字宽，begin() 里算好）
int16_t g_topHzX = 287;
int16_t g_topNumRight = 285;
int16_t g_topSlotX = 252;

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

int16_t speedBarIndexOf(int16_t kmh) {
  if (kmh <= 0) return 0;
  if (kmh >= BAR_MAX_KMH) return BAR_SEGS;
  return (int16_t)(((int32_t)kmh * BAR_SEGS + BAR_MAX_KMH / 2) / BAR_MAX_KMH);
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

  // 顶部右侧：3 位帧率数字槽（右对齐）+ Hz 的固定版式，避免每秒跳动
  const int16_t hzW = textWidth(hud_font_top, "Hz");
  const int16_t slot3 = 3 * textWidth(hud_font_top, "0");
  g_topHzX = TOP_RIGHT - hzW;
  g_topNumRight = g_topHzX - 2;
  g_topSlotX = g_topNumRight - slot3;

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
  tft_.drawFastHLine(0, DIV_H_Y, SCREEN_W, COL_LINE);
  tft_.drawFastVLine(DIV_V_X, DIV_V_Y0, DIV_V_H, COL_LINE);

  // 顶栏右侧静态 Hz
  drawText(tft_, hud_font_top, g_topHzX, TOP_BASE, "Hz", COL_TEXT);

  // 右区单位 km/h 居中
  const int16_t unitW = textWidth(hud_font_unit, "km/h");
  drawText(tft_, hud_font_unit, RCX - unitW / 2, UNIT_BASE, "km/h", COL_TEXT);

  // 速度条底轨（36 段）
  for (int16_t i = 0; i < BAR_SEGS; ++i) {
    tft_.fillRect(BAR_X0 + i * BAR_PITCH, BAR_Y, BAR_SEG_W, BAR_H, COL_GHOST);
  }

  // 速度条刻度数字 0 / 60 / 120 / 180（左右两端贴边对齐，中间居中）
  const int16_t x1 = BAR_X0 + BAR_SEGS * BAR_PITCH - 2 - 1;  // 最右段右边缘
  const int16_t vals[4] = {0, 60, 120, 180};
  for (uint8_t k = 0; k < 4; ++k) {
    char buf[6];
    snprintf(buf, sizeof(buf), "%d", (int)vals[k]);
    const int16_t w = textWidth(hud_font_tick, buf);
    int16_t px;
    if (k == 0) {
      px = BAR_X0;
    } else if (k == 3) {
      px = x1 - w + 1;
    } else {
      const int16_t cx = BAR_X0 + (int16_t)lroundf((float)(x1 - BAR_X0) * vals[k] / (float)BAR_MAX_KMH);
      px = cx - w / 2;
    }
    drawText(tft_, hud_font_tick, px, TICK_BASE, buf, COL_DIM);
  }

  // 电池图标外框（白色描边 + 极柱 + 挖空内部；内部填充由 drawSoc 增量绘制）
  tft_.fillRoundRect(BATT_X, BATT_Y, BATT_W, BATT_H, BATT_R, COL_TEXT);
  tft_.fillRoundRect(BATT_NUB_X, BATT_NUB_Y, BATT_NUB_W, BATT_NUB_H, 2, COL_TEXT);
  tft_.fillRoundRect(BATT_X + 2, BATT_Y + 2, BATT_W - 4, BATT_H - 4, 4, COL_BG);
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

  // ---- 车速 + 速度条 ----
  int spd = -1;
  if (s.valid) {
    spd = (int)lroundf(s.speedKmh);
    if (spd < 0) spd = 0;
    if (spd > 999) spd = 999;
  }
  if (force || validChanged || spd != last_.spd) {
    drawSpeed(s);
    drawSpeedBar(spd);
    last_.spd = spd;
  }

  // ---- 档位（P R N D）----
  if (force || validChanged || s.gear != last_.gear) {
    drawGear(s);
    last_.gear = s.gear;
  }

  // ---- 电量（电池图标 + 百分比）----
  if (force || validChanged || s.soc != last_.soc) {
    drawSoc(s);
    last_.soc = s.soc;
  }

  last_.valid = s.valid;
  last_.fromTest = s.fromTest;
  last_.adbRecovering = s.adbRecovering;
}

void HudUi::drawStatusText(bool linkUp) {
  // 连接状态变化不频繁，直接清掉顶栏左侧再画
  tft_.fillRect(0, 0, g_topSlotX - 4, DIV_H_Y, COL_BG);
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
  drawTextTracked(tft_, hud_font_big, RCX - w / 2, SPEED_BASE, buf,
                  COL_TEXT, COL_BG, last_.spdL, last_.spdR, last_.spdOk);
}

void HudUi::drawSpeedBar(int spd) {
  const int16_t lit = (spd < 0) ? 0 : speedBarIndexOf((int16_t)(spd > 999 ? 999 : spd));
  const int16_t prev = last_.barLit;
  if (prev < 0) {
    // 首次：底轨已在 drawStatic 画好，只补点亮段
    for (int16_t i = 0; i < lit; ++i) {
      tft_.fillRect(BAR_X0 + i * BAR_PITCH, BAR_Y, BAR_SEG_W, BAR_H, COL_TEXT);
    }
  } else if (lit != prev) {
    // 只重绘变化的那几段：新增段点亮，减少段擦回底轨色
    if (lit > prev) {
      for (int16_t i = prev; i < lit; ++i) {
        tft_.fillRect(BAR_X0 + i * BAR_PITCH, BAR_Y, BAR_SEG_W, BAR_H, COL_TEXT);
      }
    } else {
      for (int16_t i = lit; i < prev; ++i) {
        tft_.fillRect(BAR_X0 + i * BAR_PITCH, BAR_Y, BAR_SEG_W, BAR_H, COL_GHOST);
      }
    }
  }
  last_.barLit = lit;
}

void HudUi::drawGear(const HudState &s) {
  // 档位变化不频繁：清掉整行（含下划线区）后重画，当前档白色 + 下划线，其余灰
  tft_.fillRect(0, GEAR_CLEAR_Y, DIV_V_X - 1, GEAR_CLEAR_H, COL_BG);

  const int8_t active = (s.valid && s.gear <= 3) ? (int8_t)s.gear : -1;
  const char *names = "PRND";
  const int16_t totalW = textWidth(hud_font_gear, names);
  int16_t x = LCX - totalW / 2;
  for (int8_t i = 0; i < 4; ++i) {
    char ch[2] = {names[i], 0};
    const HudGlyph *g = findGlyph(hud_font_gear, (uint32_t)names[i]);
    if (g) {
      drawGlyphInk(tft_, *g, x, GEAR_BASE, (i == active) ? COL_TEXT : COL_DIM);
      if (i == active) {
        const int16_t ulX = x + g->adv / 2 - GEAR_UL_W / 2;
        tft_.fillRoundRect(ulX, GEAR_UL_Y, GEAR_UL_W, GEAR_UL_H, 1, COL_TEXT);
      }
      x += g->adv;
    }
  }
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
  drawTextTracked(tft_, hud_font_soc, LCX - w / 2, SOC_BASE, buf,
                  COL_TEXT, COL_BG, last_.socL, last_.socR, last_.socOk);

  // 电池内部填充：只重绘宽度变化的那一段，避免整块清空闪烁
  int16_t fw = 0;
  if (ok && s.soc > 0) {
    fw = (int16_t)((uint32_t)BATT_IN_W * s.soc / 100);
    if (fw < 4) fw = 4;
  }
  const int16_t prev = last_.battW;
  if (prev < 0) {
    if (fw > 0) tft_.fillRect(BATT_IN_X, BATT_IN_Y, fw, BATT_IN_H, COL_TEXT);
  } else if (fw > prev) {
    tft_.fillRect(BATT_IN_X + prev, BATT_IN_Y, fw - prev, BATT_IN_H, COL_TEXT);
  } else if (fw < prev) {
    tft_.fillRect(BATT_IN_X + fw, BATT_IN_Y, prev - fw, BATT_IN_H, COL_BG);
  }
  last_.battW = fw;
}

#endif  // HUD_DISPLAY == HUD_DISPLAY_ILI9341
