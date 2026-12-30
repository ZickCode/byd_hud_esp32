// SSD1306 0.96 寸 128x64 I2C OLED 界面后端（HUD_DISPLAY == HUD_DISPLAY_SSD1306 时编译）
//
// 128x64 单色布局：
//   y 0..12   状态栏：● + 连接状态（中文 wqy12），右侧 测试通道 / ADB恢复中 角标或 Hz
//   y 13      分隔线
//   y 15..50  左侧三位七段数码管车速（22x36/位） + 右侧挡位方框（45x36，字母 3 号字体）
//   y 54..61  底部信息行：km/h   [电池图标+百分比]   [续航 km 右对齐]
#include "hud_ui.h"

#if HUD_DISPLAY == HUD_DISPLAY_SSD1306

#include <Wire.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "config.h"

namespace {

constexpr int16_t OLED_W = OLED_WIDTH;    // 128
constexpr int16_t OLED_H = OLED_HEIGHT;   // 64
constexpr int16_t STATUS_H = 13;          // 状态栏高度，分隔线画在 y=13

// 左侧车速：3 * 22 + 2 * 4 = 74 宽（x 2..75）
constexpr int16_t DIGIT_X = 2;
constexpr int16_t DIGIT_Y = 15;
constexpr int16_t DIGIT_W = 22;
constexpr int16_t DIGIT_H = 36;
constexpr int16_t DIGIT_T = 4;
constexpr int16_t DIGIT_GAP = 4;

// 右侧挡位方框：x 81..125
constexpr int16_t GEAR_X = 81;
constexpr int16_t GEAR_Y = 15;
constexpr int16_t GEAR_W = 45;
constexpr int16_t GEAR_H = 36;
constexpr int16_t GEAR_R = 5;

// 底部信息行
constexpr int16_t ROW_Y = 54;        // 1 号字体 8px 高：54..61
constexpr int16_t RIGHT = 126;       // 右边界（留 2px 边距）
constexpr int16_t BATT_X = 34;       // 电池外框 34..47，正极 48..49
constexpr int16_t BATT_W = 14;
constexpr int16_t BATT_H = 8;
constexpr int16_t SOC_X = 54;        // 百分比文本起点（"100%" 最宽 24px → 54..77）
constexpr int16_t RANGE_X = 82;      // 续航文本清理区起点（最长 "1500 km" 42px → 84..125）

}  // namespace

HudUi::HudUi()
    : oled_(OLED_WIDTH, OLED_HEIGHT, &Wire, -1, OLED_I2C_HZ, OLED_I2C_HZ) {}

void HudUi::begin() {
  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.setClock(OLED_I2C_HZ);

  // 自动探测 0x3C / 0x3D 两个常见地址
  uint8_t addr = 0;
  Wire.beginTransmission(OLED_I2C_ADDR);
  if (Wire.endTransmission() == 0) {
    addr = OLED_I2C_ADDR;
  } else if (OLED_I2C_ADDR != OLED_I2C_ADDR_ALT) {
    Wire.beginTransmission(OLED_I2C_ADDR_ALT);
    if (Wire.endTransmission() == 0) {
      addr = OLED_I2C_ADDR_ALT;
    }
  }
  if (addr == 0) {
    Serial.println(F("[OLED] SSD1306 not found on I2C (check SDA=21/SCL=22, VCC=3.3V), UI disabled"));
    oledFound_ = false;
    return;
  }

  // Wire 已经由本函数以自定义引脚 begin 过，periphBegin=false 避免被改回默认引脚
  if (!oled_.begin(SSD1306_SWITCHCAPVCC, addr, true, false)) {
    Serial.println(F("[OLED] SSD1306 begin failed, UI disabled"));
    oledFound_ = false;
    return;
  }
  oledFound_ = true;
  oled_.setRotation(OLED_ROTATE);
  oled_.clearDisplay();
  oled_.setTextWrap(false);
  Serial.printf("[OLED] SSD1306 %ux%u at 0x%02X ready\n", (unsigned)OLED_W, (unsigned)OLED_H,
                (unsigned)addr);

  u8g2_.begin(oled_);
  u8g2_.setFontMode(1);        // 透明背景
  u8g2_.setFontDirection(0);

  drawStatic();

  // 首帧先画成「等待蓝牙连接 / --」
  HudState empty;
  update(empty, false, 0, true);
}

void HudUi::present() {
  if (oledFound_) {
    oled_.display();  // 整帧 1KB 经 I2C 刷屏，只在内容变化时调用
  }
}

void HudUi::drawStatic() {
  oled_.fillScreen(SSD1306_BLACK);
  oled_.drawFastHLine(0, STATUS_H, OLED_W, SSD1306_WHITE);

  // 底部固定元素：单位与电池图标外框
  drawText1(2, ROW_Y, "km/h", false);
  oled_.drawRect(BATT_X, ROW_Y, BATT_W, BATT_H, SSD1306_WHITE);
  oled_.fillRect(BATT_X + BATT_W, ROW_Y + 2, 2, 4, SSD1306_WHITE);
}

