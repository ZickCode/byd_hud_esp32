// ILI9341 320x240 彩屏界面后端（HUD_DISPLAY == HUD_DISPLAY_ILI9341 时编译）
#include "hud_ui.h"

#if HUD_DISPLAY == HUD_DISPLAY_ILI9341

#include <SPI.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "config.h"

namespace {

constexpr int16_t SCREEN_W = 320;
constexpr int16_t SCREEN_H = 240;
constexpr int16_t STATUS_H = 30;

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// 夜航主题（与车机端 App 的琥珀色暗色主题一致）
constexpr uint16_t COL_BG         = rgb565(9, 11, 17);
constexpr uint16_t COL_PANEL      = rgb565(17, 21, 31);
constexpr uint16_t COL_LINE       = rgb565(38, 45, 62);
constexpr uint16_t COL_GHOST      = rgb565(28, 33, 47);   // 数码管未点亮段
constexpr uint16_t COL_AMBER      = rgb565(255, 176, 32);
constexpr uint16_t COL_AMBER_DIM  = rgb565(170, 116, 28);
constexpr uint16_t COL_DIM        = rgb565(112, 122, 142);
constexpr uint16_t COL_TEXT       = rgb565(236, 240, 248);
constexpr uint16_t COL_GREEN      = rgb565(52, 211, 153);
constexpr uint16_t COL_RED        = rgb565(248, 113, 113);
constexpr uint16_t COL_CYAN       = rgb565(56, 189, 248);

// ---- 布局：320x240 横屏 ----
// 顶部状态栏 0..30；左侧车速区 x 0..204；竖向分隔线 x=205；右侧信息区 x 214..306
constexpr int16_t SEP_X = 205;
constexpr int16_t SEP_Y = 42;
constexpr int16_t SEP_H = 186;

constexpr int16_t SPEED_LABEL_X = 16;
constexpr int16_t SPEED_LABEL_BASELINE = 56;

// 三位七段数码管：3*54 + 2*10 = 182，居中于左侧 204 宽区域
constexpr int16_t SPEED_X = 11;
constexpr int16_t SPEED_Y = 64;
constexpr int16_t SPEED_W = 54;
constexpr int16_t SPEED_H = 112;
constexpr int16_t SPEED_T = 11;
constexpr int16_t SPEED_GAP = 10;
constexpr int16_t UNIT_X = 16;
constexpr int16_t UNIT_Y = 188;

constexpr int16_t SIDE_X = 214;
constexpr int16_t SIDE_W = 92;
constexpr int16_t SIDE_R = SIDE_X + SIDE_W;   // 306

constexpr int16_t GEAR_X = SIDE_X;
constexpr int16_t GEAR_Y = 40;
constexpr int16_t GEAR_W = SIDE_W;
constexpr int16_t GEAR_H = 76;
constexpr int16_t GEAR_R = 10;

constexpr int16_t SOC_LABEL_BASELINE = 140;
constexpr int16_t SOC_VAL_Y = 143;
constexpr int16_t BAR_Y = 165;
constexpr int16_t BAR_H = 8;

constexpr int16_t RANGE_LABEL_BASELINE = 196;
constexpr int16_t RANGE_VAL_Y = 198;
constexpr int16_t VAL_H = 16;   // 2 号字体行高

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

  u8g2_.begin(tft_);
  u8g2_.setFontMode(1);        // 透明背景
  u8g2_.setFontDirection(0);
  u8g2_.setFont(u8g2_font_wqy12_t_gb2312);

  drawStatic();

  if (TFT_BL >= 0) {
    pinMode(TFT_BL, OUTPUT);
    digitalWrite(TFT_BL, TFT_BL_ON);
  }

  // 首帧先画成「等待连接 / --」
  HudState empty;
  update(empty, false, 0, true);
}

void HudUi::drawStatic() {
  tft_.fillScreen(COL_BG);

  // 顶部状态栏底
  tft_.fillRect(0, 0, SCREEN_W, STATUS_H, COL_PANEL);
  tft_.drawFastHLine(0, STATUS_H, SCREEN_W, COL_LINE);
  // 左右分隔线
  tft_.drawFastVLine(SEP_X, SEP_Y, SEP_H, COL_LINE);

  // 左侧：车速标签 + 单位
  drawCN(SPEED_LABEL_X, SPEED_LABEL_BASELINE, "车速", COL_AMBER_DIM);
  tft_.setTextSize(2);
  tft_.setTextColor(COL_AMBER_DIM);
  tft_.setCursor(UNIT_X, UNIT_Y);
  tft_.print(F("km/h"));

  // 右侧：字段标签（数值在 update 里动态绘制）
  drawCN(SIDE_X, SOC_LABEL_BASELINE, "电量", COL_DIM);
  drawCN(SIDE_X, RANGE_LABEL_BASELINE, "续航", COL_DIM);
}

