// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// NV12 -> RGBA8 for the Showcase backdrop (owner 2026-12-17: "yes of course,
// thats the whole of this feature"). The hardware decoder hands out NV12 in
// its frame pool; the kit's draw list samples one RGBA texture per image, so
// the worker thread converts each frame before publishing it. Pure scalar C++
// — no PS5 headers — so the host tests can drive it with synthetic frames.
//
// The conversion is cover-fit: the source is scaled by max(dst/src) on both
// axes and centred, so a 16:9 clip maps 1:1 onto the 1920x1080 canvas and an
// oddly-shaped one crops instead of stretching. Luma uses bilinear sampling
// (4K clips downscale 2:1 and nearest would shimmer); chroma is half-rate and
// samples nearest, which is what every NV12 path does anyway.

#pragma once

#include <cstdint>

namespace alquran::media
{

// Converts one NV12 frame to dst_w x dst_h RGBA8, cover-fit.
//   nv12    the decoder's frame-pool pointer: Y plane (src_h rows of
//           y_pitch bytes, only the first src_w used), then the interleaved
//           UV plane starting at nv12 + y_pitch * coded_h.
//   coded_h MB-padded luma row count the UV plane sits behind (the decoder's
//           out.height); pass the same value as src_h when they match.
//   dst     dst_w * dst_h * 4 bytes, RGBA8, top row first.
// BT.709 limited-range -> full-range with clamping; the catalog is SDR only.
void nv12_to_rgba_cover(const std::uint8_t *nv12, std::uint32_t src_w, std::uint32_t src_h,
                        std::uint32_t coded_h, std::uint32_t y_pitch, std::uint8_t *dst,
                        std::uint32_t dst_w, std::uint32_t dst_h);

} // namespace alquran::media