void HudUi::drawCN(int16_t x, int16_t baselineY, const char *text) {
  u8g2_.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2_.setForegroundColor(SSD1306_WHITE);
  u8g2_.setCursor(x, baselineY);
  u8g2_.print(text);
}

// 白底黑字角标，右边缘对齐 right；宽度按文字实际宽度计算
void HudUi::drawBadge(int16_t right, const char *text) {
  u8g2_.setFont(u8g2_font_wqy12_t_gb2312);
  const int16_t w = u8g2_.getUTF8Width(text);
  const int16_t x = (int16_t)(right - w - 6);
  oled_.fillRect(x, 1, w + 6, 12, SSD1306_WHITE);
  u8g2_.setForegroundColor(SSD1306_BLACK);
  u8g2_.setCursor(x + 3, 11);
  u8g2_.print(text);
}

void HudUi::drawText1(int16_t x, int16_t y, const char *text, bool rightAlign) {
  oled_.setTextSize(1);  // 默认字体 5x7，步进 6x8
  oled_.setTextColor(SSD1306_WHITE);
  if (rightAlign) {
    x = (int16_t)(x - (int16_t)strlen(text) * 6);
  }
  oled_.setCursor(x, y);
  oled_.print(text);
}

void HudUi::update(const HudState &s, bool linkUp, uint8_t hz, bool force) {
  if (!oledFound_) {
    return;  // 没探测到屏幕时不碰显存（buffer 未分配），蓝牙链路照常运行
  }

  bool changed = false;
  const bool validChanged = (s.valid != last_.valid);

  // ---- 状态栏 ----
  if (force || linkUp != last_.linkUp || validChanged ||
      s.fromTest != last_.fromTest || s.adbRecovering != last_.adbRecovering ||
      hz != last_.hz) {
    drawStatusBar(s, linkUp, hz);
    last_.linkUp = linkUp;
    last_.fromTest = s.fromTest;
    last_.adbRecovering = s.adbRecovering;
    last_.hz = hz;
    changed = true;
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
    changed = true;
  }

  // ---- 挡位 ----
  if (force || validChanged || s.gear != last_.gear) {
    drawGear(s);
    last_.gear = s.gear;
    changed = true;
  }

  // ---- 电量 ----
  if (force || validChanged || s.soc != last_.soc) {
    drawSoc(s);
    last_.soc = s.soc;
    changed = true;
  }

  // ---- 续航 ----
  if (force || validChanged || s.rangeKm != last_.rangeKm) {
    drawRange(s);
    last_.rangeKm = s.rangeKm;
    changed = true;
  }

  last_.valid = s.valid;

  if (changed) {
    present();
  }
}

void HudUi::drawStatusBar(const HudState &s, bool linkUp, uint8_t hz) {
  oled_.fillRect(0, 0, OLED_W, STATUS_H, SSD1306_BLACK);

  const char *text;
  if (!linkUp) {
    text = "等待蓝牙连接";
  } else if (!s.valid) {
    text = "已连接 无数据";
  } else if (s.fromTest || s.adbRecovering) {
    text = "已连接";  // 右侧还要放角标，缩短文字避免挤压
  } else {
    text = "蓝牙已连接";
  }

  if (linkUp) {
    oled_.fillCircle(5, 7, 2, SSD1306_WHITE);  // 实心圆点：已连接
  } else {
    oled_.drawCircle(5, 7, 2, SSD1306_WHITE);  // 空心圆点：等待连接
  }
  drawCN(10, 11, text);

  // 右侧优先级：测试通道角标 > ADB 恢复角标 > 有效帧率
  if (s.valid && s.fromTest) {
    drawBadge(RIGHT, "测试通道");
  } else if (s.valid && s.adbRecovering) {
    drawBadge(RIGHT, "ADB恢复中");
  } else if (linkUp && s.valid) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%uHz", (unsigned)hz);
    drawText1(RIGHT, 3, buf, true);
  }
}

