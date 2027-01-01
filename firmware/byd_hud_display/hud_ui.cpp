// ILI9341 320x240 彩屏界面后端（HUD_DISPLAY == HUD_DISPLAY_ILI9341 时编译）
// 风格：深色底 + 细字重抗锯齿窄体（Barlow Condensed Light）极简布局。
// 渲染：所有文字/圆角形状先合成到 RGB565 区域缓冲（8-bit alpha 混合、垂直渐变、
//       大号车速带暖色高斯辉光），再一次推送到屏（drawRGBBitmap），无锯齿、无闪烁。
// 布局（横屏 320x240，主体居中 + 四角绝对定位，无分隔线）：
//   主体：大居中车速（2 位更大 / 3 位稍小；>100 纯黄、>144 纯红）+ 底部通栏连续圆角速度条
//   左上：蓝牙状态（绿/红）+ 档位字母；右上：实时接收帧率
//   左下：电量百分比；右下：km/h（两者都在速度条上方）
//   车速做成整串合成画布：所有位先整串辉光再整串字形，互不遮挡；数值变化时只把
//   变化数字位的列区间从画布截取推送（位数/字号/颜色变化才整块重绘）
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
constexpr int16_t SPEED_PAD  = 12;    // 数字块四周留白（容纳辉光外扩，辉光向左最多 12px）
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
// 右下 km/h 版式（begin() 里算好）
int16_t g_unitTextW = 0;
int16_t g_unitRegionX = 0;
int16_t g_unitRegionW = 0;

#if HUD_UI_PROFILE
// 性能统计：最近一次车速重绘的渲染/推送耗时（微秒）
uint32_t g_profRenderUs = 0;
uint32_t g_profPushUs = 0;
uint32_t g_profBarUs = 0;
uint32_t g_profLogMs = 0;
#endif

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

}  // namespace

// 硬件 SPI：走 ESP32 默认 VSPI（SCK=18 / MISO=19 / MOSI=23 / CS=5，正是接线所用引脚）。
// 注意：绝不能用 (cs, dc, mosi, sck, rst, miso) 六参构造——那是软件 SPI 位带（GPIO 逐位翻转），
// 每像素约 30us，整屏推送要几百毫秒，“车速从上到下慢慢刷”的根因就在这里。
HudUi::HudUi() : tft_(TFT_CS, TFT_DC, TFT_RST) {}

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

  // 右下 km/h 版式
  g_unitTextW = hudTextWidth(hud_font_unit, "km/h");
  g_unitRegionX = TOP_RIGHT - g_unitTextW - 8;
  g_unitRegionW = g_unitTextW + 16;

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
  const int16_t rx = g_unitRegionX;
  const int16_t ry = 155;
  const int16_t rw = g_unitRegionW;
  const int16_t rh = 26;
  hudFill(s_fb, rw, rh, C_BG);
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_unit, TOP_RIGHT - g_unitTextW, UNIT_BASE,
              "km/h", C_UNIT, C_UNIT);
  push(rx, ry, rw, rh);
}

