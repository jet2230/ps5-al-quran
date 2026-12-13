// Al-Quran - host snapshot of the Uthmani text pipeline: shape a line with
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// the real provider, then paint the distance fields it produced into a PPM so
// the TV's output can be inspected off-console.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// usage: host_text_snapshot <font.ttf> <out.ppm> <size> "<text>"

#include "app/uthmani_text.hpp"

#include "gfx/font.hpp"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using hui::gfx::Align;
using hui::gfx::Font;
using hui::gfx::GlyphQuad;

namespace
{

constexpr int kWidth = 2000;
constexpr int kHeight = 520;
constexpr float kBaseline = 320.0f;
constexpr float kLeft = 60.0f;

} // namespace

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        std::fprintf(stderr, "usage: %s <font.ttf> <out.ppm> <size> [text]\n", argv[0]);
        return 2;
    }
    const std::string text = argc > 4 ? argv[4]
                                      : "بِسْمِ اللَّهِ الرَّحْمَٰنِ الرَّحِيمِ";
    const float size = static_cast<float>(std::atof(argv[3]));

    alquran::UthmaniText uthmani;
    std::string error;
    if (!uthmani.init(argv[1], &error))
    {
        std::fprintf(stderr, "provider: %s\n", error.c_str());
        return 1;
    }

    Font font;
    font.set_complex(&uthmani);
    std::vector<GlyphQuad> quads;
    const float width = font.layout(text, kLeft, kBaseline, size, Align::left, quads, 0.0f);
    const float measured = uthmani.measure(
        std::u32string_view(), size); // warm the cache with an empty run
    std::fprintf(stderr, "quads=%zu width=%.1f measured=%.1f atlas=%ux%u\n", quads.size(),
                 width, measured, uthmani.atlas_width(), uthmani.atlas_height());
    float min_x = 1e9f;
    float max_x = -1e9f;
    for (const GlyphQuad &q : quads)
    {
        min_x = std::fmin(min_x, q.x0);
        max_x = std::fmax(max_x, q.x1);
    }
    std::fprintf(stderr, "quad span=[%.1f, %.1f]\n", quads.empty() ? 0.0f : min_x,
                 quads.empty() ? 0.0f : max_x);

    std::vector<unsigned char> canvas(static_cast<std::size_t>(kWidth) * kHeight * 3, 255);
    const auto put = [&](int x, int y, unsigned char r, unsigned char g, unsigned char b) {
        if (x < 0 || y < 0 || x >= kWidth || y >= kHeight)
            return;
        unsigned char *px = &canvas[static_cast<std::size_t>(y) * kWidth * 3 +
                                    static_cast<std::size_t>(x) * 3];
        px[0] = r;
        px[1] = g;
        px[2] = b;
    };
    // Baseline and the provider's ink, thresholded like the shader's edge.
    for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x)
            if (y == static_cast<int>(kBaseline))
                put(x, y, 210, 210, 210);
    const std::vector<std::uint8_t> &atlas = uthmani.atlas();
    const std::uint32_t aw = uthmani.atlas_width();
    const std::uint32_t ah = uthmani.atlas_height();
    for (const GlyphQuad &q : quads)
    {
        const int x0 = static_cast<int>(std::floor(q.x0));
        const int y0 = static_cast<int>(std::floor(q.y0));
        const int x1 = static_cast<int>(std::ceil(q.x1));
        const int y1 = static_cast<int>(std::ceil(q.y1));
        const float iw = q.x1 - q.x0 > 0.0f ? 1.0f / (q.x1 - q.x0) : 0.0f;
        const float ih = q.y1 - q.y0 > 0.0f ? 1.0f / (q.y1 - q.y0) : 0.0f;
        for (int y = y0; y < y1; ++y)
        {
            for (int x = x0; x < x1; ++x)
            {
                const float fx = (static_cast<float>(x) - q.x0) * iw;
                const float fy = (static_cast<float>(y) - q.y0) * ih;
                const float u = q.u0 + (q.u1 - q.u0) * fx;
                const float v = q.v0 + (q.v1 - q.v0) * fy;
                const int ax = static_cast<int>(u * aw);
                const int ay = static_cast<int>(v * ah);
                if (ax < 0 || ay < 0 || ax >= static_cast<int>(aw) ||
                    ay >= static_cast<int>(ah))
                    continue;
                if (atlas[static_cast<std::size_t>(ay) * aw + ax] >= 128)
                    put(x, y, 24, 28, 40);
            }
        }
    }

    std::FILE *out = std::fopen(argv[2], "wb");
    if (out == nullptr)
    {
        std::fprintf(stderr, "cannot open %s\n", argv[2]);
        return 1;
    }
    std::fprintf(out, "P6\n%d %d\n255\n", kWidth, kHeight);
    std::fwrite(canvas.data(), 1, canvas.size(), out);
    std::fclose(out);
    std::fprintf(stderr, "wrote %s\n", argv[2]);
    return 0;
}