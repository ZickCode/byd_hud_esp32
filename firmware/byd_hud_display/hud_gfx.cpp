// 通用抗锯齿绘制核心实现（主机端预览与 ESP32 固件共用，无 Arduino 依赖）
#include "hud_gfx.h"

#include <math.h>
#include <string.h>

namespace {

inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

inline uint8_t lerpU8(uint8_t a, uint8_t b, int t) {  // t: 0..256
  return (uint8_t)(a + (((int)b - (int)a) * t) / 256);
}

inline HudRgb lerpRgb(const HudRgb &a, const HudRgb &b, int t) {
  HudRgb c;
  c.r = lerpU8(a.r, b.r, t);
  c.g = lerpU8(a.g, b.g, t);
  c.b = lerpU8(a.b, b.b, t);
  return c;
}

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

// 加色辉光：只把一个亮度值加到目标像素上
void glowPixel(uint16_t *buf, int idx, const HudRgb &g, uint8_t ga) {
  if (ga == 0) return;
  const uint16_t v = buf[idx];
  const int br = ((v >> 11) & 0x1F) * 255 / 31;
  const int bg = ((v >> 5) & 0x3F) * 255 / 63;
  const int bb = (v & 0x1F) * 255 / 31;
  HudRgb out;
  out.r = (uint8_t)clamp255(br + (g.r * ga + 127) / 255);
  out.g = (uint8_t)clamp255(bg + (g.g * ga + 127) / 255);
  out.b = (uint8_t)clamp255(bb + (g.b * ga + 127) / 255);
  buf[idx] = hudPack565(out);
}

}  // namespace

void hudFill(uint16_t *buf, int w, int h, HudRgb color) {
  const uint16_t v = hudPack565(color);
  const int n = w * h;
  for (int i = 0; i < n; ++i) buf[i] = v;
}

void hudBlendPixel(uint16_t *buf, int idx, HudRgb fg, uint8_t a) {
  if (a == 0) return;
  if (a == 255) {
    buf[idx] = hudPack565(fg);
    return;
  }
  const uint16_t v = buf[idx];
  const int br = ((v >> 11) & 0x1F) * 255 / 31;
  const int bg = ((v >> 5) & 0x3F) * 255 / 63;
  const int bb = (v & 0x1F) * 255 / 31;
  HudRgb out;
  out.r = (uint8_t)clamp255(br + (((int)fg.r - br) * a + 127) / 255);
  out.g = (uint8_t)clamp255(bg + (((int)fg.g - bg) * a + 127) / 255);
  out.b = (uint8_t)clamp255(bb + (((int)fg.b - bb) * a + 127) / 255);
  buf[idx] = hudPack565(out);
}

void hudPaintRoundRect(uint16_t *buf, int cw, int ch,
                       float x, float y, float rw, float rh, float r,
                       HudRgb top, HudRgb bot) {
  if (rw <= 0 || rh <= 0) return;
  if (r > rw * 0.5f) r = rw * 0.5f;
  if (r > rh * 0.5f) r = rh * 0.5f;
  const float cx = x + rw * 0.5f;
  const float cy = y + rh * 0.5f;
  const float hx = rw * 0.5f - r;
  const float hy = rh * 0.5f - r;
  int x0 = (int)floorf(x - 1);
  int x1 = (int)ceilf(x + rw + 1);
  int y0 = (int)floorf(y - 1);
  int y1 = (int)ceilf(y + rh + 1);
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > cw) x1 = cw;
  if (y1 > ch) y1 = ch;
  const bool grad = (top.r != bot.r || top.g != bot.g || top.b != bot.b);
  for (int py = y0; py < y1; ++py) {
    const float fy = (py + 0.5f) - cy;
    float dy = fabsf(fy) - hy;
    if (dy < 0) dy = 0;
    int rowT = 0;
    HudRgb rowCol = top;
    if (grad) {
      int t = (int)(((py + 0.5f - y) * 256.0f) / rh);
      if (t < 0) t = 0;
      if (t > 256) t = 256;
      rowT = t;
      rowCol = lerpRgb(top, bot, rowT);
    }
    for (int px = x0; px < x1; ++px) {
      const float fx = (px + 0.5f) - cx;
      float dx = fabsf(fx) - hx;
      if (dx < 0) dx = 0;
      const float dist = sqrtf(dx * dx + dy * dy) - r;
      float cov = 0.5f - dist;
      if (cov <= 0.0f) continue;
      if (cov > 1.0f) cov = 1.0f;
      hudBlendPixel(buf, py * cw + px, rowCol, (uint8_t)(cov * 255.0f + 0.5f));
    }
  }
}

