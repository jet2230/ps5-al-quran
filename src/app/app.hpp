// Al-Quran - The application: screens, navigation and the reader's state.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "app/palette.hpp"
#include "app/reading.hpp"
#include "app/recitation.hpp"
#include "app/uthmani_text.hpp"
#include "audio/cues.hpp"
#include "audio/mixer.hpp"
#include "core/input.hpp"
#include "gfx/draw_list.hpp"
#include "gfx/renderer.hpp"
#include "quran/db.hpp"
#include "quran/user_store.hpp"
#include "ui/components/component.hpp"
#include "ui/components/list.hpp"
#include "ui/feedback.hpp"
#include "ui/fonts.hpp"
#include "ui/theme.hpp"

#include <chrono>
#include <memory>
#include <string>

namespace alquran
{

// Owns every screen and routes the controller to the one that has focus.
// The kit's components own their own motion, sound and focus; this class
// owns which screen is up, what the reader has saved, and the theme that
// follows the reader's choice.
class App
{
  public:
    // Opens the bundled Quran database and the reader's store, applies the
    // saved preferences and builds every screen. *error says what failed.
    bool init(const std::string &db_path, const std::string &store_path,
              const hui::ui::Fonts *fonts, hui::audio::Mixer *mixer, std::string *error);

    void update(const hui::InputFrame &input, float dt, hui::ui::Feedback &feedback);
    void draw(hui::ui::Canvas &canvas, float time);

    // The frame's backdrop, for the owner to hand to the renderer before
    // the draw list is drawn. `time` drives its idle motion.
    hui::gfx::BackdropSpec backdrop(float time) const;

    hui::gfx::DrawList &list()
    {
        return list_;
    }

  private:
    enum class Screen
    {
        kHome,
        kSurahs,
        kJuz,
        kBookmarks,
        kReading,
        kSettings,
    };

    // ---- navigation ----
    void show_home();
    void show_surahs();
    void show_juz();
    void show_bookmarks();
    void show_settings();
    void enter_reading(int sura, int aya);
    void leave_reading();
    void toggle_theme();

    // ---- list contents ----
    void rebuild_home();
    void rebuild_surahs();
    void rebuild_juzs();
    void rebuild_bookmarks();
    void rebuild_settings();
    void style_list(hui::ui::ListView &list, float row_height, float title_size);

    // ---- preferences ----
    void load_settings();
    void persist_settings();
    void apply_settings();
    static hui::ui::Theme pick_theme(bool dark);
    static const char *arabic_size_label(float size);
    static const char *translation_size_label(float size);
    void cycle_arabic_size();
    void cycle_translation_size();
    // Recitation policy: where the queue goes when a verse ends, and the
    // prefetch hint that keeps auto-advance off the network.
    void advance_recitation(int surah, int ayah);
    void prefetch_after(int surah, int ayah);

    QuranDb db_;
    UserStore store_;
    ReadingView reading_;
    // Rate limiter for the frame-stall watchdog in update().
    std::chrono::steady_clock::time_point last_stall_log_{};
    std::unique_ptr<UthmaniText> uthmani_;
    std::unique_ptr<RecitationPlayer> recitation_;
    const hui::ui::Fonts *fonts_ = nullptr;

    hui::ui::ListView home_;
    hui::ui::ListView surahs_;
    hui::ui::ListView juz_;
    hui::ui::ListView bookmarks_;
    hui::ui::ListView settings_;
    hui::gfx::DrawList list_;

    Screen screen_ = Screen::kHome;
    Screen return_screen_ = Screen::kHome;
    ReadingPalette palette_ = dark_reading_palette();
    ReadingSettings reading_settings_;
    hui::ui::Theme theme_ = hui::ui::default_theme();
};

} // namespace alquran