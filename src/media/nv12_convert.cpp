// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/nv12_convert.hpp"

#include <algorithm>

namespace alquran::media
{
namespace
{

// BT.709 limited-range YUV -> full-range RGB, fixed point (Q10 on the luma
// scale). Clamped to 8 bits. The catalog is SDR only, so no transfer
// function is applied — the values go straight to the sRGB-ish display.
struct Rgb
{
    std::uint8_t r, g, b;
};

Rgb convert_pixel(int y, int u, int v)
{
    const int yy = (y - 16) * 1192; // 1.164 * 1024
    const int cr = v - 128;
    const int cb = u - 128;
    // BT.709: R = Y + 1.793 Cr, G = Y - 0.213 Cb - 0.533 Cr, B = Y + 2.112 Cb.
    const int r = (yy + 1836 * cr) >> 10;
    const int g = (yy - 218 * cb - 546 * cr) >> 10;
    const int b = (yy + 2163 * cb) >> 10;
    auto clamp8 = [](int x) -> std::uint8_t
    { return static_cast<std::uint8_t>(x < 0 ? 0 : (x > 255 ? 255 : x)); };
    return {clamp8(r), clamp8(g), clamp8(b)};
}

} // namespace

void nv12_to_rgba_cover(const std::uint8_t *nv12, std::uint32_t src_w, std::uint32_t src_h,
                        std::uint32_t coded_h, std::uint32_t y_pitch, std::uint8_t *dst,
                        std::uint32_t dst_w, std::uint32_t dst_h)
{
    if (nv12 == nullptr || dst == nullptr || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0)
        return;
    if (coded_h < src_h)
        coded_h = src_h;

    // Cover-fit: the larger of the two axis scales wins, so the source fills
    // the destination and the overflow crops symmetrically around the centre.
    const double scale =
        std::max(static_cast<double>(dst_w) / src_w, static_cast<double>(dst_h) / src_h);
    const double vis_w = dst_w / scale; // source columns mapped onto dst_w
    const double vis_h = dst_h / scale;
    const double off_x = (src_w - vis_w) * 0.5;
    const double off_y = (src_h - vis_h) * 0.5;

    const std::uint8_t *y_plane = nv12;
    const std::uint8_t *uv_plane = nv12 + static_cast<std::size_t>(y_pitch) * coded_h;
    const std::uint32_t chroma_w = (src_w + 1) / 2;
    const std::uint32_t chroma_h = (coded_h + 1) / 2;

    for (std::uint32_t dy = 0; dy < dst_h; ++dy)
    {
        // Destination row centre -> source row (float), for bilinear luma.
        const double sy = off_y + (dy + 0.5) / scale - 0.5;
        const int y0 = static_cast<int>(sy);
        const int y1 = y0 + 1;
        const double fy = sy - y0;
        const int cy0 =
            std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(y0, 0)) >> 1, chroma_h - 1);

        std::uint8_t *row = dst + static_cast<std::size_t>(dy) * dst_w * 4;
        for (std::uint32_t dx = 0; dx < dst_w; ++dx)
        {
            const double sx = off_x + (dx + 0.5) / scale - 0.5;
            const int x0 = static_cast<int>(sx);
            const int x1 = x0 + 1;
            const double fx = sx - x0;

            // Bilinear luma with edge clamp.
            auto y_at = [&](int px, int py) -> int
            {
                const int cx =
                    std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(px, 0)), src_w - 1);
                const int cyp =
                    std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(py, 0)), src_h - 1);
                return y_plane[static_cast<std::size_t>(cyp) * y_pitch + cx];
            };
            const int ya = y_at(x0, y0);
            const int yb = y_at(x1, y0);
            const int yc = y_at(x0, y1);
            const int yd = y_at(x1, y1);
            const int y = static_cast<int>((ya * (1 - fx) + yb * fx) * (1 - fy) +
                                           (yc * (1 - fx) + yd * fx) * fy + 0.5);

            // Nearest chroma (half rate): the 2x2 block's first sample pair.
            const int xc0 = std::min<std::uint32_t>(
                static_cast<std::uint32_t>(std::max(x0, 0)) >> 1, chroma_w - 1);
            const int u = uv_plane[static_cast<std::size_t>(cy0) * y_pitch + xc0 * 2];
            const int v = uv_plane[static_cast<std::size_t>(cy0) * y_pitch + xc0 * 2 + 1];

            const Rgb rgb = convert_pixel(y, u, v);
            row[dx * 4 + 0] = rgb.r;
            row[dx * 4 + 1] = rgb.g;
            row[dx * 4 + 2] = rgb.b;
            row[dx * 4 + 3] = 255;
        }
    }
}

} // namespace alquran::media