int hudTextWidth(const HudFont &f, const char *s) {
  int w = 0;
  while (*s) {
    const HudGlyph *g = findGlyph(f, nextUtf8(s));
    if (g) w += g->adv;
  }
  return w;
}

void hudDrawText(uint16_t *buf, int cw, int ch, int originX, int originY,
                 const HudFont &f, int penX, int baseY, const char *s,
                 HudRgb top, HudRgb bot) {
  const bool grad = (top.r != bot.r || top.g != bot.g || top.b != bot.b);
  const int gradTop = baseY - f.ascent;
  const int gradH = (f.ascent + f.descent) > 0 ? (f.ascent + f.descent) : 1;
  const char *p = s;
  int x = penX;
  while (*p) {
    const HudGlyph *g = findGlyph(f, nextUtf8(p));
    if (!g) continue;
    if (g->alpha) {
      const int gx = x + g->xoff;
      const int gy = baseY + g->yoff;
      for (int yy = 0; yy < g->h; ++yy) {
        const int sy = gy + yy;
        if (sy < originY || sy >= originY + ch) continue;
        const uint8_t *row = g->alpha + (uint16_t)yy * g->w;
        HudRgb rowCol = top;
        if (grad) {
          int t = ((sy - gradTop) * 256) / gradH;
          if (t < 0) t = 0;
          if (t > 256) t = 256;
          rowCol = lerpRgb(top, bot, t);
        }
        for (int xx = 0; xx < g->w; ++xx) {
          const uint8_t a = row[xx];
          if (!a) continue;
          const int sx = gx + xx;
          if (sx < originX || sx >= originX + cw) continue;
          hudBlendPixel(buf, (sy - originY) * cw + (sx - originX), rowCol, a);
        }
      }
    }
    x += g->adv;
  }
}

void hudDrawTextGlow(uint16_t *buf, int cw, int ch, int originX, int originY,
                     const HudFont &f, int penX, int baseY, const char *s,
                     HudRgb glowColor, uint8_t strength) {
  const char *p = s;
  int x = penX;
  while (*p) {
    const HudGlyph *g = findGlyph(f, nextUtf8(p));
    if (!g) continue;
    if (g->glow && g->gw > 0 && g->gh > 0) {
      const int gw = g->gw;
      const int gh = g->gh;
      const int gx0 = x + g->xoff + g->gx;
      const int gy0 = baseY + g->yoff + g->gy;
      for (int sy = 0; sy < 2 * gh; ++sy) {
        const int py = gy0 + sy;
        if (py < originY || py >= originY + ch) continue;
        const int fy = sy * 128;
        const int v0 = fy >> 8;
        const int fv = fy & 255;
        const int v1 = (v0 + 1 < gh) ? v0 + 1 : gh - 1;
        const uint8_t *r0 = g->glow + v0 * gw;
        const uint8_t *r1 = g->glow + v1 * gw;
        for (int sx = 0; sx < 2 * gw; ++sx) {
          const int px = gx0 + sx;
          if (px < originX || px >= originX + cw) continue;
          const int fx = sx * 128;
          const int u0 = fx >> 8;
          const int fu = fx & 255;
          const int u1 = (u0 + 1 < gw) ? u0 + 1 : gw - 1;
          const int t0 = r0[u0] + (((int)r0[u1] - r0[u0]) * fu >> 8);
          const int t1 = r1[u0] + (((int)r1[u1] - r1[u0]) * fu >> 8);
          int val = t0 + (((t1 - t0) * fv) >> 8);
          if (val <= 1) continue;
          val = (val * strength) >> 8;
          if (val > 255) val = 255;
          glowPixel(buf, (py - originY) * cw + (px - originX), glowColor, (uint8_t)val);
        }
      }
    }
    x += g->adv;
  }
}
