// Al-Quran - The reading screen: a digital Mushaf, not a list of rows.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "app/palette.hpp"
#include "app/sync_pack.hpp"
#include "core/input.hpp"
#include "quran/db.hpp"
#include "quran/user_store.hpp"
#include "ui/components/component.hpp"
#include "ui/feedback.hpp"
#include "ui/fonts.hpp"

#include <string>
#include <cstdint>
#include <vector>

namespace alquran
{

// The reader's typography choices. Sizes are virtual pixels on the
// 1920 x 1080 canvas; the app scales them for the surface like everything
// else it draws.
struct ReadingSettings
{
    bool dark = true;
    bool show_translation = true;
    float arabic_size = 54.0f;
    float translation_size = 26.0f;
    bool reduced_motion = false;
};

// What the reader needs to light the recited word: the verse whose audio
// plays (surah 0 = nothing), the player's clock in seconds, the size of the
// cached file on the console (the pack's drift guard; -1 when unknown) and
// the reciter's sync pack, null when the reciter has none — the reader then
// falls back to its character-weighted estimate.
struct HighlightState
{
    int surah = 0;
    int ayah = 0;
    float position_s = 0.0f;
    std::int64_t cached_bytes = -1;
    // The playing verse's audio duration in seconds, as the player's demuxer
    // reported it (0 when unknown): the estimate's denominator for verses the
    // pack does not cover.
    float duration_s = 0.0f;
    const SyncPack *pack = nullptr;
};

// What the reading screen asks of its owner after handle().
struct ReadingResult
{
    bool back = false;             // Circle: leave the reading screen
    bool bookmark_changed = false; // Square touched the current verse
    bool bookmark_on = false;      // ... and its new state
    bool position_changed = false; // the current verse moved; audio follows
    bool save_position = false;    // every tenth step: the owner persists it
};

// One laid-out verse: its lines, where the block starts and how tall it is.
// The layout is cached and only rebuilt when the surah or the typography
// changes, so scrolling and navigating cost nothing but drawing.
struct AyahBlock
{
    const AyahInfo *ayah = nullptr;
    float top = 0.0f;
    float height = 0.0f;
    std::vector<std::string> arabic_lines;
    std::vector<std::string> translation_lines;
};

// The Mushaf view. Arabic is the dominant element: large, right-aligned,
// shaped by the kit's HarfBuzz engine with the bundled Uthmani face. Each
// verse ends in a gold marker with its number; the translation sits beneath
// it in the interface's own type. The current verse is highlighted and the
// page scrolls to keep it in view.
class ReadingView
{
  public:
    // The database never changes after start-up; the fonts, palette and
    // typography can (the theme toggle changes all three).
    void set_db(const QuranDb *db)
    {
        db_ = db;
    }
    void set_fonts(const hui::ui::Fonts *fonts)
    {
        fonts_ = fonts;
    }
    void set_palette(const ReadingPalette &palette)
    {
        palette_ = palette;
    }
    void set_settings(const ReadingSettings &settings);
    // The selected reciter's display name, drawn beside the surah's meta
    // line so the reader always knows whose voice the Mushaf is set to.
    void set_reciter_label(std::string label)
    {
        reciter_label_ = label;
    }

    // Opens a verse: the surah scrolls to it and the highlight follows it.
    void open(int sura, int aya);
    // Opens the first verse of a juz (its validated starting position).
    void open_juz(int juz);
    // Moves the highlight to an explicit verse without open()'s scroll
    // reset: the recitation's auto-advance uses it so the Mushaf follows
    // the audio, gliding the new verse into view as navigation does.
    void follow(int sura, int aya);
    // Remembers where the reader was, for the next launch.
    void persist(UserStore &store) const;

    int sura() const;
    int aya() const;
    // 0..1 through the current surah, for the progress indicator.
    float progress() const;
    bool is_bookmarked() const;
    // The owner tracks whether the current verse is bookmarked; the view
    // only draws the marker it earns.
    void set_bookmarked(bool value)
    {
        bookmarked_ = value;
    }
    // The recitation highlight's inputs; the owner pushes them every frame.
    void set_highlight(const HighlightState &state)
    {
        highlight_ = state;
    }

    ReadingResult handle(const hui::InputFrame &input, float dt);
    void update(float dt);
    void draw(hui::ui::Canvas &canvas);

  private:
    struct Layout
    {
        // The column runs to the left safe margin: the left third of the TV
        // sat empty beside the verses (owner's ask, 2026-12-14), and the
        // right edge stops before the button legend at x 1664.
        float column_left = 124.0f;
        float column_right = 1620.0f;
        float body_top = 216.0f;
        float body_bottom = 1006.0f;
        float marker_space = 88.0f;
        float ayah_gap = 42.0f;
        float translation_gap = 18.0f;
        float bismillah_extra = 34.0f;
    };

    void step_ayah(int direction, ReadingResult &result);
    void change_surah(int direction, ReadingResult &result);
    void scroll_by(float pixels);
    void scroll_to_current();
    void ensure_current_visible();
    void rebuild_blocks();
    float arabic_line_height() const;
    float translation_line_height() const;
    float bismillah_height() const;
    // Draws one block's verses and its marker; returns the y under it.
    float draw_block(const hui::ui::Canvas &canvas, const AyahBlock &block, bool current) const;
    // The button legend in the margin beside the verses: the pad's whole
    // vocabulary, so the Mushaf needs no manual.
    void draw_legend(const hui::ui::Canvas &canvas) const;

    const QuranDb *db_ = nullptr;
    const hui::ui::Fonts *fonts_ = nullptr;
    ReadingPalette palette_ = dark_reading_palette();
    ReadingSettings settings_;
    Layout layout_;

    int sura_ = 1;
    int aya_ = 1;
    bool bookmarked_ = false;
    HighlightState highlight_;
    std::vector<AyahBlock> blocks_;
    float total_height_ = 0.0f;
    float bismillah_height_ = 0.0f;
    float scroll_ = 0.0f;
    float scroll_target_ = 0.0f;
    // Analog scroll velocity from the left stick and a held D-pad, applied
    // per frame in update() so the page glides instead of stepping.
    float stick_velocity_ = 0.0f;
    // Verse glide: a held R2/L2 repeats the verse step, the rate scaling
    // with trigger pressure; the right stick glides the same way, its
    // deflection setting the rate (down = next, up = prev). The timers
    // accumulate in handle(), the only place that steps verses.
    float glide_hold_t_ = 0.0f;
    float glide_next_step_ = 0.0f;
    int glide_hold_dir_ = 0;
    float stick_glide_t_ = 0.0f;
    float stick_glide_next_ = 0.0f;
    // Glide heartbeat: accumulates during a sustained glide episode and
    // logs the live state once per two seconds (handle()), so the next
    // "stuck scrolling" report is attributable from app.log.
    float glide_log_t_ = 0.0f;
    int stick_glide_dir_ = 0;
    int steps_since_save_ = 0;
    // What the cached layout was built for; any change rebuilds it.
    std::string cache_signature_;
    // Set when typography changed under the reader: the next rebuild
    // re-anchors the selected verse at the top, so a text-size change never
    // loses the highlighted verse off-screen.
    bool reanchor_current_ = false;
    // The reciter's name for the header's meta line; owner-supplied.
    std::string reciter_label_;
};

} // namespace alquran