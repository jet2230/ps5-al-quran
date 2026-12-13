// Al-Quran - The application: screens, navigation and the reader's state.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/app.hpp"
#include "app/uthmani_text.hpp"
#include "core/version.hpp"
#include "platform/ps5/system.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <vector>

namespace alquran
{

namespace
{

constexpr float kSafeMargin = 96.0f;
// A triangle press shorter than this is a tap (pause/resume); at or above
// it the hold restarts the current verse from its top.
constexpr float kTriangleHoldSeconds = 0.6f;

std::string to_text(int value)
{
    return std::to_string(value);
}

// The verse a screen's list points at lives in the item's tag.
int tag_of(const hui::ui::ListItem &item)
{
    return item.tag;
}

} // namespace

bool App::init(const std::string &db_path, const std::string &store_path,
               const hui::ui::Fonts *fonts, hui::audio::Mixer *mixer, std::string *error)
{
    fonts_ = fonts;
    // The About row shows the build this app is running: the packaged
    // contentVersion, which matches the GitHub release tag.
    about_version_ = hui::read_content_version("/app0/sce_sys/param.json");
    if (about_version_.empty())
        about_version_ = "unknown";
    if (!db_.open(db_path, error))
        return false;
    if (!store_.open(store_path, error))
        return false;

    reading_.set_db(&db_);
    reading_.set_fonts(fonts);

    // The Uthmani shaper: every Font draws its Arabic runs through it, so
    // the Quran, the surah names and the bismillah all share one HarfBuzz
    // face and one distance-field atlas.
    uthmani_ = std::make_unique<UthmaniText>();
    std::string shaper_error;
    if (!uthmani_->init("/app0/assets/fonts/Hafs.ttf", &shaper_error))
    {
        *error = shaper_error;
        return false;
    }
    for (const hui::ui::FontRef *ref :
         {&fonts->regular, &fonts->semibold, &fonts->display, &fonts->mono})
        ref->font->set_complex(uthmani_.get());

    load_settings();
    apply_settings();

    // A previous session may have died mid-apply: the staging folder and
    // its manifest survived, so finish the swap before the first frame.
    // File work only -- no network, no UI.
    updater_.resume_staged_apply();

    // Recitation: mp3 cache under the reader's data volume, streamed through
    // the mixer's first deck. A cache the volume refuses leaves the player
    // idle rather than taking the whole app down.
    recitation_ = std::make_unique<RecitationPlayer>();
    const std::size_t slash = store_path.find_last_of('/');
    const std::string cache_dir = slash == std::string::npos
                                      ? std::string("/download0/alquran/audio")
                                      : store_path.substr(0, slash) + "/audio";
    std::string recite_error;
    if (!recitation_->init(
            cache_dir, [this](int surah, int ayah) { advance_recitation(surah, ayah); },
            &recite_error))
    {
        hui::sys::log("[alquran] recitation disabled: %s", recite_error.c_str());
        recitation_.reset();
    }
    else if (mixer != nullptr)
    {
        recitation_->attach(*mixer);
    }

    style_list(home_, 92.0f, 30.0f);
    style_list(surahs_, 84.0f, 27.0f);
    style_list(juz_, 80.0f, 27.0f);
    style_list(bookmarks_, 84.0f, 27.0f);
    style_list(settings_, 84.0f, 27.0f);
    surahs_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    juz_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    bookmarks_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    settings_.set_bounds({kSafeMargin, 260.0f, 820.0f, 560.0f});
    home_.set_bounds({kSafeMargin, 320.0f, 820.0f, 620.0f});

    // Search: the kit's standard form. The provider runs the Quran-wide
    // search and keeps its priority order (chapter, juz, page, verse, name,
    // text) as the suggestion order; each suggestion carries the hit's index
    // so opening it jumps the Mushaf. The keyboard is the one players know.
    search_field_.style.max_rows = 6;
    // A silent pad, same as the lists: the kit rumbles on focus and key
    // presses by default, and the search screen is where that shows up.
    search_field_.style.sounds.rumble = 0.0f;
    search_field_.set_placeholder("Search chapters, juz, pages, verses, names or text…");
    search_field_.set_bounds({kSafeMargin, 232.0f, 1180.0f, search_field_.preferred_height()});
    search_field_.provider = [this](std::string_view query, std::vector<hui::ui::Suggestion> &out)
    {
        search_hits_ = search_.run(std::string(query), 200);
        out.reserve(search_hits_.size());
        for (std::size_t i = 0; i < search_hits_.size(); ++i)
            out.push_back({search_hits_[i].title, search_hits_[i].subtitle, static_cast<int>(i)});
    };
    search_keyboard_.style.bindings = hui::ui::KeyboardBindings::standard();
    search_keyboard_.style.max_length = 64;
    search_keyboard_.style.sounds.rumble = 0.0f;
    search_keyboard_.set_bounds({430.0f, 626.0f, 1060.0f, 414.0f});
    search_keyboard_.on_text = [this](std::string_view utf8) { search_field_.insert(utf8); };
    search_keyboard_.on_backspace = [this] { search_field_.backspace(); };

    rebuild_home();
    rebuild_surahs();
    rebuild_juzs();
    rebuild_bookmarks();
    rebuild_settings();
    show_home();
    return true;
}

// ---- preferences ----

void App::load_settings()
{
    reading_settings_.dark = store_.get_setting("theme_dark", "1") != "0";
    reading_settings_.show_translation = store_.get_setting("show_translation", "1") != "0";
    const std::string arabic = store_.get_setting("arabic_size", "");
    reading_settings_.arabic_size =
        arabic.empty() ? 54.0f : static_cast<float>(std::atof(arabic.c_str()));
    const std::string translation = store_.get_setting("translation_size", "");
    reading_settings_.translation_size =
        translation.empty() ? 26.0f : static_cast<float>(std::atof(translation.c_str()));
}

void App::persist_settings()
{
    store_.set_setting("theme_dark", reading_settings_.dark ? "1" : "0");
    store_.set_setting("show_translation", reading_settings_.show_translation ? "1" : "0");
    store_.set_setting("arabic_size", std::to_string(reading_settings_.arabic_size));
    store_.set_setting("translation_size", std::to_string(reading_settings_.translation_size));
}

void App::apply_settings()
{
    palette_ = reading_settings_.dark ? dark_reading_palette() : light_reading_palette();
    theme_ = pick_theme(reading_settings_.dark);
    reading_.set_palette(palette_);
    reading_.set_settings(reading_settings_);
    for (hui::ui::ListView *list : {&home_, &surahs_, &juz_, &bookmarks_, &settings_})
        list->style.theme = theme_;
    search_field_.style.theme = theme_;
    search_keyboard_.style.theme = theme_;
    restart_dialog_.style.theme = theme_;
}

hui::ui::Theme App::pick_theme(bool dark)
{
    // The ProsperoStore look, in the Mushaf's own colours: one custom theme
    // for every screen — a coal-navy page with ivory text and gold under an
    // aurora sky by night, warm paper with deep gold by day — instead of one
    // of the kit's built-in galleries. The store's signature is the theme
    // itself (its farlight theme is data, not code), the glow highlight that
    // glides between rows, and the aurora behind it; all three live here.
    hui::ui::Theme t{};
    if (dark)
    {
        t.id = "mushaf-dark";
        t.name = "Mushaf Night";
        t.family = "Al-Quran";
        t.summary = "Charcoal-navy page, ivory text, gold accent under an aurora sky";
        t.backdrop.mode = hui::gfx::BackdropMode::aurora;
        t.backdrop.colors[0] = hui::gfx::Color::rgb(0x090c12);
        t.backdrop.colors[1] = hui::gfx::Color::rgb(0x141a28);
        t.backdrop.colors[2] = hui::gfx::Color::rgb(0x2a3140);
        t.backdrop.colors[3] = hui::gfx::Color::rgb(0x8a7440, 0.55f);
        t.page = hui::gfx::Color::rgb(0x10141c);
        t.surface = hui::gfx::Color::rgb(0x1a2030);
        t.surface_high = hui::gfx::Color::rgb(0x222a3c);
        t.text = hui::gfx::Color::rgb(0xece4d2);
        t.text_muted = hui::gfx::Color::rgb(0x9aa3b2);
        t.primary = hui::gfx::Color::rgb(0xc9a44a);
        t.on_primary = hui::gfx::Color::rgb(0x10141c);
        t.secondary = hui::gfx::Color::rgb(0x222a3c);
        t.on_secondary = t.text;
        t.accent = t.primary;
        t.outline = hui::gfx::Color::rgb(0x2a3140);
        t.focus = t.primary;
        t.shadow = hui::gfx::Color::rgb(0x000000, 0.35f);
        t.light = hui::gfx::Color::rgb(0xece4d2, 0.10f);
    }
    else
    {
        t.id = "mushaf-light";
        t.name = "Mushaf Day";
        t.family = "Al-Quran";
        t.summary = "Warm parchment, ink text, deep gold on grained paper";
        t.backdrop.mode = hui::gfx::BackdropMode::paper;
        t.backdrop.colors[0] = hui::gfx::Color::rgb(0xf3edde);
        t.backdrop.colors[1] = hui::gfx::Color::rgb(0xe9e2cf);
        t.backdrop.colors[2] = hui::gfx::Color::rgb(0xfbf7ec);
        t.page = hui::gfx::Color::rgb(0xefe9da);
        t.surface = hui::gfx::Color::rgb(0xf7f2e6);
        t.surface_high = hui::gfx::Color::rgb(0xeae2cd);
        t.text = hui::gfx::Color::rgb(0x2a2620);
        t.text_muted = hui::gfx::Color::rgb(0x6d675c);
        t.primary = hui::gfx::Color::rgb(0x8a6d1f);
        t.on_primary = hui::gfx::Color::rgb(0xf7f2e6);
        t.secondary = hui::gfx::Color::rgb(0xeae2cd);
        t.on_secondary = t.text;
        t.accent = t.primary;
        t.outline = hui::gfx::Color::rgb(0xd8cfb8);
        t.focus = t.primary;
        t.shadow = hui::gfx::Color::rgb(0x2a2620, 0.14f);
        t.light = hui::gfx::Color::rgb(0xffffff, 0.55f);
    }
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
    t.dark = dark;
    return t;
}

const char *App::arabic_size_label(float size)
{
    if (size < 50.0f)
        return "Small";
    if (size < 62.0f)
        return "Medium";
    return "Large";
}

const char *App::translation_size_label(float size)
{
    if (size < 24.5f)
        return "Small";
    if (size < 29.0f)
        return "Medium";
    return "Large";
}

void App::cycle_arabic_size()
{
    const float sizes[] = {44.0f, 54.0f, 68.0f};
    float next = 54.0f;
    for (int i = 0; i < 3; ++i)
        if (std::fabs(sizes[i] - reading_settings_.arabic_size) < 0.5f)
            next = sizes[(i + 1) % 3];
    reading_settings_.arabic_size = next;
    persist_settings();
    apply_settings();
    rebuild_settings();
}

void App::cycle_translation_size()
{
    const float sizes[] = {22.0f, 26.0f, 32.0f};
    float next = 26.0f;
    for (int i = 0; i < 3; ++i)
        if (std::fabs(sizes[i] - reading_settings_.translation_size) < 0.5f)
            next = sizes[(i + 1) % 3];
    reading_settings_.translation_size = next;
    persist_settings();
    apply_settings();
    rebuild_settings();
}

// ---- navigation ----

void App::show_home()
{
    screen_ = Screen::kHome;
    rebuild_home();
    home_.set_active(true);
    home_.set_focus(0);
    home_.enter();
}

void App::show_surahs()
{
    return_screen_ = screen_;
    screen_ = Screen::kSurahs;
    surahs_.set_active(true);
    surahs_.set_focus(0);
    surahs_.enter();
}

void App::show_juz()
{
    return_screen_ = screen_;
    screen_ = Screen::kJuz;
    juz_.set_active(true);
    juz_.set_focus(0);
    juz_.enter();
}

void App::show_bookmarks()
{
    return_screen_ = screen_;
    screen_ = Screen::kBookmarks;
    rebuild_bookmarks();
    bookmarks_.set_active(true);
    bookmarks_.set_focus(0);
    bookmarks_.enter();
}

void App::show_settings()
{
    return_screen_ = screen_;
    screen_ = Screen::kSettings;
    rebuild_settings();
    settings_.set_active(true);
    settings_.set_focus(0);
    settings_.enter();
}

void App::enter_reading(int sura, int aya)
{
    // The button may still be physically held from the previous screen;
    // the hold state belongs to one press on this screen only.
    triangle_down_ = false;
    triangle_hold_ = 0.0f;
    triangle_restart_fired_ = false;
    reading_.open(sura, aya);
    reading_.set_bookmarked(store_.is_bookmarked(sura, aya));
    store_.record_history(sura, aya);
    prefetch_after(sura, aya);
    // Jumping out of the search lands back on the Mushaf's own return
    // point, never on the search itself.
    return_screen_ = screen_ == Screen::kSearch ? Screen::kReading : screen_;
    screen_ = Screen::kReading;
}

void App::leave_reading()
{
    if (recitation_ != nullptr)
        recitation_->stop();
    reading_.persist(store_);
    screen_ = return_screen_;
    switch (screen_)
    {
    case Screen::kSurahs:
        surahs_.set_active(true);
        break;
    case Screen::kJuz:
        juz_.set_active(true);
        break;
    case Screen::kBookmarks:
        bookmarks_.set_active(true);
        break;
    case Screen::kSettings:
        settings_.set_active(true);
        break;
    default:
        show_home();
        return;
    }
}

void App::show_search()
{
    screen_ = Screen::kSearch;
    search_typing_ = false;
    search_field_.clear();
    search_field_.set_active(true);
    search_keyboard_.set_active(false);
}

void App::close_search()
{
    // The search is only opened from the Mushaf; it always closes back
    // onto it, recitation and all.
    screen_ = Screen::kReading;
    search_typing_ = false;
}

void App::toggle_theme()
{
    reading_settings_.dark = !reading_settings_.dark;
    persist_settings();
    apply_settings();
    rebuild_home();
    rebuild_settings();
}

// ---- list contents ----

void App::style_list(hui::ui::ListView &list, float row_height, float title_size)
{
    list.style.theme = theme_;
    list.style.row_height = row_height;
    list.style.title_size = title_size;
    list.style.subtitle_size = title_size * 0.68f;
    list.style.value_size = title_size * 0.8f;
    // The store's look: a glow that glides between rows, no dividers, and
    // the scroll thumb that shows where in the mushaf the list stands.
    list.style.highlight.kind = hui::ui::HighlightKind::glow;
    list.style.dividers = false;
    list.style.scroll_thumb = true;
    list.style.wrap = false;
    // A silent pad: the kit rumbles on every focus move and press, and on a
    // TV sofa that reads as a fault rather than feedback.
    list.style.sounds.rumble = 0.0f;
}

void App::rebuild_home()
{
    std::vector<hui::ui::ListItem> items;
    const int sura = store_.last_sura();
    const int aya = store_.last_aya();
    const AyahInfo *last = db_.ayah(sura, aya);
    std::string subtitle = "Begin with Al-Fatiha";
    if (last != nullptr)
    {
        const SurahInfo *info = db_.surah(last->sura);
        if (info != nullptr)
            subtitle = info->name_en + " " + to_text(last->sura) + ":" + to_text(last->aya) +
                       "  ·  Page " + to_text(last->page);
    }
    items.push_back({"Continue Reading", subtitle, "", "", {}, true, false, false, 0});
    items.push_back(
        {"Browse Surahs", "All 114 surahs of the Quran", "", "", {}, true, false, false, 1});
    items.push_back(
        {"Browse Juz", "The 30 juz, from Al-Fatiha to An-Nas", "", "", {}, true, false, false, 2});
    items.push_back({"Bookmarks",
                     to_text(static_cast<int>(store_.bookmarks().size())) + " saved verses",
                     "",
                     "",
                     {},
                     true,
                     false,
                     false,
                     3});
    items.push_back(
        {"Settings", "Theme, text sizes, translation", "", "", {}, true, false, false, 4});
    items.push_back({"Quit", "Exit Noble Quran", "", "", {}, true, false, false, 5});
    home_.set_items(items);
}

void App::rebuild_surahs()
{
    std::vector<hui::ui::ListItem> items;
    for (const SurahInfo &surah : db_.surahs())
    {
        hui::ui::ListItem item;
        item.title = surah.name_en + "  (" + surah.name_translit + ")";
        item.subtitle = surah.type + "  ·  " + to_text(surah.ayah_count) + " ayat";
        item.badge = to_text(surah.index);
        item.value = surah.name_ar;
        item.chevron = true;
        item.tag = surah.index;
        items.push_back(std::move(item));
    }
    surahs_.set_items(items);
}

void App::rebuild_juzs()
{
    std::vector<hui::ui::ListItem> items;
    const std::vector<JuzStart> &starts = db_.juz_starts();
    for (std::size_t i = 0; i < starts.size(); ++i)
    {
        const JuzStart &start = starts[i];
        const std::size_t end_global = i + 1 < starts.size()
                                           ? static_cast<std::size_t>(starts[i + 1].global) - 1
                                           : static_cast<std::size_t>(db_.ayahs().size());
        const AyahInfo *first = db_.ayah_at_global(start.global);
        const AyahInfo *last = db_.ayah_at_global(static_cast<int>(end_global));
        hui::ui::ListItem item;
        item.title = "Juz " + to_text(start.juz);
        if (first != nullptr && last != nullptr)
        {
            const SurahInfo *fs = db_.surah(first->sura);
            const SurahInfo *ls = db_.surah(last->sura);
            item.subtitle = std::string(fs != nullptr ? fs->name_en : "?") + " " +
                            to_text(first->sura) + ":" + to_text(first->aya) + "  to  " +
                            (ls != nullptr ? ls->name_en : "?") + " " + to_text(last->sura) + ":" +
                            to_text(last->aya);
        }
        item.value = to_text(start.juz);
        item.chevron = true;
        item.tag = start.juz;
        items.push_back(std::move(item));
    }
    juz_.set_items(items);
}

void App::rebuild_bookmarks()
{
    std::vector<hui::ui::ListItem> items;
    for (const Bookmark &bookmark : store_.bookmarks())
    {
        const AyahInfo *ayah = db_.ayah(bookmark.sura, bookmark.aya);
        const SurahInfo *info = db_.surah(bookmark.sura);
        hui::ui::ListItem item;
        item.title = info != nullptr ? info->name_en : "?";
        item.subtitle = to_text(bookmark.sura) + ":" + to_text(bookmark.aya) +
                        (ayah != nullptr ? "  ·  Page " + to_text(ayah->page) : "");
        item.value = info != nullptr ? info->name_ar : "";
        item.chevron = true;
        item.tag = bookmark.sura * 1000 + bookmark.aya;
        items.push_back(std::move(item));
    }
    if (items.empty())
    {
        hui::ui::ListItem empty;
        empty.title = "No bookmarks yet";
        empty.subtitle = "Press Square while reading to save a verse";
        empty.disabled = true;
        items.push_back(empty);
    }
    bookmarks_.set_items(items);
}

void App::rebuild_settings()
{
    std::vector<hui::ui::ListItem> items;
    auto row = [](const char *title, const std::string &subtitle, const std::string &value, int tag)
    {
        hui::ui::ListItem item;
        item.title = title;
        item.subtitle = subtitle;
        item.value = value;
        item.chevron = true;
        item.tag = tag;
        return item;
    };
    items.push_back(row("Theme", "The appearance of every screen",
                        reading_settings_.dark ? "Dark" : "Light", 0));
    items.push_back(row("Translation", "English beneath each verse",
                        reading_settings_.show_translation ? "On" : "Off", 1));
    items.push_back(row("Arabic text", "The size of the Quran itself",
                        arabic_size_label(reading_settings_.arabic_size), 2));
    items.push_back(row("Translation text", "The size of the English",
                        translation_size_label(reading_settings_.translation_size), 3));
    items.push_back(row("About",
                        "by Zahir Ali  ·  jet2230@gmail.com  ·  Tanzil text  ·  Yasser "
                        "Ad-Dussary",
                        about_version_, 4));
    items.push_back(row("Software update", "New versions from the project's GitHub releases",
                        updater_.status_text(), 5));
    settings_.set_items(items);
}

// ---- the frame ----

void App::update(const hui::InputFrame &input, float dt, hui::ui::Feedback &feedback)
{
    using hui::Action;
    using hui::InputFrame;

    // Frame-stall watchdog: measures the REAL frame time here, because the
    // dt that arrives is clamped to 50 ms in the main loop (animation
    // stability) — the old dt-based check could therefore never fire and
    // logged nothing through a minutes-long freeze (observed 2026-12-13).
    // One line per two seconds at most, with screen and reading position.
    const std::int64_t now_us = hui::sys::monotonic_us();
    if (last_frame_us_ != 0)
    {
        const float real_dt = static_cast<float>(now_us - last_frame_us_) / 1e6f;
        stall_log_cooldown_ = std::max(0.0f, stall_log_cooldown_ - real_dt);
        if (real_dt > 0.15f && stall_log_cooldown_ <= 0.0f)
        {
            stall_log_cooldown_ = 2.0f;
            hui::sys::log("[app] frame stall: dt=%.0f ms screen=%d reading=%d:%d",
                          real_dt * 1000.0f, static_cast<int>(screen_), reading_.sura(),
                          reading_.aya());
        }
    }
    last_frame_us_ = now_us;

    // An update that landed waits for the restart: prompt once, and its
    // button exits so the new build runs on the next launch.
    if (!update_prompt_shown_ && updater_.state() == UpdateManager::State::kApplied)
    {
        update_prompt_shown_ = true;
        hui::ui::DialogContent content;
        content.icon = hui::ui::StatusKind::success;
        content.title = "Update installed";
        content.body = "Restart Noble Quran to use the new version.";
        content.buttons = {{"Restart", hui::ui::ButtonKind::primary, false}};
        content.default_button = 0;
        restart_dialog_.open(content, feedback);
    }
    // The prompt is modal: while it is open it takes every input, so the
    // screen behind waits. Its exit animation keeps running after a dismiss.
    if (restart_dialog_.is_open())
    {
        const hui::ui::Event event = restart_dialog_.handle(input, feedback);
        restart_dialog_.update(dt);
        if (event == hui::ui::Event::activated)
            hui::sys::quit(); // [[noreturn]] — the new build runs on relaunch
        return;
    }
    restart_dialog_.update(dt);

    switch (screen_)
    {
    case Screen::kHome:
    {
        const hui::ui::Event event = home_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            switch (tag_of(home_.item(home_.focus())))
            {
            case 0:
                enter_reading(store_.last_sura(), store_.last_aya());
                feedback.play(hui::audio::Cue::open);
                break;
            case 1:
                show_surahs();
                feedback.play(hui::audio::Cue::open);
                break;
            case 2:
                show_juz();
                feedback.play(hui::audio::Cue::open);
                break;
            case 3:
                show_bookmarks();
                feedback.play(hui::audio::Cue::open);
                break;
            case 5:
                // Quit lives on the main menu: leave the app. The O button
                // no longer quits anywhere.
                hui::sys::quit(); // [[noreturn]]
            default:
                show_settings();
                feedback.play(hui::audio::Cue::open);
                break;
            }
        }
        // The O button no longer quits; Quit is a row on this menu.
        home_.update(dt);
        break;
    }
    case Screen::kSurahs:
    {
        const hui::ui::Event event = surahs_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            enter_reading(tag_of(surahs_.item(surahs_.focus())), 1);
            feedback.play(hui::audio::Cue::open);
        }
        else if (event == hui::ui::Event::cancelled)
        {
            show_home();
            feedback.play(hui::audio::Cue::back);
        }
        surahs_.update(dt);
        break;
    }
    case Screen::kJuz:
    {
        const hui::ui::Event event = juz_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            const int juz = tag_of(juz_.item(juz_.focus()));
            const AyahInfo *first =
                db_.ayah_at_global(juz < static_cast<int>(db_.juz_starts().size())
                                       ? db_.juz_starts()[static_cast<std::size_t>(juz) - 1].global
                                       : 1);
            enter_reading(first != nullptr ? first->sura : 1, first != nullptr ? first->aya : 1);
            feedback.play(hui::audio::Cue::open);
        }
        else if (event == hui::ui::Event::cancelled)
        {
            show_home();
            feedback.play(hui::audio::Cue::back);
        }
        juz_.update(dt);
        break;
    }
    case Screen::kBookmarks:
    {
        const hui::ui::Event event = bookmarks_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            const int tag = tag_of(bookmarks_.item(bookmarks_.focus()));
            if (tag > 0)
            {
                enter_reading(tag / 1000, tag % 1000);
                feedback.play(hui::audio::Cue::open);
            }
        }
        else if (event == hui::ui::Event::cancelled)
        {
            show_home();
            feedback.play(hui::audio::Cue::back);
        }
        bookmarks_.update(dt);
        break;
    }
    case Screen::kSettings:
    {
        // The update row's value is live: the check runs on a worker thread,
        // so its text is refreshed from the manager. Find the row by tag.
        for (int i = 0; i < static_cast<int>(settings_.items().size()); ++i)
            if (settings_.item(i).tag == 5)
            {
                settings_.item(i).value = updater_.status_text();
                break;
            }
        const hui::ui::Event event = settings_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            switch (tag_of(settings_.item(settings_.focus())))
            {
            case 0:
                toggle_theme();
                feedback.play(hui::audio::Cue::toggle);
                break;
            case 1:
                reading_settings_.show_translation = !reading_settings_.show_translation;
                persist_settings();
                apply_settings();
                rebuild_settings();
                feedback.play(hui::audio::Cue::toggle);
                break;
            case 2:
                cycle_arabic_size();
                feedback.play(hui::audio::Cue::slider);
                break;
            case 3:
                cycle_translation_size();
                feedback.play(hui::audio::Cue::slider);
                break;
            case 5:
                // Check (or re-check) for a newer release; the row's value
                // follows the worker through every phase.
                updater_.start();
                feedback.play(hui::audio::Cue::open);
                break;
            default:
                feedback.play(hui::audio::Cue::error);
                break;
            }
        }
        else if (event == hui::ui::Event::cancelled)
        {
            show_home();
            feedback.play(hui::audio::Cue::back);
        }
        settings_.update(dt);
        break;
    }
    case Screen::kReading:
    {
        // The touchpad click opens the search (the old R3 binding is gone).
        if (input.is_pressed(Action::touch))
        {
            show_search();
            feedback.play(hui::audio::Cue::open);
        }
        if (input.is_pressed(Action::west))
        {
            const bool on = store_.toggle_bookmark(reading_.sura(), reading_.aya());
            reading_.set_bookmarked(on);
            feedback.play(on ? hui::audio::Cue::favorite_on : hui::audio::Cue::favorite_off);
        }
        // Triangle: tap pauses/resumes; holding restarts the current verse
        // from the top. The tap fires on release so a hold is never also
        // read as a pause, and the restart latches once per press.
        if (recitation_ != nullptr)
        {
            const bool north_held = input.is_held(Action::north);
            if (input.is_pressed(Action::north))
            {
                triangle_down_ = true;
                triangle_hold_ = 0.0f;
                triangle_restart_fired_ = false;
            }
            if (north_held)
                triangle_hold_ += dt;
            if (north_held && !triangle_restart_fired_ && triangle_hold_ >= kTriangleHoldSeconds &&
                recitation_->state() != RecitationPlayer::State::kIdle)
            {
                triangle_restart_fired_ = true;
                recitation_->restart();
                feedback.play(hui::audio::Cue::toggle);
            }
            if (!north_held && triangle_down_)
            {
                triangle_down_ = false;
                if (!triangle_restart_fired_)
                {
                    recitation_->toggle(reading_.sura(), reading_.aya());
                    feedback.play(hui::audio::Cue::toggle);
                }
            }
        }
        if (recitation_ != nullptr && input.is_pressed(Action::confirm))
        {
            recitation_->cycle_repeat();
            feedback.play(hui::audio::Cue::toggle);
        }
        const ReadingResult result = reading_.handle(input, dt);
        if (result.bookmark_changed)
            reading_.set_bookmarked(result.bookmark_on);
        if (result.theme_toggle)
        {
            toggle_theme();
            feedback.play(hui::audio::Cue::toggle);
        }
        if (result.position_changed)
        {
            // The view flags a save at most every ten verses: persisting on
            // every glide step put an fsync-bound SQLite insert on the UI
            // thread ten times a second and stalled the whole screen during
            // fast scrolling (observed 2026-12-13). Leaving the screen
            // persists whatever the glide did not reach.
            if (result.save_position)
                reading_.persist(store_);
            reading_.set_bookmarked(store_.is_bookmarked(reading_.sura(), reading_.aya()));
            // A running recitation follows the reader across verses; a
            // paused or stopped one stays silent — navigating must not
            // start audio the reader did not ask for. Navigating while
            // paused stops the player outright, so the next triangle
            // press starts the highlighted verse fresh instead of
            // resuming the one that was paused.
            if (recitation_ != nullptr)
            {
                const RecitationPlayer::State state = recitation_->state();
                if (state == RecitationPlayer::State::kPlaying ||
                    state == RecitationPlayer::State::kLoading)
                {
                    recitation_->play(reading_.sura(), reading_.aya());
                    prefetch_after(reading_.sura(), reading_.aya());
                }
                else if (state == RecitationPlayer::State::kPaused)
                {
                    recitation_->stop();
                }
            }
        }
        if (result.back)
        {
            leave_reading();
            feedback.play(hui::audio::Cue::back);
        }
        reading_.update(dt);
        if (recitation_ != nullptr)
            recitation_->update(dt);
        break;
    }
    case Screen::kSearch:
    {
        // The recitation keeps running while the reader searches; only
        // opening a result moves the Mushaf.
        if (recitation_ != nullptr)
            recitation_->update(dt);
        // The touchpad always closes the search, typing or not (it is the
        // same key that opened it, so it toggles).
        if (input.is_pressed(Action::touch))
        {
            close_search();
            feedback.play(hui::audio::Cue::back);
            break;
        }
        if (search_typing_)
        {
            // The keyboard has the focus: it types into the field, and the
            // Done key or Circle hands the focus back to it.
            const hui::ui::Event event = search_keyboard_.handle(input, feedback);
            if (event == hui::ui::Event::activated || event == hui::ui::Event::cancelled)
                search_typing_ = false;
        }
        else
        {
            if (input.is_pressed(Action::back))
            {
                close_search();
                feedback.play(hui::audio::Cue::back);
                break;
            }
            const hui::ui::Event event = search_field_.handle(input, feedback);
            if (event == hui::ui::Event::cancelled)
            {
                close_search();
                feedback.play(hui::audio::Cue::back);
                break;
            }
            if (event == hui::ui::Event::activated)
            {
                // A recent-query row carries tag 0 and an empty detail; the
                // kit has already put the query back into the field, and no
                // hit list is guaranteed behind it — only real hits (which
                // always carry a detail line) open a verse, and never past
                // the list the last provider run filled.
                const std::size_t tag = static_cast<std::size_t>(search_field_.picked().tag);
                if (search_field_.has_pick() && !search_field_.picked().detail.empty() &&
                    tag < search_hits_.size())
                {
                    const SearchHit &hit = search_hits_[tag];
                    enter_reading(hit.sura, hit.aya);
                    feedback.play(hui::audio::Cue::open);
                }
                else if (!search_field_.has_pick())
                {
                    // Cross on the field: the keyboard takes the focus and
                    // types into it (the field keeps its caret meanwhile).
                    search_typing_ = true;
                    search_keyboard_.enter();
                }
            }
        }
        search_field_.set_active(!search_typing_);
        search_keyboard_.set_active(search_typing_);
        search_field_.update(dt);
        search_keyboard_.update(dt);
        break;
    }
    }

    // Options on any list screen opens the settings; on the reading screen
    // the reading view itself handled it as a theme switch.
    if (screen_ != Screen::kReading && screen_ != Screen::kSettings && screen_ != Screen::kSearch &&
        input.is_pressed(Action::menu))
    {
        show_settings();
        feedback.play(hui::audio::Cue::open);
    }
}

