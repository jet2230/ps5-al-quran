#!/usr/bin/env python3
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Al-Quran - the launcher icon: shaped Uthmani calligraphy on the app's own
# charcoal-and-gold palette. Regenerate with:  python3 tools/make_icon.py
#
# NOTE: the RELEASE icon is provided artwork (a green-and-gold Quran
# medallion on the app's charcoal ground, sce_sys/icon0.png, sourced from
# pngimg.com quran_PNG13). This generator makes the optional calligraphy
# variant only - do not run it for the release build.
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later

import math
import os

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIZE = 512

# The reading palette's dark surface (src/app/palette.hpp).
PAGE = (0x10, 0x14, 0x1C)
SURFACE = (0x1A, 0x20, 0x30)
BACKDROP = (0x0C, 0x0F, 0x16)
GOLD = (0xC9, 0xA4, 0x4A)
GOLD_SOFT = (0xC9, 0xA4, 0x4A, 90)
IVORY = (0xF3, 0xEA, 0xD7)

FONT = os.path.join(ROOT, "assets", "fonts", "Hafs.ttf")
TEXT = "ٱلْقُرْآنُ"


def radial_background():
    """Charcoal page lightened toward the centre, like the app's backdrop."""
    image = Image.new("RGB", (SIZE, SIZE))
    pixels = image.load()
    assert pixels is not None
    cx = cy = SIZE / 2.0
    max_r = math.hypot(cx, cy)
    for y in range(SIZE):
        for x in range(SIZE):
            t = math.hypot(x - cx, y - cy) / max_r
            t = min(1.0, t) ** 1.6
            r = int(SURFACE[0] + (BACKDROP[0] - SURFACE[0]) * t)
            g = int(SURFACE[1] + (BACKDROP[1] - SURFACE[1]) * t)
            b = int(SURFACE[2] + (BACKDROP[2] - SURFACE[2]) * t)
            pixels[x, y] = (r, g, b)
    return image


def frame(draw):
    """Two hairline gold rings with diamond studs, echoing the Mushaf rules."""
    for radius, width in ((238, 2), (226, 1)):
        draw.ellipse((SIZE / 2 - radius, SIZE / 2 - radius,
                      SIZE / 2 + radius, SIZE / 2 + radius),
                     outline=GOLD, width=width)
    for angle in (0, 90, 180, 270):
        rad = math.radians(angle)
        x = SIZE / 2 + math.cos(rad) * 232
        y = SIZE / 2 + math.sin(rad) * 232
        s = 7
        draw.polygon([(x, y - s), (x + s, y), (x, y + s), (x - s, y)],
                     fill=GOLD)


def calligraphy():
    """The word Al-Quran, shaped by Hafs through raqm, gold over a soft glow."""
    font = ImageFont.truetype(FONT, 164)
    layer = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    draw = ImageDraw.Draw(layer)
    draw.text((SIZE / 2, SIZE / 2 - 14), TEXT, font=font, fill=GOLD,
              anchor="mm", direction="rtl", language="ar")
    glow = layer.filter(ImageFilter.GaussianBlur(9))
    return glow, layer


def ayah_marker(draw):
    """A small gold ayah rosette under the calligraphy."""
    cx, cy, r = SIZE / 2, SIZE / 2 + 118, 28
    draw.ellipse((cx - r, cy - r, cx + r, cy + r), outline=GOLD, width=2)
    for i in range(8):
        rad = math.radians(i * 45)
        x0 = cx + math.cos(rad) * (r - 8)
        y0 = cy + math.sin(rad) * (r - 8)
        x1 = cx + math.cos(rad) * (r + 6)
        y1 = cy + math.sin(rad) * (r + 6)
        draw.line((x0, y0, x1, y1), fill=GOLD, width=2)
    draw.ellipse((cx - 5, cy - 5, cx + 5, cy + 5), fill=GOLD)


def main():
    image = radial_background()
    draw = ImageDraw.Draw(image)
    frame(draw)
    ayah_marker(draw)

    glow, layer = calligraphy()
    image = Image.alpha_composite(image.convert("RGBA"), glow)
    image = Image.alpha_composite(image, layer)
    image.convert("RGB").save(os.path.join(ROOT, "sce_sys", "icon0.png"))
    print("wrote sce_sys/icon0.png")


if __name__ == "__main__":
    main()