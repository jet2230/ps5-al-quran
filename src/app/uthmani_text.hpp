// Al-Quran - The Uthmani text provider: real Arabic shaping for the kit.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "gfx/font.hpp"
#include "gfx/system_fonts.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace alquran
{

// A ComplexText for the kit's draw list: every Arabic run — the Quran itself,
// surah names, the bismillah — is shaped with HarfBuzz on the KFGQPC HafsEx1
// Uthmani face and rasterised into a runtime distance-field atlas, at any
// text size and crisp at 4K.
//
// The kit hands layout() runs it has already joined and bidi-ordered, i.e.
// Arabic Presentation Forms in drawing order. Hafs carries no presentation
// forms of its own (it shapes from base letters through GSUB), so the run is
// mapped back to its base letters, shaped again as one logical run — HarfBuzz
// rejoins it, positions the Quranic marks through GPOS — and the resulting
// glyphs are rasterised once at a fixed high size and scaled at draw time,
// exactly like the console fonts' own distance fields.
class UthmaniText : public hui::gfx::ComplexText
{
  public:
    UthmaniText() = default;
    ~UthmaniText() override;

    // `font_path` names the TTF to shape and rasterise (read on first use).
    // `error` says what went wrong when init fails.
    bool init(const std::string &font_path, std::string *error);

    // Every code point of the Arabic scripts and their presentation forms;
    // marks included, so a verse is one run and not a thousand pieces.
    bool handles(char32_t codepoint) const override;

    float measure(std::u32string_view run, float size) override;
    float layout(std::u32string_view run, float pen_x, float y, float size,
                 std::vector<hui::gfx::GlyphQuad> &quads) override;

    // The atlas texture. Uploading happens here, inside the frame's draw,
    // where the GL context is certainly current.
    std::uint32_t texture() const override;
    float sdf_range(float size) const override;

    // The atlas pixels and size, for host snapshots and tests.
    const std::vector<std::uint8_t> &atlas() const
    {
        return atlas_;
    }
    std::uint32_t atlas_width() const
    {
        return atlas_w_;
    }
    std::uint32_t atlas_height() const
    {
        return atlas_h_;
    }

  private:
    // One rasterised glyph in the atlas.
    struct Cell
    {
        std::uint16_t x = 0;
        std::uint16_t y = 0;
        std::uint16_t w = 0;
        std::uint16_t h = 0;
        float offset_x = 0.0f; // top-left from the pen, at the raster size
        float offset_y = 0.0f;
    };

    // The cell for a glyph, rasterising and packing it the first time.
    const Cell *cell(std::uint32_t glyph);
    // The shaped run for a text run, cached: shaping is size-independent
    // (advances are em units) and the kit asks for the same lines every frame.
    const std::vector<hui::gfx::RunGlyph> &shaped(std::u32string_view run);
    // Packs one distance field into the atlas, growing it when full.
    bool place(const hui::gfx::GlyphField &field, Cell *cell);
    void grow();
    void flush() const;

    std::string path_;
    hui::gfx::SystemFonts fonts_;
    int face_ = -1;
    bool ready_ = false;

    // The distance-field atlas: one byte per pixel, shelf-packed.
    std::vector<std::uint8_t> atlas_;
    // Contiguous staging for sub-rect uploads (see flush()).
    mutable std::vector<std::uint8_t> row_scratch_;
    std::uint32_t atlas_w_ = 0;
    std::uint32_t atlas_h_ = 0;
    std::uint32_t shelf_x_ = 1;
    std::uint32_t shelf_y_ = 1;
    std::uint32_t shelf_h_ = 0;
    bool full_ = false;

    std::unordered_map<std::uint32_t, Cell> cells_;
    std::unordered_map<std::string, std::vector<hui::gfx::RunGlyph>> shape_cache_;
    mutable std::uint32_t texture_ = 0;
    mutable bool dirty_ = true;
    mutable bool full_upload_ = true;
    mutable std::uint32_t dirty_x0_ = 0;
    mutable std::uint32_t dirty_y0_ = 0;
    mutable std::uint32_t dirty_x1_ = 0;
    mutable std::uint32_t dirty_y1_ = 0;
};

} // namespace alquran