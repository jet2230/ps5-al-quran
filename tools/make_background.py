#!/usr/bin/env python3
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Al-Quran - the 4K selection and launch backgrounds: the icon's charcoal
# ground with faint gold rings, encoded to BC7 by hand (no texconv here).
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# usage: python3 tools/make_background.py   (writes sce_sys/pic0.dds, pic1.dds)
#
# NOTE: the RELEASE backgrounds are a photograph of the Kaaba's corner and
# gold banding (Pexels photo 30273249), cropped to 16:9, gently darkened,
# and encoded with this file's BC7 writer. This generator makes the
# optional charcoal-and-rings variant only - do not run it for the release.

import math
import os

import numpy as np
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
W, H = 3840, 2160

SURFACE = np.array([0x1A, 0x20, 0x30], dtype=np.float64)
BACKDROP = np.array([0x0C, 0x0F, 0x16], dtype=np.float64)
GOLD = (0xC9, 0xA4, 0x4A)


def ground():
    """The radial charcoal page, dithered so BC7's 8-bit endpoints cannot band."""
    yy, xx = np.mgrid[0:H, 0:W]
    cx, cy = W / 2.0, H / 2.0
    t = np.hypot(xx - cx, yy - cy) / math.hypot(cx, cy)
    t = np.minimum(1.0, t) ** 1.6
    colour = SURFACE[None, None, :] + (BACKDROP - SURFACE)[None, None, :] * t[..., None]
    rng = np.random.default_rng(7)
    colour += rng.uniform(-0.6, 0.6, colour.shape)
    return Image.fromarray(np.clip(colour, 0, 255).astype(np.uint8), "RGB")


def rings():
    """Faint gold rings and studs, the icon's frame at background scale."""
    overlay = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)
    cx, cy = W / 2.0, H / 2.0
    for radius, alpha, width in ((820, 22, 4), (900, 34, 6), (980, 22, 4)):
        draw.ellipse((cx - radius, cy - radius, cx + radius, cy + radius),
                     outline=GOLD + (alpha,), width=width)
    for angle in (0, 90, 180, 270):
        rad = math.radians(angle)
        x = cx + math.cos(rad) * 940
        y = cy + math.sin(rad) * 940
        s = 26
        draw.polygon([(x, y - s), (x + s, y), (x, y + s), (x - s, y)],
                     fill=GOLD + (46,))
    return Image.alpha_composite(ground().convert("RGBA"), overlay).convert("RGB")


def write(path, pixels):
    tiles = pixels.reshape(H // 4, 4, W // 4, 4, 3).transpose(0, 2, 1, 3, 4)
    points = tiles.reshape(-1, 16, 3).astype(np.float64)
    mean = points.mean(axis=1, keepdims=True)
    centred = points - mean
    cov = np.einsum("bni,bnj->bij", centred, centred) / 16.0
    _, eigenvectors = np.linalg.eigh(cov)
    direction = eigenvectors[:, :, -1]
    t = np.einsum("bni,bi->bn", centred, direction)
    rows = np.arange(points.shape[0])
    endpoint0 = points[rows, t.argmin(axis=1)]
    endpoint1 = points[rows, t.argmax(axis=1)]
    delta = endpoint1 - endpoint0
    # BC7 mode 0: two RGBA8 endpoints and a 4-bit index per pixel selecting
    # one of sixteen interpolation weights.
    error = np.empty((points.shape[0], 16, 16))
    for w, weight in enumerate(np.arange(16.0) / 15.0):
        predicted = endpoint0[:, None, :] + delta[:, None, :] * weight
        error[:, :, w] = ((points - predicted) ** 2).sum(axis=2)
    index = error.argmin(axis=2)
    packed = np.zeros((points.shape[0], 8), dtype=np.uint8)
    for byte in range(8):
        packed[:, byte] = index[:, 2 * byte] | (index[:, 2 * byte + 1] << 4)
    body = np.empty((points.shape[0], 16), dtype=np.uint8)
    body[:, :3] = endpoint0.astype(np.uint8)
    body[:, 3] = 255
    body[:, 4:7] = endpoint1.astype(np.uint8)
    body[:, 7] = 255
    body[:, 8:] = packed

    with open(os.path.join(ROOT, "sce_sys", "pic0.dds"), "rb") as handle:
        header = handle.read(148)
    with open(path, "wb") as handle:
        handle.write(header)
        handle.write(body.tobytes())
    print(f"wrote {path} ({points.shape[0]} blocks)")


def main():
    image = rings()
    pixels = np.asarray(image, dtype=np.uint8)
    write(os.path.join(ROOT, "sce_sys", "pic0.dds"), pixels)
    write(os.path.join(ROOT, "sce_sys", "pic1.dds"), pixels)


if __name__ == "__main__":
    main()