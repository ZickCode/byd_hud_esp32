#!/usr/bin/env python3
"""生成 HUD 界面用的抗锯齿灰度点阵字库（写入 firmware/byd_hud_display/hud_fonts.h）。

思路：用开源字体 Barlow Condensed（数字/字母）与 macOS 圆体 Yuanti SC（中文）
把界面所需字符渲染成 8-bit 覆盖度点阵（0..255 抗锯齿，而非 1-bit 阈值），
大号数字额外生成一份半分辨率高斯辉光图，运行时做 alpha 混合 + 辉光合成。
只在需要改字体/字号时重新运行：

    python3 scripts/gen_hud_fonts.py
"""
from __future__ import annotations

import os
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "firmware", "byd_hud_display", "hud_fonts.h")
FONT_DIR = os.path.join(ROOT, "scripts", "fonts")

YUANTI = (
    "/System/Library/AssetsV2/com_apple_MobileAsset_Font8/"
    "4a418d1fa4860652a3241e8ee457806c8557fc64.asset/AssetData/Yuanti.ttc"
)

GLOW_PAD = 12          # 辉光在原分辨率下向外扩展的像素
GLOW_BLUR = 4.5        # 高斯模糊半径（原分辨率像素）

# (C 名, 字体文件/路径, 字号, 字符集, x 压缩比例, 是否生成辉光)
FONTS = [
    dict(name="hud_font_big2", file="BarlowCondensed-Regular.ttf", size=196,
         chars="0123456789", scale=1.0, glow=True),
    dict(name="hud_font_big3", file="BarlowCondensed-Regular.ttf", size=166,
         chars="0123456789-", scale=0.94, glow=True),
    dict(name="hud_font_gear", file="BarlowCondensed-Regular.ttf", size=46,
         chars="PRND-", scale=1.0, glow=False),
    dict(name="hud_font_soc", file="BarlowCondensed-Regular.ttf", size=30,
         chars="0123456789%-", scale=1.0, glow=False),
    dict(name="hud_font_unit", file="BarlowCondensed-Regular.ttf", size=22,
         chars="kmh/", scale=1.0, glow=False),
    dict(name="hud_font_top", file="BarlowCondensed-Regular.ttf", size=13,
         chars="0123456789Hz", scale=1.0, glow=False),
    dict(name="hud_font_tick", file="BarlowCondensed-Regular.ttf", size=12,
         chars="0123456789", scale=1.0, glow=False),
    dict(name="hud_font_cn", path=YUANTI, index=0, size=12,
         chars="等待连接蓝牙已", scale=1.0, glow=False),
]


def load_font(cfg):
    if cfg.get("path"):
        return ImageFont.truetype(cfg["path"], cfg["size"], index=cfg.get("index", 0))
    return ImageFont.truetype(os.path.join(FONT_DIR, cfg["file"]), cfg["size"])


def render_alpha(font, ch, scale):
    """把字符渲染为 (w, h, xoff, yoff, adv, alpha bytes)。alpha = 覆盖度 0..255。"""
    canvas = Image.new("L", (600, 500), 0)
    d = ImageDraw.Draw(canvas)
    bx, by = 200, 380
    d.text((bx, by), ch, font=font, fill=255, anchor="ls")
    bbox = canvas.getbbox()
    if bbox is None:
        adv = max(1, int(round(font.getlength(ch))))
        return 0, 0, 0, 0, adv, b""
    crop = canvas.crop(bbox)
    xoff = bbox[0] - bx
    yoff = bbox[1] - by
    adv = int(round(font.getlength(ch)))
    if abs(scale - 1.0) > 1e-6:
        nw = max(1, int(round(crop.width * scale)))
        crop = crop.resize((nw, crop.height), Image.LANCZOS)
        xoff = int(round(xoff * scale))
        adv = int(round(adv * scale))
    return crop.width, crop.height, xoff, yoff, adv, crop.tobytes()


def make_glow(crop_img):
    """对字形裁剪图做高斯模糊 + 2x 下采样，返回 (gw, gh, gx, gy, bytes)。"""
    w, h = crop_img.size
    pad = GLOW_PAD
    full = Image.new("L", (w + 2 * pad, h + 2 * pad), 0)
    full.paste(crop_img, (pad, pad))
    blur = full.filter(ImageFilter.GaussianBlur(GLOW_BLUR))
    gw = (w + 2 * pad + 1) // 2
    gh = (h + 2 * pad + 1) // 2
    half = blur.resize((gw, gh), Image.BOX)
    return gw, gh, -pad, -pad, half.tobytes()


def fmt_hex(data):
    return ", ".join(f"0x{b:02X}" for b in data)