// 七段数码管单 digit（22x36，段粗 4，间隙 2）。
// digit: 0..9 数字；-1 表示无效状态，只点亮中间横段显示 "-"
// lit=false 时所有段熄灭（隐藏前导零）
void HudUi::drawDigit(int16_t x, int16_t y, int8_t digit, bool lit) {
  static const uint8_t kSegMask[10] = {
      0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

  const int16_t t = DIGIT_T;
  const int16_t g = 2;
  const int16_t vh = (DIGIT_H - 3 * t - 4 * g) / 2;  // 8
  const int16_t hx = x + t + g;
  const int16_t hw = DIGIT_W - 2 * (t + g);          // 10
  const int16_t midY = y + (DIGIT_H - t) / 2;
  const int16_t topV = y + t + g;
  const int16_t botV = y + DIGIT_H - t - g - vh;

  uint8_t mask = 0;
  const bool dash = (digit < 0);
  if (!dash && lit && digit <= 9) {
    mask = kSegMask[digit];
  }

  uint16_t cA = (mask & 0x01) ? SSD1306_WHITE : SSD1306_BLACK;  // 上
  uint16_t cB = (mask & 0x02) ? SSD1306_WHITE : SSD1306_BLACK;  // 右上
  uint16_t cC = (mask & 0x04) ? SSD1306_WHITE : SSD1306_BLACK;  // 右下
  uint16_t cD = (mask & 0x08) ? SSD1306_WHITE : SSD1306_BLACK;  // 下
  uint16_t cE = (mask & 0x10) ? SSD1306_WHITE : SSD1306_BLACK;  // 左下
  uint16_t cF = (mask & 0x20) ? SSD1306_WHITE : SSD1306_BLACK;  // 左上
  uint16_t cG = (mask & 0x40) ? SSD1306_WHITE : SSD1306_BLACK;  // 中
  if (dash) {
    cG = SSD1306_WHITE;  // 无效数据：显示 "-"
  }

  oled_.fillRect(hx, y, hw, t, cA);
  oled_.fillRect(x + DIGIT_W - t, topV, t, vh, cB);
  oled_.fillRect(x + DIGIT_W - t, botV, t, vh, cC);
  oled_.fillRect(hx, y + DIGIT_H - t, hw, t, cD);
  oled_.fillRect(x, botV, t, vh, cE);
  oled_.fillRect(x, topV, t, vh, cF);
  oled_.fillRect(hx, midY, hw, t, cG);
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
    const int16_t x = DIGIT_X + i * (DIGIT_W + DIGIT_GAP);
    if (!s.valid) {
      drawDigit(x, DIGIT_Y, -1, true);  // 无效 / 超时：三位都显示 "-"
      continue;
    }
    const int8_t d = (int8_t)((spd / kPlace[i]) % 10);
    const bool show = (i == 2) || (spd >= kPlace[i]);  // 隐藏前导零
    drawDigit(x, DIGIT_Y, d, show);
  }
}

void HudUi::drawGear(const HudState &s) {
  const bool ok = s.valid && s.gear <= 3;

  oled_.fillRoundRect(GEAR_X, GEAR_Y, GEAR_W, GEAR_H, GEAR_R, SSD1306_BLACK);
  oled_.drawRoundRect(GEAR_X, GEAR_Y, GEAR_W, GEAR_H, GEAR_R, SSD1306_WHITE);

  const char ch = ok ? "PRND"[s.gear] : '-';
  oled_.setTextSize(3);  // 字符单元 18x24，居中于 45x36 方框
  oled_.setTextColor(SSD1306_WHITE);
  oled_.setCursor(GEAR_X + (GEAR_W - 18) / 2, GEAR_Y + (GEAR_H - 24) / 2);
  oled_.print(ch);
}

void HudUi::drawSoc(const HudState &s) {
  const bool ok = s.valid && s.soc <= 100;

  // 清除电池内部填充区（x 35..46, y ROW_Y+1..+6）与百分比文本区（54..79）
  oled_.fillRect(BATT_X + 1, ROW_Y + 1, BATT_W - 2, BATT_H - 2, SSD1306_BLACK);
  oled_.fillRect(SOC_X, ROW_Y, 26, 8, SSD1306_BLACK);

  if (ok && s.soc > 0) {
    int16_t fw = (int16_t)(((uint16_t)s.soc * (BATT_W - 2) + 99) / 100);  // 1..12
    if (fw < 1) fw = 1;
    if (fw > BATT_W - 2) fw = BATT_W - 2;
    oled_.fillRect(BATT_X + 1, ROW_Y + 1, fw, BATT_H - 2, SSD1306_WHITE);
  }

  char buf[8];
  if (ok) {
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)s.soc);
  } else {
    strcpy(buf, "--");
  }
  drawText1(SOC_X, ROW_Y, buf, false);
}

void HudUi::drawRange(const HudState &s) {
  const bool ok = s.valid && s.rangeKm <= 1500;
  char buf[12];
  if (ok) {
    snprintf(buf, sizeof(buf), "%u km", (unsigned)s.rangeKm);
  } else {
    strcpy(buf, "--");
  }

  // 右对齐文本区（最长 "1500 km" = 42px → 84..125）
  oled_.fillRect(RANGE_X, ROW_Y, OLED_W - 2 - RANGE_X, 8, SSD1306_BLACK);
  drawText1(RIGHT, ROW_Y, buf, true);
}

#endif  // HUD_DISPLAY == HUD_DISPLAY_SSD1306