void HudUi::drawCN(int16_t x, int16_t baselineY, const char *text, uint16_t color) {
  u8g2_.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2_.setForegroundColor(color);
  u8g2_.setCursor(x, baselineY);
  u8g2_.print(text);
}

void HudUi::update(const HudState &s, bool linkUp, uint8_t hz, bool force) {
  const bool validChanged = (s.valid != last_.valid);

  // ---- 状态栏：连接状态 / 刷新率 / 测试通道 & ADB 恢复角标 ----
  if (force || linkUp != last_.linkUp || s.valid != last_.valid ||
      s.fromTest != last_.fromTest || s.adbRecovering != last_.adbRecovering ||
      hz != last_.hz) {
    drawStatusBar(s, linkUp, hz, force);
    last_.linkUp = linkUp;
    last_.fromTest = s.fromTest;
    last_.adbRecovering = s.adbRecovering;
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

  // ---- 挡位 ----
  if (force || validChanged || s.gear != last_.gear) {
    drawGear(s);
    last_.gear = s.gear;
  }

  // ---- 电量 ----
  if (force || validChanged || s.soc != last_.soc) {
    drawSoc(s);
    last_.soc = s.soc;
  }

  // ---- 续航 ----
  if (force || validChanged || s.rangeKm != last_.rangeKm) {
    drawRange(s);
    last_.rangeKm = s.rangeKm;
  }

  last_.valid = s.valid;
}

void HudUi::drawStatusBar(const HudState &s, bool linkUp, uint8_t hz, bool force) {
  // 连接状态文字、Hz、角标各自独立重绘，避免每秒更新 Hz 时把整条状态栏（尤其右侧角标）擦掉重画造成闪烁
  const uint8_t textState = !linkUp ? 0 : (s.valid ? 2 : 1);
  const uint8_t oldText = !last_.linkUp ? 0 : (last_.valid ? 2 : 1);
  const uint8_t badge = (s.valid && s.fromTest) ? 1 : ((s.valid && s.adbRecovering) ? 2 : 0);
  const uint8_t oldBadge = !last_.valid ? 0 : (last_.fromTest ? 1 : (last_.adbRecovering ? 2 : 0));

  const bool textChanged = force || (textState != oldText);
  const bool hzChanged = force || (hz != last_.hz);
  const bool badgeChanged = force || (badge != oldBadge);

  if (force) {
    tft_.fillRect(0, 0, SCREEN_W, STATUS_H, COL_PANEL);
    tft_.drawFastHLine(0, STATUS_H, SCREEN_W, COL_LINE);
  } else {
    if (textChanged) tft_.fillRect(0, 0, 206, STATUS_H, COL_PANEL);
    if (hzChanged) tft_.fillRect(206, 0, 38, STATUS_H, COL_PANEL);
    if (badgeChanged) tft_.fillRect(244, 0, SCREEN_W - 244, STATUS_H, COL_PANEL);
  }

  if (textChanged) {
    const char *text;
    uint16_t dotColor, textColor;
    if (!linkUp) {
      text = "等待蓝牙连接";
      dotColor = COL_DIM;
      textColor = COL_DIM;
    } else if (!s.valid) {
      text = "已连接 · 无数据";
      dotColor = COL_AMBER;
      textColor = COL_TEXT;
    } else {
      text = "蓝牙已连接";
      dotColor = COL_GREEN;
      textColor = COL_TEXT;
    }
    tft_.fillCircle(16, 15, 4, dotColor);
    drawCN(28, 20, text, textColor);
  }

  // 实测有效帧率
  if (hzChanged) {
    char hzBuf[12];
    snprintf(hzBuf, sizeof(hzBuf), "%u Hz", (unsigned)hz);
    drawCN(SIDE_X, 20, hzBuf, linkUp ? COL_DIM : COL_GHOST);
  }

  // 角标：测试通道优先，其次 ADB 恢复中
  if (badgeChanged) {
    if (badge == 1) {
      tft_.fillRoundRect(252, 5, 58, 20, 5, COL_AMBER);
      drawCN(257, 20, "测试通道", COL_BG);
    } else if (badge == 2) {
      tft_.fillRoundRect(244, 5, 66, 20, 5, COL_CYAN);
      drawCN(249, 20, "ADB 恢复中", COL_BG);
    }
  } else if (hzChanged && badge != 0) {
    // 长帧率文字可能压到角标左缘，重画一次角标（同色覆盖，不会擦白）
    if (badge == 2) {
      tft_.fillRoundRect(244, 5, 66, 20, 5, COL_CYAN);
      drawCN(249, 20, "ADB 恢复中", COL_BG);
    }
  }
}

// 七段数码管单 digit 绘制。
// digit: 0..9 正常数字；-1 表示无效状态，只点亮中间横段显示 "-"
// lit=false 时所有段熄灭（用于隐藏前导零，保留暗段轮廓）
void HudUi::drawDigit(int16_t x, int16_t y, int16_t w, int16_t h, int16_t t,
                      int8_t digit, bool lit, uint16_t onColor, uint16_t offColor) {
  static const uint8_t kSegMask[10] = {
      0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

  const int16_t g = 4;
  const int16_t vh = (h - 3 * t - 4 * g) / 2;
  const int16_t hx = x + t + g;
  const int16_t hw = w - 2 * (t + g);
  const int16_t midY = y + (h - t) / 2;
  const int16_t topV = y + t + g;
  const int16_t botV = y + h - t - g - vh;

  uint8_t mask = 0;
  const bool dash = (digit < 0);
  if (!dash && lit && digit <= 9) {
    mask = kSegMask[digit];
  }

  uint16_t cA = (mask & 0x01) ? onColor : offColor;  // 上
  uint16_t cB = (mask & 0x02) ? onColor : offColor;  // 右上
  uint16_t cC = (mask & 0x04) ? onColor : offColor;  // 右下
  uint16_t cD = (mask & 0x08) ? onColor : offColor;  // 下
  uint16_t cE = (mask & 0x10) ? onColor : offColor;  // 左下
  uint16_t cF = (mask & 0x20) ? onColor : offColor;  // 左上
  uint16_t cG = (mask & 0x40) ? onColor : offColor;  // 中
  if (dash) {
    cG = onColor;  // 无效数据：显示 "-"
  }

  tft_.fillRect(hx, y, hw, t, cA);
  tft_.fillRect(x + w - t, topV, t, vh, cB);
  tft_.fillRect(x + w - t, botV, t, vh, cC);
  tft_.fillRect(hx, y + h - t, hw, t, cD);
  tft_.fillRect(x, botV, t, vh, cE);
  tft_.fillRect(x, topV, t, vh, cF);
  tft_.fillRect(hx, midY, hw, t, cG);
}

void HudUi::drawSpeed(const HudState &s) {
  int spd = 0;
  if (s.valid) {
    spd = (int)lroundf(s.speedKmh);
    if (spd < 0) spd = 0;
    if (spd > 999) spd = 999;
  }
  static const int kPlace[3] = {100, 10, 1};

  for (int i = 0; i < 3; i++) {
    const int16_t x = SPEED_X + i * (SPEED_W + SPEED_GAP);
    if (!s.valid) {
      // 无效 / 超时：三位都显示暗色 "-"
      drawDigit(x, SPEED_Y, SPEED_W, SPEED_H, SPEED_T, -1, true, COL_DIM, COL_GHOST);
      continue;
    }
    const int8_t d = (int8_t)((spd / kPlace[i]) % 10);
    const bool show = (i == 2) || (spd >= kPlace[i]);  // 隐藏前导零
    drawDigit(x, SPEED_Y, SPEED_W, SPEED_H, SPEED_T, d, show, COL_AMBER, COL_GHOST);
  }
}

void HudUi::drawGear(const HudState &s) {
  const bool ok = s.valid && s.gear <= 3;

  tft_.fillRoundRect(GEAR_X, GEAR_Y, GEAR_W, GEAR_H, GEAR_R, COL_PANEL);
  tft_.drawRoundRect(GEAR_X, GEAR_Y, GEAR_W, GEAR_H, GEAR_R, COL_LINE);

  uint16_t color = COL_DIM;
  char ch = '-';
  if (ok) {
    ch = "PRND"[s.gear];
    switch (s.gear) {
      case 0: color = COL_GREEN; break;  // P
      case 1: color = COL_RED;   break;  // R
      case 2: color = COL_CYAN;  break;  // N
      default: color = COL_AMBER; break; // D
    }
  }

  tft_.setTextSize(6);  // 字符单元 36x48，居中于 92x76 的方框
  tft_.setTextColor(color);
  tft_.setCursor(GEAR_X + (GEAR_W - 36) / 2, GEAR_Y + (GEAR_H - 48) / 2);
  tft_.print(ch);
}

void HudUi::drawSoc(const HudState &s) {
  const bool ok = s.valid && s.soc <= 100;
  char buf[8];
  if (ok) {
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)s.soc);
  } else {
    strcpy(buf, "--");
  }
  const uint16_t color = !ok ? COL_DIM : (s.soc <= 15 ? COL_RED : COL_TEXT);

  // 数值右对齐；防闪烁：先画新文字，再擦掉旧文字左侧多出来的部分（不再“整块先擦后写”）
  tft_.setTextSize(2);
  tft_.setTextColor(color);
  int16_t x1, y1;
  uint16_t w, h;
  tft_.getTextBounds(buf, 0, 0, &x1, &y1, &w, &h);
  const int16_t newX = SIDE_R - (int16_t)w - x1;
  if (last_.socTextX < 0) {
    tft_.fillRect(SIDE_X, SOC_VAL_Y, SIDE_W, VAL_H, COL_BG);
  }
  tft_.setCursor(newX, SOC_VAL_Y);
  tft_.print(buf);
  if (last_.socTextX >= 0 && last_.socTextX < newX) {
    tft_.fillRect(last_.socTextX, SOC_VAL_Y, newX - last_.socTextX, VAL_H, COL_BG);
  }
  last_.socTextX = newX;

  // 电量条：只重画发生变化的那一段，避免先整条清空再填充的闪烁
  int16_t fw = 0;
  uint16_t barColor = COL_GHOST;
  if (ok && s.soc > 0) {
    fw = (int16_t)((uint32_t)SIDE_W * s.soc / 100);
    if (fw < 2) fw = 2;
    barColor = (s.soc <= 15) ? COL_RED : COL_AMBER;
  }
  if (last_.barW < 0) {
    tft_.fillRect(SIDE_X, BAR_Y, SIDE_W, BAR_H, COL_GHOST);
    if (fw > 0) tft_.fillRect(SIDE_X, BAR_Y, fw, BAR_H, barColor);
  } else {
    if (fw > last_.barW) {
      tft_.fillRect(SIDE_X + last_.barW, BAR_Y, fw - last_.barW, BAR_H, barColor);
    } else if (fw < last_.barW) {
      tft_.fillRect(SIDE_X + fw, BAR_Y, last_.barW - fw, BAR_H, COL_GHOST);
    }
    if (barColor != last_.barColor && fw > 0) {
      tft_.fillRect(SIDE_X, BAR_Y, fw, BAR_H, barColor);
    }
  }
  last_.barW = fw;
  last_.barColor = barColor;
}

void HudUi::drawRange(const HudState &s) {
  const bool ok = s.valid && s.rangeKm <= 1500;
  char buf[16];
  if (ok) {
    snprintf(buf, sizeof(buf), "%u km", (unsigned)s.rangeKm);
  } else {
    strcpy(buf, "--");
  }

  tft_.setTextSize(2);
  tft_.setTextColor(ok ? COL_TEXT : COL_DIM);
  int16_t x1, y1;
  uint16_t w, h;
  tft_.getTextBounds(buf, 0, 0, &x1, &y1, &w, &h);
  const int16_t newX = SIDE_R - (int16_t)w - x1;
  if (last_.rangeTextX < 0) {
    tft_.fillRect(SIDE_X, RANGE_VAL_Y, SIDE_W, VAL_H, COL_BG);
  }
  tft_.setCursor(newX, RANGE_VAL_Y);
  tft_.print(buf);
  if (last_.rangeTextX >= 0 && last_.rangeTextX < newX) {
    tft_.fillRect(last_.rangeTextX, RANGE_VAL_Y, newX - last_.rangeTextX, VAL_H, COL_BG);
  }
  last_.rangeTextX = newX;
}

#endif  // HUD_DISPLAY == HUD_DISPLAY_ILI9341
