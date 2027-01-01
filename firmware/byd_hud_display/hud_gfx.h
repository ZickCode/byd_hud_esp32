// 通用抗锯齿绘制核心（不依赖 Arduino，主机端预览与 ESP32 固件共用）
//  - RGB565 缓冲
//  - 8-bit alpha 文字（可选垂直渐变）
//  - 半分辨率辉光图的双线性叠加
//  - SDF 抗锯齿圆角矩形（可选垂直渐变）
#pragma once

#include <stdint.h>

#include "hud_fonts.h"

struct HudRgb {
  uint8_t r, g, b;
};

inline uint16_t hudPack565(const HudRgb &c) {
  return (uint16_t)(((c.r & 0xF8) << 8) | ((c.g & 0xFC) << 3) | (c.b >> 3));
}

inline HudRgb hudUnpack565(uint16_t v) {
  HudRgb c;
  c.r = (uint8_t)(((v >> 11) & 0x1F) * 255 / 31);
  c.g = (uint8_t)(((v >> 5) & 0x3F) * 255 / 63);
  c.b = (uint8_t)((v & 0x1F) * 255 / 31);
  return c;
}

void hudFill(uint16_t *buf, int w, int h, HudRgb color);

// 把 fg 以覆盖度 a(0..255) 混合到缓冲
void hudBlendPixel(uint16_t *buf, int idx, HudRgb fg, uint8_t a);

// 圆角矩形（坐标可为小数以做亚像素定位；top->bot 为垂直渐变）
void hudPaintRoundRect(uint16_t *buf, int cw, int ch,
                       float x, float y, float rw, float rh, float r,
                       HudRgb top, HudRgb bot);

// 文本宽度（按字形前进宽度累加）
int hudTextWidth(const HudFont &f, const char *s);

// 画文本（alpha 混合，top==bot 时无渐变；渐变按字体的 ascent..descent 垂直分布）
// originX/originY 为缓冲左上角对应的屏幕坐标，penX/baseY 为屏幕坐标
void hudDrawText(uint16_t *buf, int cw, int ch, int originX, int originY,
                 const HudFont &f, int penX, int baseY, const char *s,
                 HudRgb top, HudRgb bot);

// 画文本的辉光层（只对带 glow 图的大号字形；加色叠加；需在 hudDrawText 之前调用）
void hudDrawTextGlow(uint16_t *buf, int cw, int ch, int originX, int originY,
                     const HudFont &f, int penX, int baseY, const char *s,
                     HudRgb glowColor, uint8_t strength);
