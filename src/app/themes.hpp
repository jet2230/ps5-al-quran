// Al-Quran - The theme registry: the appearance presets, and the reader's
// own custom theme painted from four colours they choose.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "app/palette.hpp"
#include "ui/theme.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace alquran
{

// ---- colour helpers ----

// Relative luminance, 0..1: whether a surface reads as night or day, and
// which ink suits a swatch (the ayah marker's number on its accent disc).
inline float color_luminance(const hui::gfx::Color &c)
{
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

// The colour as 0xRRGGBB, for the store.
inline std::uint32_t color_to_hex(const hui::gfx::Color &c)
{
    auto channel = [](float v)
    {
        const int i = static_cast<int>(v * 255.0f + 0.5f);
        return i < 0 ? 0 : (i > 255 ? 255 : i);
    };
    return (static_cast<std::uint32_t>(channel(c.r)) << 16) |
           (static_cast<std::uint32_t>(channel(c.g)) << 8) |
           static_cast<std::uint32_t>(channel(c.b));
}

// "a1b2c3" — the persisted form. The SDK has no strtoul, so the parse is
// hand-rolled here too (the digits pattern the chapter list already follows).
inline std::string hex_to_text(std::uint32_t hex)
{
    static const char kDigits[] = "0123456789abcdef";
    char out[6] = {};
    for (int i = 0; i < 6; ++i)
        out[i] = kDigits[(hex >> ((5 - i) * 4)) & 0xfu];
    return std::string(out, 6);
}

inline bool hex_from_text(const std::string &text, std::uint32_t *out)
{
    if (text.size() != 6)
        return false;
    std::uint32_t value = 0;
    for (const char c : text)
    {
        int digit;
        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            digit = c - 'A' + 10;
        else
            return false;
        value = (value << 4) | static_cast<std::uint32_t>(digit);
    }
    *out = value;
    return true;
}

// ---- the curated swatches ----
//
// The custom editor cycles named swatches instead of asking for raw RGB:
// every colour here was picked to sit well on a page, so no combination the
// reader can dial in is an eyesore, and one thumb on the d-pad paints the
// whole app (owner 2026-12-17: "really simple user friendly and nice
// looking - nice eye candy").

struct Swatch
{
    const char *name;
    std::uint32_t hex;
};

// Page candidates: the deep tones first, then the lights.
inline const std::vector<Swatch> &canvas_swatches()
{
    static const std::vector<Swatch> kSwatches = {
        {"Midnight", 0x0b0f1a},  {"Charcoal", 0x14161c}, {"Slate", 0x232a33},
        {"Espresso", 0x241a12},  {"Plum", 0x2a1030},     {"Forest", 0x0d2818},
        {"Deep Sea", 0x0a1424},  {"Snow", 0xf8f8f6},     {"Cloud", 0xf4f6f8},
        {"Parchment", 0xefe3c8},
    };
    return kSwatches;
}

// Ink candidates: the lights for dark pages, the deeps for light ones, and
// the mid-brights that serve as either. One list for the Quran text and the
// translation — the live preview shows what a pairing does before it lands.
inline const std::vector<Swatch> &ink_swatches()
{
    static const std::vector<Swatch> kSwatches = {
        {"Ivory", 0xf5f2e9}, {"Snow", 0xffffff},    {"Sand", 0xe8d9b8},   {"Mint", 0xd8efe0},
        {"Ice", 0xdce8f5},   {"Lilac", 0xe4dcf5},   {"Peach", 0xf5e0d0},  {"Blush", 0xf0d8de},
        {"Gold", 0xffd60a},  {"Antique", 0xd4af37}, {"Sky", 0x64b5f6},    {"Teal", 0x3ab89a},
        {"Jade", 0x7fc98f},  {"Ink", 0x23262e},     {"Coffee", 0x4a3a24}, {"Black", 0x14161a},
    };
    return kSwatches;
}

// Highlight candidates: the recited word, the markers, the rules.
inline const std::vector<Swatch> &accent_swatches()
{
    static const std::vector<Swatch> kSwatches = {
        {"Gold", 0xc9a44a},   {"Amber", 0xd4af37},   {"Yellow", 0xffd60a},    {"Orange", 0xf28c28},
        {"Sienna", 0xa8621e}, {"Coral", 0xe86a5a},   {"Rose", 0xe86a8a},      {"Magenta", 0xc95ad9},
        {"Purple", 0x9f7fef}, {"Violet", 0x8a6ae8},  {"Starlight", 0x8ab4ff}, {"Azure", 0x4a9fef},
        {"Cyan", 0x4ad9d9},   {"Emerald", 0x4ab86a}, {"Lime", 0xa8d94a},
    };
    return kSwatches;
}

// ---- theme definitions ----

// One appearance: the Mushaf's own palette plus the kit theme's extra fields
// (the backdrop spec, the raised surface, the inks on primary and secondary,
// the shadow and the light edge). Everything else derives: the page, the
// text, the accent and the rules come from the palette, and the shape, type
// and motion are the house constants every theme shares.
struct ThemeDef
{
    const char *id;   // persisted ("night", "custom", …)
    const char *name; // the picker row and the Settings value
    const char *summary;
    ReadingPalette palette;
    hui::gfx::BackdropMode backdrop = hui::gfx::BackdropMode::none;
    hui::gfx::Color backdrop_colors[4];
    hui::gfx::Color surface_high;
    hui::gfx::Color on_primary;
    hui::gfx::Color secondary;
    hui::gfx::Color shadow;
    hui::gfx::Color light;
};

// The kit theme for a definition. Night and Day carry their hand-tuned
// values verbatim, so the two appearances the owner verified keep their
// exact look; every other theme fills the same fields by hand.
inline hui::ui::Theme build_kit_theme(const ThemeDef &def)
{
    hui::ui::Theme t{};
    t.id = def.id;
    t.name = def.name;
    t.family = "Al-Quran";
    t.summary = def.summary;
    t.backdrop.mode = def.backdrop;
    for (int i = 0; i < 4; ++i)
        t.backdrop.colors[i] = def.backdrop_colors[i];
    t.page = def.palette.page;
    t.surface = def.palette.surface;
    t.surface_high = def.surface_high;
    t.text = def.palette.text;
    t.text_muted = def.palette.text_muted;
    t.primary = def.palette.accent;
    t.on_primary = def.on_primary;
    t.secondary = def.secondary;
    t.on_secondary = def.palette.text;
    t.accent = def.palette.accent;
    t.outline = def.palette.rule;
    t.focus = def.palette.accent;
    t.shadow = def.shadow;
    t.light = def.light;
    t.style = hui::ui::SurfaceStyle::soft;
    t.radius = 12.0f;
    t.radius_card = 20.0f;
    t.border = 0.0f;
    t.focus_width = 3.0f;
    t.focus_gap = 5.0f;
    t.heading = hui::ui::FontRole::display;
    t.label = hui::ui::FontRole::semibold;
    t.tracking = 1.5f;
    t.omega = 16.0f;
    t.damping = 1.0f;
    t.dark = def.palette.dark;
    return t;
}

// The presets, in picker order: the two house appearances first, then the
// pack the owner asked for (2026-12-17 TODO "themes/palette packs").
inline const std::vector<ThemeDef> &theme_presets()
{
    static const std::vector<ThemeDef> kPresets = []
    {
        std::vector<ThemeDef> presets;

        ThemeDef night;
        night.id = "night";
        night.name = "Mushaf Night";
        night.summary = "Charcoal-navy page, ivory text, gold accent under an aurora sky";
        night.palette = dark_reading_palette();
        night.backdrop = hui::gfx::BackdropMode::aurora;
        night.backdrop_colors[0] = hui::gfx::Color::rgb(0x090c12);
        night.backdrop_colors[1] = hui::gfx::Color::rgb(0x141a28);
        night.backdrop_colors[2] = hui::gfx::Color::rgb(0x2a3140);
        night.backdrop_colors[3] = hui::gfx::Color::rgb(0x8a7440, 0.55f);
        night.surface_high = hui::gfx::Color::rgb(0x222a3c);
        night.on_primary = hui::gfx::Color::rgb(0x10141c);
        night.secondary = hui::gfx::Color::rgb(0x222a3c);
        night.shadow = hui::gfx::Color::rgb(0x000000, 0.35f);
        night.light = hui::gfx::Color::rgb(0xece4d2, 0.10f);
        presets.push_back(night);

        ThemeDef day;
        day.id = "day";
        day.name = "Mushaf Day";
        day.summary = "Warm parchment, ink text, deep gold on grained paper";
        day.palette = light_reading_palette();
        day.backdrop = hui::gfx::BackdropMode::paper;
        day.backdrop_colors[0] = hui::gfx::Color::rgb(0xf3edde);
        day.backdrop_colors[1] = hui::gfx::Color::rgb(0xe9e2cf);
        day.backdrop_colors[2] = hui::gfx::Color::rgb(0xfbf7ec);
        day.surface_high = hui::gfx::Color::rgb(0xeae2cd);
        day.on_primary = hui::gfx::Color::rgb(0xf7f2e6);
        day.secondary = hui::gfx::Color::rgb(0xeae2cd);
        day.shadow = hui::gfx::Color::rgb(0x2a2620, 0.14f);
        day.light = hui::gfx::Color::rgb(0xffffff, 0.55f);
        presets.push_back(day);

        ThemeDef sepia;
        sepia.id = "sepia";
        sepia.name = "Sepia Study";
        sepia.summary = "Aged paper, coffee ink, burnt amber on warm grain";
        sepia.palette.dark = false;
        sepia.palette.page = hui::gfx::Color::rgb(0xefe3c8);
        sepia.palette.surface = hui::gfx::Color::rgb(0xf6ecd6);
        sepia.palette.text = hui::gfx::Color::rgb(0x46351f);
        sepia.palette.text_muted = hui::gfx::Color::rgb(0x7a6647);
        sepia.palette.arabic = hui::gfx::Color::rgb(0x2e2410);
        sepia.palette.translation = hui::gfx::Color::rgb(0x5d4c30);
        sepia.palette.accent = hui::gfx::Color::rgb(0xa8621e);
        sepia.palette.accent_soft = hui::gfx::Color::rgb(0xa8621e, 0.15f);
        sepia.palette.marker_text = hui::gfx::Color::rgb(0xf6ecd6);
        sepia.palette.rule = hui::gfx::Color::rgb(0xd9c9a6);
        sepia.palette.downloaded = hui::gfx::Color::rgb(0x6f8f3f);
        sepia.palette.backdrop = hui::gfx::BackdropMode::paper;
        sepia.palette.backdrop_top = hui::gfx::Color::rgb(0xf2e6cc);
        sepia.palette.backdrop_bottom = hui::gfx::Color::rgb(0xe8d9b8);
        sepia.backdrop = hui::gfx::BackdropMode::paper;
        sepia.backdrop_colors[0] = hui::gfx::Color::rgb(0xf2e6cc);
        sepia.backdrop_colors[1] = hui::gfx::Color::rgb(0xe8d9b8);
        sepia.backdrop_colors[2] = hui::gfx::Color::rgb(0xf9f1de);
        sepia.surface_high = hui::gfx::Color::rgb(0xe6d7b6);
        sepia.on_primary = hui::gfx::Color::rgb(0xf6ecd6);
        sepia.secondary = hui::gfx::Color::rgb(0xe6d7b6);
        sepia.shadow = hui::gfx::Color::rgb(0x46351f, 0.15f);
        sepia.light = hui::gfx::Color::rgb(0xffffff, 0.50f);
        presets.push_back(sepia);

        ThemeDef emerald;
        emerald.id = "emerald";
        emerald.name = "Madinah Green";
        emerald.summary = "Deep-green night, pale ivory, gold under emerald clouds";
        emerald.palette.dark = true;
        emerald.palette.page = hui::gfx::Color::rgb(0x0d2419);
        emerald.palette.surface = hui::gfx::Color::rgb(0x143324);
        emerald.palette.text = hui::gfx::Color::rgb(0xe3efdd);
        emerald.palette.text_muted = hui::gfx::Color::rgb(0x9db8a4);
        emerald.palette.arabic = hui::gfx::Color::rgb(0xf0f7ea);
        emerald.palette.translation = hui::gfx::Color::rgb(0xc2d6c4);
        emerald.palette.accent = hui::gfx::Color::rgb(0xd4af37);
        emerald.palette.accent_soft = hui::gfx::Color::rgb(0xd4af37, 0.16f);
        emerald.palette.marker_text = hui::gfx::Color::rgb(0x0d2419);
        emerald.palette.rule = hui::gfx::Color::rgb(0x244631);
        emerald.palette.downloaded = hui::gfx::Color::rgb(0x7fc98f);
        emerald.palette.backdrop = hui::gfx::BackdropMode::gradient;
        emerald.palette.backdrop_top = hui::gfx::Color::rgb(0x123024);
        emerald.palette.backdrop_bottom = hui::gfx::Color::rgb(0x081a10);
        emerald.backdrop = hui::gfx::BackdropMode::aurora;
        emerald.backdrop_colors[0] = hui::gfx::Color::rgb(0x081a10);
        emerald.backdrop_colors[1] = hui::gfx::Color::rgb(0x0d2419);
        emerald.backdrop_colors[2] = hui::gfx::Color::rgb(0x1d4a30);
        emerald.backdrop_colors[3] = hui::gfx::Color::rgb(0x3f7a4a, 0.50f);
        emerald.surface_high = hui::gfx::Color::rgb(0x1b3d2b);
        emerald.on_primary = hui::gfx::Color::rgb(0x0d2419);
        emerald.secondary = hui::gfx::Color::rgb(0x1b3d2b);
        emerald.shadow = hui::gfx::Color::rgb(0x000000, 0.40f);
        emerald.light = hui::gfx::Color::rgb(0xe3efdd, 0.08f);
        presets.push_back(emerald);

        ThemeDef contrast;
        contrast.id = "contrast";
        contrast.name = "High Contrast";
        contrast.summary = "Pure black, pure white, signal yellow — nothing between";
        contrast.palette.dark = true;
        contrast.palette.page = hui::gfx::Color::rgb(0x000000);
        contrast.palette.surface = hui::gfx::Color::rgb(0x111111);
        contrast.palette.text = hui::gfx::Color::rgb(0xffffff);
        contrast.palette.text_muted = hui::gfx::Color::rgb(0xc9c9c9);
        contrast.palette.arabic = hui::gfx::Color::rgb(0xffffff);
        contrast.palette.translation = hui::gfx::Color::rgb(0xe8e8e8);
        contrast.palette.accent = hui::gfx::Color::rgb(0xffd60a);
        contrast.palette.accent_soft = hui::gfx::Color::rgb(0xffd60a, 0.22f);
        contrast.palette.marker_text = hui::gfx::Color::rgb(0x000000);
        contrast.palette.rule = hui::gfx::Color::rgb(0x3a3a3a);
        contrast.palette.downloaded = hui::gfx::Color::rgb(0x4ade80);
        contrast.palette.backdrop = hui::gfx::BackdropMode::none;
        contrast.backdrop = hui::gfx::BackdropMode::none;
        contrast.surface_high = hui::gfx::Color::rgb(0x1a1a1a);
        contrast.on_primary = hui::gfx::Color::rgb(0x000000);
        contrast.secondary = hui::gfx::Color::rgb(0x1a1a1a);
        contrast.shadow = hui::gfx::Color::rgb(0x000000, 0.50f);
        contrast.light = hui::gfx::Color::rgb(0xffffff, 0.12f);
        presets.push_back(contrast);

        ThemeDef ocean;
        ocean.id = "ocean";
        ocean.name = "Ocean Night";
        ocean.summary = "Deep-sea blue, ice text, starlight accent under a star field";
        ocean.palette.dark = true;
        ocean.palette.page = hui::gfx::Color::rgb(0x0a1424);
        ocean.palette.surface = hui::gfx::Color::rgb(0x10203a);
        ocean.palette.text = hui::gfx::Color::rgb(0xd9e7f7);
        ocean.palette.text_muted = hui::gfx::Color::rgb(0x8fa5bf);
        ocean.palette.arabic = hui::gfx::Color::rgb(0xeaf3fd);
        ocean.palette.translation = hui::gfx::Color::rgb(0xb4c8de);
        ocean.palette.accent = hui::gfx::Color::rgb(0x64b5f6);
        ocean.palette.accent_soft = hui::gfx::Color::rgb(0x64b5f6, 0.18f);
        ocean.palette.marker_text = hui::gfx::Color::rgb(0x0a1424);
        ocean.palette.rule = hui::gfx::Color::rgb(0x22374f);
        ocean.palette.downloaded = hui::gfx::Color::rgb(0x6fcf97);
        ocean.palette.backdrop = hui::gfx::BackdropMode::stars;
        ocean.palette.backdrop_top = hui::gfx::Color::rgb(0x050b16);
        ocean.palette.backdrop_bottom = hui::gfx::Color::rgb(0x0a1424);
        ocean.backdrop = hui::gfx::BackdropMode::stars;
        ocean.backdrop_colors[0] = hui::gfx::Color::rgb(0x050b16);
        ocean.backdrop_colors[1] = hui::gfx::Color::rgb(0x0a1424);
        ocean.backdrop_colors[2] = hui::gfx::Color::rgb(0x27466e);
        ocean.backdrop_colors[3] = hui::gfx::Color::rgb(0x4a7fb5, 0.60f);
        ocean.surface_high = hui::gfx::Color::rgb(0x18304e);
        ocean.on_primary = hui::gfx::Color::rgb(0x081221);
        ocean.secondary = hui::gfx::Color::rgb(0x18304e);
        ocean.shadow = hui::gfx::Color::rgb(0x000000, 0.40f);
        ocean.light = hui::gfx::Color::rgb(0xd9e7f7, 0.08f);
        presets.push_back(ocean);

        ThemeDef arctic;
        arctic.id = "arctic";
        arctic.name = "Arctic Day";
        arctic.summary = "Cool white, navy ink, a single azure accent — nothing else";
        arctic.palette.dark = false;
        arctic.palette.page = hui::gfx::Color::rgb(0xf4f6f8);
        arctic.palette.surface = hui::gfx::Color::rgb(0xffffff);
        arctic.palette.text = hui::gfx::Color::rgb(0x1c2430);
        arctic.palette.text_muted = hui::gfx::Color::rgb(0x5d6b7a);
        arctic.palette.arabic = hui::gfx::Color::rgb(0x141a22);
        arctic.palette.translation = hui::gfx::Color::rgb(0x3d4a58);
        arctic.palette.accent = hui::gfx::Color::rgb(0x2f6fed);
        arctic.palette.accent_soft = hui::gfx::Color::rgb(0x2f6fed, 0.12f);
        arctic.palette.marker_text = hui::gfx::Color::rgb(0xffffff);
        arctic.palette.rule = hui::gfx::Color::rgb(0xdde3ea);
        arctic.palette.downloaded = hui::gfx::Color::rgb(0x2e7d4f);
        arctic.palette.backdrop = hui::gfx::BackdropMode::gradient;
        arctic.palette.backdrop_top = hui::gfx::Color::rgb(0xf8fafc);
        arctic.palette.backdrop_bottom = hui::gfx::Color::rgb(0xeef1f5);
        arctic.backdrop = hui::gfx::BackdropMode::gradient;
        arctic.backdrop_colors[0] = hui::gfx::Color::rgb(0xf8fafc);
        arctic.backdrop_colors[1] = hui::gfx::Color::rgb(0xeef1f5);
        arctic.backdrop_colors[2] = hui::gfx::Color::rgb(0xffffff);
        arctic.surface_high = hui::gfx::Color::rgb(0xe8edf3);
        arctic.on_primary = hui::gfx::Color::rgb(0xffffff);
        arctic.secondary = hui::gfx::Color::rgb(0xe8edf3);
        arctic.shadow = hui::gfx::Color::rgb(0x1c2430, 0.12f);
        arctic.light = hui::gfx::Color::rgb(0xffffff, 0.60f);
        presets.push_back(arctic);

        // ---- the OLED pack ----
        // On an OLED panel a true black is not a colour choice: every pixel
        // behind the text is switched off, so the inks carry the whole look
        // (owner 2026-12-17: "themes for OLED displays where the black is
        // taken advantage of"). The page stays 0x000000 and the "none"
        // backdrop degrades to a solid page fill — the frame's base layer
        // still repaints, the afterimage guard holds.
        ThemeDef oled_red;
        oled_red.id = "oled_red";
        oled_red.name = "Red Black (OLED)";
        oled_red.summary = "Switched-off black, white Quran ink, signal-red highlight";
        oled_red.palette.dark = true;
        oled_red.palette.page = hui::gfx::Color::rgb(0x000000);
        oled_red.palette.surface = hui::gfx::Color::rgb(0x0a0a0a);
        oled_red.palette.text = hui::gfx::Color::rgb(0xffffff);
        oled_red.palette.text_muted = hui::gfx::Color::rgb(0xb4b4b4);
        oled_red.palette.arabic = hui::gfx::Color::rgb(0xffffff);
        oled_red.palette.translation = hui::gfx::Color::rgb(0xd8d8d8);
        oled_red.palette.accent = hui::gfx::Color::rgb(0xff3b30);
        oled_red.palette.accent_soft = hui::gfx::Color::rgb(0xff3b30, 0.20f);
        oled_red.palette.marker_text = hui::gfx::Color::rgb(0x000000);
        oled_red.palette.rule = hui::gfx::Color::rgb(0x262626);
        oled_red.palette.downloaded = hui::gfx::Color::rgb(0x4ade80);
        oled_red.palette.backdrop = hui::gfx::BackdropMode::none;
        oled_red.backdrop = hui::gfx::BackdropMode::none;
        oled_red.surface_high = hui::gfx::Color::rgb(0x161616);
        oled_red.on_primary = hui::gfx::Color::rgb(0x000000);
        oled_red.secondary = hui::gfx::Color::rgb(0x161616);
        oled_red.shadow = hui::gfx::Color::rgb(0x000000, 0.60f);
        oled_red.light = hui::gfx::Color::rgb(0xffffff, 0.06f);
        presets.push_back(oled_red);

        ThemeDef oled_amber;
        oled_amber.id = "oled_amber";
        oled_amber.name = "Amber Black (OLED)";
        oled_amber.summary = "Switched-off black, terminal amber ink, bright-amber highlight";
        oled_amber.palette.dark = true;
        oled_amber.palette.page = hui::gfx::Color::rgb(0x000000);
        oled_amber.palette.surface = hui::gfx::Color::rgb(0x0a0804);
        oled_amber.palette.text = hui::gfx::Color::rgb(0xffb000);
        oled_amber.palette.text_muted = hui::gfx::Color::rgb(0xb98a2e);
        oled_amber.palette.arabic = hui::gfx::Color::rgb(0xffc24d);
        oled_amber.palette.translation = hui::gfx::Color::rgb(0xd9a441);
        oled_amber.palette.accent = hui::gfx::Color::rgb(0xffd75e);
        oled_amber.palette.accent_soft = hui::gfx::Color::rgb(0xffd75e, 0.18f);
        oled_amber.palette.marker_text = hui::gfx::Color::rgb(0x000000);
        oled_amber.palette.rule = hui::gfx::Color::rgb(0x2b2312);
        oled_amber.palette.downloaded = hui::gfx::Color::rgb(0x86c77f);
        oled_amber.palette.backdrop = hui::gfx::BackdropMode::none;
        oled_amber.backdrop = hui::gfx::BackdropMode::none;
        oled_amber.surface_high = hui::gfx::Color::rgb(0x1a1408);
        oled_amber.on_primary = hui::gfx::Color::rgb(0x000000);
        oled_amber.secondary = hui::gfx::Color::rgb(0x1a1408);
        oled_amber.shadow = hui::gfx::Color::rgb(0x000000, 0.60f);
        oled_amber.light = hui::gfx::Color::rgb(0xffb000, 0.06f);
        presets.push_back(oled_amber);

        ThemeDef oled_jade;
        oled_jade.id = "oled_jade";
        oled_jade.name = "Jade Black (OLED)";
        oled_jade.summary = "Switched-off black, pale jade ink, spring-green highlight";
        oled_jade.palette.dark = true;
        oled_jade.palette.page = hui::gfx::Color::rgb(0x000000);
        oled_jade.palette.surface = hui::gfx::Color::rgb(0x060a08);
        oled_jade.palette.text = hui::gfx::Color::rgb(0xd9ffe6);
        oled_jade.palette.text_muted = hui::gfx::Color::rgb(0x8fb8a0);
        oled_jade.palette.arabic = hui::gfx::Color::rgb(0xeafff2);
        oled_jade.palette.translation = hui::gfx::Color::rgb(0xa8d8b8);
        oled_jade.palette.accent = hui::gfx::Color::rgb(0x3ddc84);
        oled_jade.palette.accent_soft = hui::gfx::Color::rgb(0x3ddc84, 0.18f);
        oled_jade.palette.marker_text = hui::gfx::Color::rgb(0x000000);
        oled_jade.palette.rule = hui::gfx::Color::rgb(0x12291c);
        oled_jade.palette.downloaded = hui::gfx::Color::rgb(0x4ade80);
        oled_jade.palette.backdrop = hui::gfx::BackdropMode::none;
        oled_jade.backdrop = hui::gfx::BackdropMode::none;
        oled_jade.surface_high = hui::gfx::Color::rgb(0x0e1f15);
        oled_jade.on_primary = hui::gfx::Color::rgb(0x000000);
        oled_jade.secondary = hui::gfx::Color::rgb(0x0e1f15);
        oled_jade.shadow = hui::gfx::Color::rgb(0x000000, 0.60f);
        oled_jade.light = hui::gfx::Color::rgb(0x3ddc84, 0.06f);
        presets.push_back(oled_jade);

        return presets;
    }();
    return kPresets;
}

inline const ThemeDef *find_theme_preset(const std::string &id)
{
    for (const ThemeDef &def : theme_presets())
        if (id == def.id)
            return &def;
    return nullptr;
}

// ---- the custom theme ----

// The four colours the reader paints: the page, the Quran text and the
// interface, the translation, and the highlight (the recited word, the
// markers, the rules). Everything else derives from them, so the pairing
// stays coherent however they are mixed.
struct CustomTheme
{
    hui::gfx::Color page = hui::gfx::Color::rgb(0x14161c);
    hui::gfx::Color text = hui::gfx::Color::rgb(0xf5f2e9);
    hui::gfx::Color translation = hui::gfx::Color::rgb(0xe8d9b8);
    hui::gfx::Color accent = hui::gfx::Color::rgb(0xd4af37);
};

// The Mushaf palette for a custom theme: the night-or-day flag follows the
// page's luminance, and the derived tones (surface, muted text, rules, the
// marker ink) mix from the four picks so nothing clashes.
inline ReadingPalette custom_reading_palette(const CustomTheme &custom)
{
    const hui::gfx::Color white = hui::gfx::Color::rgb(0xffffff);
    const hui::gfx::Color black = hui::gfx::Color::rgb(0x000000);
    const bool dark = color_luminance(custom.page) < 0.45f;

    ReadingPalette p;
    p.dark = dark;
    p.page = custom.page;
    p.surface = hui::gfx::mix(custom.page, white, dark ? 0.07f : 0.30f);
    p.text = custom.text;
    p.text_muted = hui::gfx::mix(custom.text, custom.page, 0.38f);
    p.arabic = custom.text;
    p.translation = custom.translation;
    p.accent = custom.accent;
    p.accent_soft = custom.accent.with_alpha(0.16f);
    // The marker's number sits on the accent disc: dark ink on a bright
    // accent, light ink on a deep one.
    p.marker_text = color_luminance(custom.accent) > 0.60f ? hui::gfx::Color::rgb(0x101216)
                                                           : hui::gfx::Color::rgb(0xf4f0e6);
    p.rule = hui::gfx::mix(custom.page, custom.text, 0.18f);
    p.downloaded = dark ? hui::gfx::Color::rgb(0x86c77f) : hui::gfx::Color::rgb(0x3f7a34);
    p.backdrop = hui::gfx::BackdropMode::gradient;
    p.backdrop_top =
        dark ? hui::gfx::mix(custom.page, white, 0.06f) : hui::gfx::mix(custom.page, white, 0.30f);
    p.backdrop_bottom =
        dark ? hui::gfx::mix(custom.page, black, 0.40f) : hui::gfx::mix(custom.page, black, 0.05f);
    return p;
}

// The full definition for a custom theme: the derived palette plus the kit
// fields mixed from the same four picks.
inline ThemeDef custom_theme_def(const CustomTheme &custom)
{
    ThemeDef def;
    def.id = "custom";
    def.name = "Custom theme";
    def.summary = "Your own colours, painted live";
    def.palette = custom_reading_palette(custom);
    const hui::gfx::Color white = hui::gfx::Color::rgb(0xffffff);
    const hui::gfx::Color black = hui::gfx::Color::rgb(0x000000);
    const bool dark = def.palette.dark;
    def.backdrop = hui::gfx::BackdropMode::gradient;
    def.backdrop_colors[0] = def.palette.backdrop_top;
    def.backdrop_colors[1] = def.palette.backdrop_bottom;
    def.backdrop_colors[2] = hui::gfx::mix(def.palette.page, white, dark ? 0.10f : 0.20f);
    def.surface_high = dark ? hui::gfx::mix(def.palette.surface, white, 0.10f)
                            : hui::gfx::mix(def.palette.surface, black, 0.05f);
    def.on_primary = def.palette.marker_text;
    def.secondary = def.surface_high;
    def.shadow =
        dark ? hui::gfx::Color::rgb(0x000000, 0.40f) : hui::gfx::Color::rgb(0x000000, 0.14f);
    def.light =
        dark ? hui::gfx::Color::rgb(0xffffff, 0.10f) : hui::gfx::Color::rgb(0xffffff, 0.55f);
    return def;
}

} // namespace alquran