void App::draw(hui::ui::Canvas &canvas, float time)
{
    hui::gfx::DrawList &list = list_;
    list.clear();

    switch (screen_)
    {
    case Screen::kHome:
    {
        // One display title, risen and faded in over the first moments after
        // launch; `time` is seconds since the frame loop started.
        const float t = std::clamp(time / 0.7f, 0.0f, 1.0f);
        const float ease = 1.0f - std::pow(1.0f - t, 3.0f); // ease-out cubic
        hui::ui::text(list, fonts_->display, "Noble Quran", kSafeMargin,
                      196.0f + (1.0f - ease) * 28.0f, 76.0f, palette_.text.with_alpha(ease));
        home_.draw(canvas);
        break;
    }
    case Screen::kSurahs:
    case Screen::kJuz:
    case Screen::kBookmarks:
    {
        const char *title = screen_ == Screen::kSurahs ? "Surahs"
                            : screen_ == Screen::kJuz  ? "Juz"
                                                       : "Bookmarks";
        hui::ui::text(list, fonts_->semibold, title, kSafeMargin, 160.0f, 44.0f, palette_.text);
        hui::ui::text(list, fonts_->regular,
                      screen_ == Screen::kBookmarks ? "Verses saved with Square while reading"
                                                    : "Cross opens  ·  Circle goes back",
                      kSafeMargin, 200.0f, 21.0f, palette_.text_muted);
        if (screen_ == Screen::kSurahs)
            surahs_.draw(canvas);
        else if (screen_ == Screen::kJuz)
            juz_.draw(canvas);
        else
            bookmarks_.draw(canvas);
        break;
    }
    case Screen::kSettings:
    {
        hui::ui::text(list, fonts_->semibold, "Settings", kSafeMargin, 160.0f, 44.0f,
                      palette_.text);
        hui::ui::text(list, fonts_->regular, "Cross changes  ·  Circle goes back", kSafeMargin,
                      200.0f, 21.0f, palette_.text_muted);
        settings_.draw(canvas);
        break;
    }
    case Screen::kReading:
        reading_.draw(canvas);
        if (recitation_ != nullptr && recitation_->state() != RecitationPlayer::State::kIdle)
        {
            // The badge says what the player is actually doing: fetching a
            // verse, held by the reader, or out of reach after failed fetches.
            const char *state_label = "Fetching";
            switch (recitation_->state())
            {
            case RecitationPlayer::State::kPlaying:
                state_label = "Reciting";
                break;
            case RecitationPlayer::State::kPaused:
                state_label = "Recitation paused";
                break;
            case RecitationPlayer::State::kError:
                state_label = "Recitation unavailable";
                break;
            case RecitationPlayer::State::kIdle:
            case RecitationPlayer::State::kLoading:
                break;
            }
            std::string label = state_label;
            label += "  ·  " + to_text(recitation_->surah()) + ":" + to_text(recitation_->ayah());
            if (recitation_->repeat() == RecitationPlayer::Repeat::kAyah)
                label += "  ·  repeat ayah";
            else if (recitation_->repeat() == RecitationPlayer::Repeat::kSurah)
                label += "  ·  repeat surah";
            hui::ui::text(list_, fonts_->regular, label, kSafeMargin, 1064.0f, 19.0f,
                          palette_.text_muted);
        }
        break;
    case Screen::kSearch:
    {
        hui::ui::text(list, fonts_->semibold, "Search", kSafeMargin, 150.0f, 44.0f, palette_.text);
        hui::ui::text(list, fonts_->regular,
                      search_typing_
                          ? "D-pad moves  ·  Cross types  ·  Square deletes  ·  L2 shift  ·  "
                            "R2 symbols  ·  Done or Circle goes back"
                          : "Chapters  ·  juz  ·  pages  ·  verses  ·  names  ·  text"
                            "        Cross opens a result  ·  Circle goes back",
                      kSafeMargin, 196.0f, 20.0f, palette_.text_muted);
        // The standard search form: the field with its priority-ordered
        // suggestions, and the kit's keyboard while typing.
        search_field_.draw(canvas);
        if (search_typing_)
            search_keyboard_.draw(canvas);
        break;
    }
    }

    // The restart prompt floats over whatever screen is up, drawn last.
    if (restart_dialog_.visible())
        restart_dialog_.draw(canvas);
}