void HudUi::update(const HudState &s, bool linkUp, uint8_t hz, bool force) {
  const bool validChanged = (s.valid != last_.valid);
  last_.dirtyAny = false;  // 本次 update 推送到屏幕的脏矩形并集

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
    // 车速块/速度条可能压到四角元素：只补画真正被覆盖到的，避免每次都把四角全刷一遍
    if (dirtyOverlaps(g_unitRegionX, 155, g_unitRegionW, 26)) drawUnit();
    if (dirtyOverlaps(g_topRegionX, 4, g_topRegionW, 22)) drawHz(last_.hz);
    if (dirtyOverlaps(10, 4, 80, 24)) drawStatusText(last_.linkUp);
    if (dirtyOverlaps(10, 38, 40, 42)) drawGear(s);
    if (dirtyOverlaps(15, 152, 51, 32)) drawSoc(s);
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

#if HUD_UI_PROFILE
  // 每秒输出一次最近一次车速重绘耗时，用来区分是渲染慢还是 SPI 推送慢
  const uint32_t profNow = millis();
  if ((uint32_t)(profNow - g_profLogMs) >= 1000) {
    g_profLogMs = profNow;
    if (last_.spd >= 0) {
      Serial.printf("[UI] speed render=%luus push=%luus bar=%luus block=%dx%d\n",
                    (unsigned long)g_profRenderUs, (unsigned long)g_profPushUs,
                    (unsigned long)g_profBarUs, (int)last_.spdBlockW, (int)last_.spdBlockH);
    }
  }
#endif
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

void HudUi::markDirty(int16_t x, int16_t y, int16_t w, int16_t h) {
  if (w <= 0 || h <= 0) return;
  const int16_t x1 = x + w, y1 = y + h;
  if (!last_.dirtyAny) {
    last_.dirtyAny = true;
    last_.dirtyX0 = x;
    last_.dirtyY0 = y;
    last_.dirtyX1 = x1;
    last_.dirtyY1 = y1;
  } else {
    if (x < last_.dirtyX0) last_.dirtyX0 = x;
    if (y < last_.dirtyY0) last_.dirtyY0 = y;
    if (x1 > last_.dirtyX1) last_.dirtyX1 = x1;
    if (y1 > last_.dirtyY1) last_.dirtyY1 = y1;
  }
}

bool HudUi::dirtyOverlaps(int16_t x, int16_t y, int16_t w, int16_t h) const {
  if (!last_.dirtyAny || w <= 0 || h <= 0) return false;
  return (x < last_.dirtyX1) && (x + w > last_.dirtyX0) &&
         (y < last_.dirtyY1) && (y + h > last_.dirtyY0);
}

// 从区域缓冲 s_fb 里按行截取一个矩形直接推送到屏幕（缓冲行跨度 srcStride）
void HudUi::pushSub(int16_t x, int16_t y, int16_t w, int16_t h, int16_t srcX, int16_t srcY,
                    int16_t srcStride) {
  if (w <= 0 || h <= 0) return;
  const uint16_t *row = s_fb + (int32_t)srcY * srcStride + srcX;
  tft_.startWrite();
  tft_.setAddrWindow((uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h);
  for (int16_t i = 0; i < h; ++i) {
    tft_.writePixels((uint16_t *)row, (uint32_t)w);
    row += srcStride;
  }
  tft_.endWrite();
}

// 把整串车速一次合成到 s_fb（背景 + 全串辉光 + 全串字形），不再按槽分块互相覆盖。
// 这样相邻数字的辉光和字形始终在同一张画布上按全串顺序合成，不会被相邻槽的清底削掉。
void HudUi::renderSpeedBlock(const HudFont &f, const char *buf, int16_t n, int16_t slotW,
                             int16_t blockX, int16_t blockY, int16_t blockW, int16_t blockH,
                             int16_t base, int8_t cls) {
  hudFill(s_fb, blockW, blockH, C_BG);
  char b[2] = {0, 0};
  const SpeedPalette &pal = paletteOf(cls);

  // 先整串辉光（加色），再整串字形（覆盖），字形不会被邻位辉光染色
  if (cls <= 2) {
    for (int16_t i = 0; i < n; ++i) {
      b[0] = buf[i];
      const int16_t adv = hudTextWidth(f, b);
      const int16_t penX = blockX + SPEED_PAD + i * slotW + (slotW - adv) / 2;
      hudDrawTextGlow(s_fb, blockW, blockH, blockX, blockY, f, penX, base, b, pal.glow, 230);
    }
  }
  for (int16_t i = 0; i < n; ++i) {
    b[0] = buf[i];
    const int16_t adv = hudTextWidth(f, b);
    const int16_t penX = blockX + SPEED_PAD + i * slotW + (slotW - adv) / 2;
    if (cls <= 2) {
      hudDrawText(s_fb, blockW, blockH, blockX, blockY, f, penX, base, b, pal.top, pal.bot);
    } else {
      hudDrawText(s_fb, blockW, blockH, blockX, blockY, f, penX, base, b, C_NODATA_T,
                  C_NODATA_B);
    }
  }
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
  // 整串合成块（含四周 SPEED_PAD 辉光余量）。最大 234x144=33696 px，仍在 s_fb 内。
  const int16_t blockW = n * slotW + 2 * SPEED_PAD;
  const int16_t blockH = f->ascent + f->descent + 2 * SPEED_PAD + 2;
  const int16_t blockX = SCX - (n * slotW) / 2 - SPEED_PAD;
  const int16_t blockY = base - f->ascent - SPEED_PAD;

  const bool hasPrev = (last_.spdBlockW > 0 && last_.spdBlockH > 0);
  const bool geoChanged = force || !hasPrev || fontId != last_.spdFontId ||
                          n != last_.spdCount || slotW != last_.spdSlotW ||
                          base != last_.spdBase || blockX != last_.spdBlockX ||
                          blockY != last_.spdBlockY || blockW != last_.spdBlockW ||
                          blockH != last_.spdBlockH;
  const bool colorChanged = (cls != last_.spdCls);

  // 布局/颜色都没变时，找出真正变化的数字位
  int16_t firstChg = -1, lastChg = -1;
  if (!geoChanged && !colorChanged) {
    for (int16_t i = 0; i < n; ++i) {
      if (buf[i] != last_.spdChars[i]) {
        if (firstChg < 0) firstChg = i;
        lastChg = i;
      }
    }
    if (firstChg < 0) return;  // 整串一个字符都没变，不渲染也不推送
  }

  // 位数/字号/位置变化：先把旧块整体清成背景，避免旧位数或旧字号残留在屏幕上
  if (hasPrev && geoChanged) {
    hudFill(s_fb, last_.spdBlockW, last_.spdBlockH, C_BG);
    push(last_.spdBlockX, last_.spdBlockY, last_.spdBlockW, last_.spdBlockH);
    markDirty(last_.spdBlockX, last_.spdBlockY, last_.spdBlockW, last_.spdBlockH);
  }

#if HUD_UI_PROFILE
  const uint32_t profRender0 = micros();
#endif
  renderSpeedBlock(*f, buf, n, slotW, blockX, blockY, blockW, blockH, base, cls);
#if HUD_UI_PROFILE
  const uint32_t profPush0 = micros();
#endif

  if (geoChanged || colorChanged) {
    // 整串都可能是新像素：一次推送整块
    push(blockX, blockY, blockW, blockH);
    markDirty(blockX, blockY, blockW, blockH);
  } else {
    // 只有部分数字位变化：从已合成好的整串画布中截取变化位覆盖的列区间推送。
    // 每槽列区间 = [该槽起点, 槽尾 + 2*PAD]（覆盖该位居中字形的左右辉光外扩），
    // 多位变化时取并集一次推完（一个连续矩形，不会出现逐槽从上到下断断续续的刷新）。
    const int16_t col0 = firstChg * slotW;
    const int16_t col1 = (lastChg + 1) * slotW + 2 * SPEED_PAD;
    const int16_t w = col1 - col0;
    pushSub(blockX + col0, blockY, w, blockH, col0, 0, blockW);
    markDirty(blockX + col0, blockY, w, blockH);
  }
#if HUD_UI_PROFILE
  g_profRenderUs = (uint32_t)(profPush0 - profRender0);
  g_profPushUs = (uint32_t)(micros() - profPush0);
#endif

  last_.spdCount = n;
  last_.spdFontId = fontId;
  last_.spdCls = cls;
  last_.spdSlotW = slotW;
  last_.spdBase = base;
  last_.spdBlockX = blockX;
  last_.spdBlockY = blockY;
  last_.spdBlockW = blockW;
  last_.spdBlockH = blockH;
  for (int16_t i = 0; i < 4; ++i) last_.spdChars[i] = (i < n) ? buf[i] : 0;
}

void HudUi::drawSpeedBar(int spd, bool force) {
  const int16_t fw = (spd < 0) ? 0 : barFillWidth((int16_t)(spd > 999 ? 999 : spd));
  const int8_t cls = (spd < 0) ? 0 : speedClass((int16_t)spd);
  const int16_t key = (int16_t)(fw * 4 + cls);
  if (!force && key == last_.barKey) return;
#if HUD_UI_PROFILE
  const uint32_t profBar0 = micros();
#endif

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
  markDirty(rx, ry, rw, rh);
#if HUD_UI_PROFILE
  g_profBarUs = (uint32_t)(micros() - profBar0);
#endif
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
  // 区域紧贴文字内容（x 15..65，容纳最长 "100%"），不向左多擦，避免削掉 3 位车速首字的辉光
  const int16_t rx = SOC_X - 1, ry = 152, rw = 51, rh = 32;
  hudFill(s_fb, rw, rh, C_BG);
  const HudRgb col = ok ? C_TEXT : C_DIM;
  hudDrawText(s_fb, rw, rh, rx, ry, hud_font_soc, SOC_X, SOC_BASE, buf, col, col);
  push(rx, ry, rw, rh);
}

#endif  // HUD_DISPLAY == HUD_DISPLAY_ILI9341
