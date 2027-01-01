#!/usr/bin/env python3
"""生成 HUD 界面用的圆体点阵字库（写入 firmware/byd_hud_display/hud_fonts.h）。

思路：用本机圆体（macOS 的 SF Rounded / Yuanti SC）把界面所需字符渲染成 1-bit 点阵，
生成精简的 C 表随固件编译，不依赖运行时的字体库。只在需要改字体/字号时重新运行本脚本：

    python3 scripts/gen_hud_fonts.py
"""
from __future__ import annotations

import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "firmware", "byd_hud_display", "hud_fonts.h")

SF_ROUNDED = "/System/Library/Fonts/SFNSRounded.ttf"
YUANTI = (
    "/System/Library/AssetsV2/com_apple_MobileAsset_Font8/"
    "4a418d1fa4860652a3241e8ee457806c8557fc64.asset/AssetData/Yuanti.ttc"
)

# (C 名, 字体路径, ttc index, variation, 像素字号, 字符集, x 压缩比例 / 目标总宽, 阈值)
FONTS = [
    dict(name="hud_font_big", path=SF_ROUNDED, index=0, vari="Medium", size=152,
         chars="0123456789-", target_adv3=210, thresh=120),
    dict(name="hud_font_gear", path=SF_ROUNDED, index=0, vari="Medium", size=34,
         chars="PRND-", scale=1.0, thresh=120),
    dict(name="hud_font_soc", path=SF_ROUNDED, index=0, vari="Medium", size=28,
         chars="0123456789%-", scale=1.0, thresh=120),
    dict(name="hud_font_unit", path=SF_ROUNDED, index=0, vari="Medium", size=26,
         chars="kmh/", scale=1.0, thresh=120),
    dict(name="hud_font_top", path=SF_ROUNDED, index=0, vari="Medium", size=18,
         chars="0123456789Hz", scale=1.0, thresh=120),
    dict(name="hud_font_tick", path=SF_ROUNDED, index=0, vari="Medium", size=14,
         chars="0123456789", scale=1.0, thresh=120),
    dict(name="hud_font_cn", path=YUANTI, index=2, vari=None, size=14,
         chars="等待连接蓝牙已", scale=1.0, thresh=96),
]


def load_font(cfg, size_override=None):
    f = ImageFont.truetype(cfg["path"], size_override or cfg["size"], index=cfg.get("index", 0))
    if cfg.get("vari"):
        f.set_variation_by_name(cfg["vari"])
    return f


def render_glyph(font, ch, thresh, xscale):
    """返回 (w, h, xoff, yoff, adv, bits bytes) —— 相对基线（y 向上为负）。"""
    canvas = Image.new("L", (500, 420), 0)
    d = ImageDraw.Draw(canvas)
    base_x, base_y = 150, 300
    d.text((base_x, base_y), ch, font=font, fill=255, anchor="ls")
    bbox = canvas.getbbox()
    if bbox is None:
        adv = max(1, int(round(font.getlength(ch))))
        return 0, 0, 0, 0, adv, b""
    crop = canvas.crop(bbox)
    xoff = bbox[0] - base_x
    yoff = bbox[1] - base_y
    adv = int(round(font.getlength(ch)))
    if abs(xscale - 1.0) > 1e-6:
        nw = max(1, int(round(crop.width * xscale)))
        crop = crop.resize((nw, crop.height), Image.LANCZOS)
        xoff = int(round(xoff * xscale))
        adv = int(round(adv * xscale))
    # 二值化
    px = crop.load()
    w, h = crop.size
    row_bytes = (w + 7) // 8
    data = bytearray(row_bytes * h)
    for y in range(h):
        for x in range(w):
            if px[x, y] >= thresh:
                data[y * row_bytes + (x >> 3)] |= 0x80 >> (x & 7)
    return w, h, xoff, yoff, adv, bytes(data)


def main():
    lines = []
    lines.append("// 自动生成，请勿手改：python3 scripts/gen_hud_fonts.py")
    lines.append("// 圆体点阵字库（SF Rounded / Yuanti SC），1bpp，行优先 MSB 在左")
    lines.append("#pragma once")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("struct HudGlyph {")
    lines.append("  uint16_t cp;      // Unicode 码点（BMP）")
    lines.append("  uint8_t w, h;     // 点阵宽高")
    lines.append("  uint8_t adv;      // 前进宽度")
    lines.append("  int8_t xoff, yoff;// 相对笔位（基线左端）的偏移，y 向下为正")
    lines.append("  const uint8_t *bits;")
    lines.append("};")
    lines.append("struct HudFont {")
    lines.append("  const HudGlyph *glyphs;")
    lines.append("  uint8_t count;")
    lines.append("  int8_t ascent;    // 基线上方高度（负 yoff 的最大值）")
    lines.append("  int8_t descent;   // 基线下方高度")
    lines.append("};")
    lines.append("")

    font_defs = []
    for cfg in FONTS:
        f = load_font(cfg)
        if "target_adv3" in cfg:
            adv_digit = f.getlength("0")
            scale = cfg["target_adv3"] / (3.0 * adv_digit)
        else:
            scale = cfg.get("scale", 1.0)
        glyphs = []
        for ch in dict.fromkeys(cfg["chars"]):
            w, h, xoff, yoff, adv, data = render_glyph(f, ch, cfg["thresh"], scale)
            if w > 0:
                if xoff < 0:
                    # 左侧溢出时把前进宽度补足，保证清格不擦到相邻字符
                    pad = -xoff
                    xoff = 0
                    adv = max(adv, pad + w)
                if xoff + w > adv:
                    adv = xoff + w
            glyphs.append((ord(ch), w, h, xoff, yoff, adv, data))

        ascent = max((-g[4]) for g in glyphs if g[1] > 0)
        descent = max((g[4] + g[2]) for g in glyphs if g[1] > 0)
        descent = max(descent, 0)
        font_defs.append((cfg["name"], glyphs, ascent, descent, scale))
        print(f"{cfg['name']}: scale={scale:.3f} ascent={ascent} descent={descent} "
              f"glyphs={len(glyphs)} max_adv={max(g[5] for g in glyphs)}")

    # 输出点阵数组
    for name, glyphs, ascent, descent, scale in font_defs:
        for cp, w, h, xoff, yoff, adv, data in glyphs:
            if w == 0:
                continue
            arr = f"{name}_b_{cp:04x}"
            hexes = ", ".join(f"0x{b:02X}" for b in data)
            lines.append(f"static const uint8_t {arr}[] = {{{hexes}}};")
    lines.append("")

    # 输出字形表与字体表
    for name, glyphs, ascent, descent, scale in font_defs:
        rows = []
        for cp, w, h, xoff, yoff, adv, data in glyphs:
            ptr = f"{name}_b_{cp:04x}" if w > 0 else "nullptr"
            rows.append(f"  {{0x{cp:04X}, {w}, {h}, {adv}, {xoff}, {yoff}, {ptr}}},")
        lines.append(f"static const HudGlyph {name}_glyphs[] = {{")
        lines.extend(rows)
        lines.append("};")
        lines.append(f"static const HudFont {name} = {{{name}_glyphs, "
                     f"{len(glyphs)}, {ascent}, {descent}}};")
        lines.append("")

    with open(OUT, "w", encoding="utf-8") as fp:
        fp.write("\n".join(lines) + "\n")
    print("written:", OUT)


if __name__ == "__main__":
    main()