hui::gfx::BackdropSpec App::backdrop(float time) const
{
    hui::gfx::BackdropSpec spec = theme_.backdrop;
    // The Mushaf keeps its own appearance in both themes: a charcoal-navy
    // gradient at night, warm paper by day.
    if (screen_ == Screen::kReading)
    {
        spec.mode = palette_.backdrop;
        spec.colors[0] = palette_.backdrop_top;
        spec.colors[1] = palette_.backdrop_bottom;
    }
    spec.time = time;
    return spec;
}

void App::advance_recitation(int surah, int ayah)
{
    if (recitation_ == nullptr)
        return;
    const SurahInfo *info = db_.surah(surah);
    const int count = info != nullptr ? info->ayah_count : 0;
    if (recitation_->repeat() == RecitationPlayer::Repeat::kAyah)
    {
        recitation_->play(surah, ayah);
        prefetch_after(surah, ayah);
        return;
    }
    int next_s = surah;
    int next_a = ayah + 1;
    if (ayah >= count)
    {
        if (surah >= 114)
        {
            recitation_->stop();
            return;
        }
        next_s = surah + 1;
        next_a = 1;
        if (recitation_->repeat() == RecitationPlayer::Repeat::kSurah)
        {
            next_s = surah;
            next_a = 1;
        }
    }
    recitation_->play(next_s, next_a);
    prefetch_after(next_s, next_a);
    // The Mushaf follows the recitation: the highlight and scroll land on
    // the verse that is now playing, as manual navigation moves them. (The
    // reverse wiring existed — a running recitation follows the reader —
    // but an auto-advance left the glow on the finished verse.)
    reading_.follow(next_s, next_a);
    reading_.set_bookmarked(store_.is_bookmarked(next_s, next_a));
    reading_.persist(store_);
}

void App::prefetch_after(int surah, int ayah)
{
    if (recitation_ == nullptr)
        return;
    const SurahInfo *info = db_.surah(surah);
    const int count = info != nullptr ? info->ayah_count : 0;
    if (ayah < count)
        recitation_->prefetch(surah, ayah + 1);
    else if (surah < 114)
        recitation_->prefetch(surah + 1, 1);
}

} // namespace alquran