def main():
    lines = []
    add = lines.append
    add("// 自动生成，请勿手改：python3 scripts/gen_hud_fonts.py")
    add("// 抗锯齿灰度点阵字库（Barlow Condensed / Yuanti SC），8-bit 覆盖度，行优先")
    add("// 大号数字附带半分辨率高斯辉光图（glow/gw/gh/gx/gy）")
    add("#pragma once")
    add("#include <stdint.h>")
    add("")
    add("struct HudGlyph {")
    add("  uint16_t cp;       // Unicode 码点（BMP）")
    add("  uint8_t w, h;      // 覆盖度位图宽高")
    add("  uint8_t adv;       // 前进宽度")
    add("  int8_t xoff;       // 相对笔位 x 的偏移")
    add("  int16_t yoff;      // 相对基线 y 的偏移（向下为正）")
    add("  const uint8_t *alpha;  // w*h 覆盖度 0..255")
    add("  const uint8_t *glow;   // gw*gh 半分辨率辉光（可为 nullptr）")
    add("  uint8_t gw, gh;")
    add("  int16_t gx, gy;    // 辉光左上角相对笔位/基线的偏移（全分辨率像素）")
    add("};")
    add("struct HudFont {")
    add("  const HudGlyph *glyphs;")
    add("  uint8_t count;")
    add("  int16_t ascent;   // 基线上方墨迹高度")
    add("  int16_t descent;  // 基线下方墨迹高度")
    add("};")
    add("")

    font_meta = []
    for cfg in FONTS:
        f = load_font(cfg)
        scale = cfg.get("scale", 1.0)
        glyphs = []
        for ch in dict.fromkeys(cfg["chars"]):
            w, h, xoff, yoff, adv, data = render_alpha(f, ch, scale)
            glow = None
            if w > 0 and cfg.get("glow"):
                crop = Image.frombytes("L", (w, h), data)
                glow = make_glow(crop)
            if w > 0 and xoff < 0:
                pad = -xoff
                xoff = 0
                adv = max(adv, pad + w)
            if w > 0 and xoff + w > adv:
                adv = xoff + w
            glyphs.append((ord(ch), w, h, xoff, yoff, adv, data, glow))
        ascent = max((-g[4]) for g in glyphs if g[1] > 0)
        descent = max((g[4] + g[2]) for g in glyphs if g[1] > 0)
        descent = max(descent, 0)
        name = cfg["name"]
        font_meta.append((name, glyphs, ascent, descent))
        print(f"{name}: ascent={ascent} descent={descent} glyphs={len(glyphs)} "
              f"max_adv={max(g[5] for g in glyphs)} "
              f"alpha_bytes={sum(g[1]*g[2] for g in glyphs if g[1])} "
              f"glow_bytes={sum(g[7][0]*g[7][1] for g in glyphs if g[7])}")
        for s in ("0", "88", "99", "100", "128", "999", "---", "PRND", "78%", "100%",
                  "km/h", "49Hz", "蓝牙已连接"):
            if all(any(g[0] == ord(c) for g in glyphs) for c in s):
                width = 0
                for c in s:
                    for g in glyphs:
                        if g[0] == ord(c):
                            width += g[5]
                            break
                print(f"   width('{s}') = {width}")

    # 数组输出（十六进制，省头文件体积）
    for name, glyphs, ascent, descent in font_meta:
        for cp, w, h, xoff, yoff, adv, data, glow in glyphs:
            if w == 0:
                continue
            add(f"static const uint8_t {name}_a_{cp:04x}[] = {{{fmt_hex(data)}}};")
            if glow:
                gw, gh, gx, gy, gdata = glow
                add(f"static const uint8_t {name}_g_{cp:04x}[] = {{{fmt_hex(gdata)}}};")
        add("")

    for name, glyphs, ascent, descent in font_meta:
        rows = []
        for cp, w, h, xoff, yoff, adv, data, glow in glyphs:
            if w > 0:
                aptr = f"{name}_a_{cp:04x}"
                if glow:
                    gw, gh, gx, gy, _ = glow
                    gptr, gwv, ghv, gxv, gyv = f"{name}_g_{cp:04x}", gw, gh, gx, gy
                else:
                    gptr, gwv, ghv, gxv, gyv = "nullptr", 0, 0, 0, 0
            else:
                aptr, gptr, gwv, ghv, gxv, gyv = "nullptr", "nullptr", 0, 0, 0, 0
            rows.append(
                f"  {{0x{cp:04X}, {w}, {h}, {adv}, {xoff}, {yoff}, {aptr}, {gptr}, "
                f"{gwv}, {ghv}, {gxv}, {gyv}}},")
        add(f"static const HudGlyph {name}_glyphs[] = {{")
        lines.extend(rows)
        add("};")
        add(f"static const HudFont {name} = {{{name}_glyphs, {len(glyphs)}, {ascent}, {descent}}};")
        add("")

    with open(OUT, "w", encoding="utf-8") as fp:
        fp.write("\n".join(lines) + "\n")
    print("written:", OUT, os.path.getsize(OUT), "bytes")


if __name__ == "__main__":
    main()
