// Al-Quran - The Uthmani text provider: real Arabic shaping for the kit.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "gfx/font.hpp"
#include "gfx/system_fonts.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace alquran
{

// A ComplexText for the kit's draw list: every complex-script run is shaped
// with HarfBuzz on its own face and rasterised into a runtime distance-field
// atlas, at any text size and crisp at 4K. That covers the Quran itself, the
// surah names and the bismillah on the KFGQPC HafsEx1 Uthmani face, and the
// translation packs in Bengali, Devanagari, Tamil, Malayalam, Thai, Ethiopic,
// Thaana and the three CJK scripts on their Noto faces (2026-12-14: those
// packs used to render as question marks — only Hafs and Inter were bundled,
// and neither carries those scripts).
//
// The kit hands layout() runs it has already joined and bidi-ordered, i.e.
// for Arabic, Presentation Forms in drawing order. Hafs carries no
// presentation forms of its own (it shapes from base letters through GSUB),
// so the run is mapped back to its base letters, shaped again as one logical
// run — HarfBuzz rejoins it, positions the Quranic marks through GPOS — and
// the resulting glyphs are rasterised once at a fixed high size and scaled at
// draw time, exactly like the console fonts' own distance fields. Other
// scripts need no such round trip: the kit leaves their order alone (Thaana
// excepted, which it reverses like any RTL script and which has no joining of
// its own), so each group of same-face characters is shaped as the drawing
// order it arrives in.
class UthmaniText : public hui::gfx::ComplexText
{
  public:
    UthmaniText() = default;
    ~UthmaniText() override;

    // `font_path` names the Arabic TTF to shape and rasterise (read on first
    // use). `error` says what went wrong when init fails.
    bool init(const std::string &font_path, std::string *error);

    // Script faces for the non-Arabic translation packs (Bengali,
    // Devanagari, Tamil, Malayalam, Thai, Ethiopic, Thaana). Every one is
    // optional: a file that is not there simply leaves that script unrouted.
    // Call before the first frame; the faces are read lazily on first use.
    void add_script_faces(const std::vector<std::string> &paths);

    // The one CJK face for the active translation ("" for none). The zh, ja
    // and ko packs share code points whose glyph forms are region-specific,
    // so only the selected language's face is loaded; changing it resets the
    // caches, because glyph indices only mean something per face list.
    void set_cjk_face(const std::string &path);

    // Every code point this provider shapes: the Arabic scripts and their
    // presentation forms; the Thaana, Devanagari, Bengali, Tamil, Malayalam,
    // Thai and Ethiopic scripts; the CJK blocks the zh/ja/ko packs draw from;
    // and the zero-width joiners and bidi marks that ride inside those runs.
    // Marks included, so a verse is one run and not a thousand pieces.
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

    // A shaped glyph together with the face it came from: glyph indices are
    // per face, so an atlas cell is keyed by the pair, not the index alone.
    struct ShapedGlyph
    {
        std::int8_t face = -1;
        hui::gfx::RunGlyph glyph;
    };

  public:
    // The shaped run for a text run, cached: shaping is size-independent
    // (advances are em units) and the kit asks for the same lines every frame.
    // Public so the app can pre-fill the cache for the upcoming verse (the
    // owner's verse-boundary hitch fix); the glyph vector stays internal.
    const std::vector<ShapedGlyph> &shaped(std::u32string_view run);

  private:
    // The cell for one glyph of one face, rasterising and packing it first.
    const Cell *cell(std::int8_t face, std::uint32_t glyph);
    // Packs one distance field into the atlas, growing it when full.
    bool place(const hui::gfx::GlyphField &field, Cell *cell);
    void grow();
    void flush() const;
    // Re-reads the face list into the kit and drops every cache that refers
    // to face indices or glyph ids, which only mean something per list.
    void reload();

    // The face list: the Arabic face first, then the script faces, then the
    // CJK face for the active translation. base_count_ is the list without
    // the CJK slot, which set_cjk_face replaces.
    std::vector<std::string> files_;
    std::size_t base_count_ = 0;
    std::string cjk_path_;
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

    std::unordered_map<std::uint64_t, Cell> cells_;
    std::unordered_map<std::string, std::vector<ShapedGlyph>> shape_cache_;
    mutable std::uint32_t texture_ = 0;
    mutable bool dirty_ = true;
    mutable bool full_upload_ = true;
    mutable std::uint32_t dirty_x0_ = 0;
    mutable std::uint32_t dirty_y0_ = 0;
    mutable std::uint32_t dirty_x1_ = 0;
    mutable std::uint32_t dirty_y1_ = 0;
};

} // namespace alquran