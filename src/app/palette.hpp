// Al-Quran - The reading surfaces: two appearances, one typography.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "gfx/backdrop_spec.hpp"
#include "gfx/draw_list.hpp"

namespace alquran
{

// Every colour the reading screen draws with. Dark is a charcoal-navy page
// with ivory text and gold accents; light is a warm parchment with near-black
// text and a deeper gold. The components around the reading screen use their
// own kit theme; this palette is for the Mushaf itself, which must look the
// same wherever it is shown.
struct ReadingPalette
{
    bool dark = true;

    hui::gfx::Color page{};        // behind everything
    hui::gfx::Color surface{};     // panels, the highlighted verse's wash
    hui::gfx::Color text{};        // primary text (Latin interface)
    hui::gfx::Color text_muted{};  // secondary text
    hui::gfx::Color arabic{};      // the Quran text itself
    hui::gfx::Color translation{}; // the English beneath it
    hui::gfx::Color accent{};      // gold: markers, rules, the current verse
    hui::gfx::Color accent_soft{}; // the same gold, translucent
    // The Showcase Quran (owner 2026-12-18): gold Amiri over the video. The
    // showcase's backdrop is always the dimmed clip stream, so the gold is
    // theme-invariant — the in-class default keeps every palette (presets,
    // custom themes, anything built field-by-field) carrying it.
    hui::gfx::Color showcase_arabic = hui::gfx::Color::rgb(0xd4af37);
    hui::gfx::Color marker_text{}; // the ayah number inside the marker
    hui::gfx::Color rule{};        // hairlines
    hui::gfx::Color downloaded{};  // the dot on a picker row whose pack is on the device

    hui::gfx::BackdropMode backdrop = hui::gfx::BackdropMode::none;
    hui::gfx::Color backdrop_top{};
    hui::gfx::Color backdrop_bottom{};
};

inline ReadingPalette dark_reading_palette()
{
    ReadingPalette palette;
    palette.dark = true;
    palette.page = hui::gfx::Color::rgb(0x10141c);
    palette.surface = hui::gfx::Color::rgb(0x1a2030);
    palette.text = hui::gfx::Color::rgb(0xece4d2);
    palette.text_muted = hui::gfx::Color::rgb(0x9aa3b2);
    palette.arabic = hui::gfx::Color::rgb(0xf3ead7);
    palette.translation = hui::gfx::Color::rgb(0xb9c0cd);
    palette.accent = hui::gfx::Color::rgb(0xc9a44a);
    palette.accent_soft = hui::gfx::Color::rgb(0xc9a44a, 0.16f);
    palette.marker_text = hui::gfx::Color::rgb(0x10141c);
    palette.rule = hui::gfx::Color::rgb(0x2a3140);
    palette.downloaded = hui::gfx::Color::rgb(0x86c77f);
    palette.backdrop = hui::gfx::BackdropMode::gradient;
    palette.backdrop_top = hui::gfx::Color::rgb(0x161c2a);
    palette.backdrop_bottom = hui::gfx::Color::rgb(0x0c0f16);
    return palette;
}

inline ReadingPalette light_reading_palette()
{
    ReadingPalette palette;
    palette.dark = false;
    palette.page = hui::gfx::Color::rgb(0xefe9da);
    palette.surface = hui::gfx::Color::rgb(0xf7f2e6);
    palette.text = hui::gfx::Color::rgb(0x2a2620);
    palette.text_muted = hui::gfx::Color::rgb(0x6d675c);
    palette.arabic = hui::gfx::Color::rgb(0x211c14);
    palette.translation = hui::gfx::Color::rgb(0x4c463c);
    palette.accent = hui::gfx::Color::rgb(0x8a6d1f);
    palette.accent_soft = hui::gfx::Color::rgb(0x8a6d1f, 0.14f);
    palette.marker_text = hui::gfx::Color::rgb(0xf7f2e6);
    palette.rule = hui::gfx::Color::rgb(0xd8cfb8);
    palette.downloaded = hui::gfx::Color::rgb(0x3f7a34);
    palette.backdrop = hui::gfx::BackdropMode::paper;
    palette.backdrop_top = hui::gfx::Color::rgb(0xf3edde);
    palette.backdrop_bottom = hui::gfx::Color::rgb(0xe9e2cf);
    return palette;
}

} // namespace alquran