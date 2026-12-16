// Al-Quran - The application: screens, navigation and the reader's state.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/app.hpp"
#include "app/pack_fetch.hpp"
#include "app/uthmani_text.hpp"
#include "core/save_file.hpp"
#include "core/version.hpp"
#include "platform/ps5/system.hpp"
#include "ui/glyphs.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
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
// Circle held on the main screen: longer than the triangle hold, because a
// slip of the thumb on the root screen should never end the app.
constexpr float kBackHoldSeconds = 1.2f;

std::string to_text(int value)
{
    return std::to_string(value);
}

// The verse a screen's list points at lives in the item's tag.
int tag_of(const hui::ui::ListItem &item)
{
    return item.tag;
}

// Where the language registry lives: an asset of this repo's langpacks
// release. The dev override file (same idea as the updater's) redirects the
// whole check at a LAN rig for testing.
constexpr const char *kLanguagesUrl =
    "https://github.com/jet2230/ps5-al-quran/releases/download/langpacks-v1/languages.json";
constexpr const char *kDevLanguagesUrlPath = "/app0/update/dev-languages-url.txt";

std::string trim(const std::string &value)
{
    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])))
        --end;
    return value.substr(begin, end - begin);
}

bool file_exists(const std::string &path)
{
    struct stat info
    {
    };
    return stat(path.c_str(), &info) == 0;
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
    // Downloaded language packs live next to the user store: the store
    // survives app updates, which swap /app0 out from under everything else.
    const std::size_t store_slash = store_path.find_last_of('/');
    translations_dir_ = store_slash == std::string::npos
                            ? std::string("/download0/alquran/translations")
                            : store_path.substr(0, store_slash) + "/translations";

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
    // The translation packs in other scripts: one face each, every one of
    // them optional — a build without a file leaves that script blank rather
    // than failing. The packs used to render as question marks, because only
    // Hafs and Inter were bundled and neither carries those scripts
    // (owner report 2026-12-14).
    std::vector<std::string> script_faces;
    for (const char *name : {"NotoSansBengali.ttf", "NotoSansDevanagari.ttf", "NotoSansTamil.ttf",
                             "NotoSansMalayalam.ttf", "NotoSansThai.ttf", "NotoSansEthiopic.ttf",
                             "NotoSansThaana.ttf"})
    {
        const std::string path = std::string("/app0/assets/fonts/") + name;
        if (file_exists(path))
            script_faces.push_back(path);
    }
    uthmani_->add_script_faces(script_faces);
    for (const hui::ui::FontRef *ref :
         {&fonts->regular, &fonts->semibold, &fonts->display, &fonts->mono})
        ref->font->set_complex(uthmani_.get());

    load_settings();
    apply_settings();

    // The saved translation, when its pack is on disk: the swap happens in
    // memory before the first frame, so the Mushaf never shows a mix of two
    // languages. A pack that fails to load leaves the bundled English.
    if (!translation_lang_.empty() && translation_lang_ != "en.sahih")
    {
        const std::string pack = translation_pack_path(translation_lang_ + ".txt");
        std::string pack_error;
        if (db_.load_translation_pack(pack, translation_lang_, &pack_error))
        {
            hui::sys::log("[languages] pack %s loaded (%d verses)", translation_lang_.c_str(),
                          db_.pack_coverage());
            std::fflush(stdout); // evidence line: survives a later hard kill
        }
        else
        {
            hui::sys::log("[languages] pack %s failed to load: %s; keeping English",
                          translation_lang_.c_str(), pack_error.c_str());
            std::fflush(stdout);
            translation_lang_.clear();
            translation_lang_label_ = "English · Saheeh International";
        }
    }
    // The CJK face follows the saved translation, before the first frame.
    sync_cjk_face();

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
    const Reciter *reciter = find_reciter(reciter_id_);
    if (reciter == nullptr)
        reciter = &default_reciter();
    std::string recite_error;
    if (!recitation_->init(
            cache_dir, *reciter, [this](int surah, int ayah) { advance_recitation(surah, ayah); },
            &recite_error))
    {
        hui::sys::log("[alquran] recitation disabled: %s", recite_error.c_str());
        recitation_.reset();
    }
    else if (mixer != nullptr)
    {
        recitation_->attach(*mixer);
    }
    load_sync_pack(reciter->id);

    style_list(home_, 92.0f, 30.0f);
    style_list(surahs_, 84.0f, 27.0f);
    style_list(juz_, 80.0f, 27.0f);
    style_list(bookmarks_, 84.0f, 27.0f);
    style_list(settings_, 84.0f, 27.0f);
    style_list(reciters_, 84.0f, 27.0f);
    style_list(languages_, 72.0f, 23.0f);
    style_list(quick_list_, 72.0f, 23.0f);
    surahs_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    juz_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    bookmarks_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    settings_.set_bounds({kSafeMargin, 260.0f, 820.0f, 560.0f});
    reciters_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    languages_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    home_.set_bounds({kSafeMargin, 320.0f, 820.0f, 620.0f});

    // The quick-settings sheet: a right-edge drawer over the Mushaf. Its
    // content is the quick list; the sheet itself only wants the back
    // button, so every other input is forwarded to the list (see update()).
    // The content rect is the panel's resting place, so the bounds are set
    // once here and stay valid through the slide.
    quick_sheet_.style.theme = theme_;
    quick_sheet_.style.edge = hui::ui::SheetEdge::right;
    quick_sheet_.style.size = 620.0f;
    quick_sheet_.style.sounds.rumble = 0.0f;
    quick_sheet_.set_title("Quick settings");
    quick_sheet_.content = [this](hui::ui::Canvas &canvas, const hui::gfx::Rect &area, float)
    {
        quick_list_.draw(canvas);
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Confirm"},
            {hui::ui::Button::circle, "Close"},
        };
        draw_button_hints(canvas, area, kHints, 2);
    };
    quick_list_.set_bounds(quick_sheet_.content_rect());

    // The two picker sheets: the same right-edge drawer as the quick menu,
    // opened from its Reciter/Language rows (or R3 on the Mushaf). Their
    // lists rest in the sheet's content rect while a sheet is open and are
    // re-bounded to the full screen for the Settings route (see
    // show_reciters/show_languages).
    for (hui::ui::Sheet *sheet : {&reciter_sheet_, &lang_sheet_})
    {
        sheet->style.theme = theme_;
        sheet->style.edge = hui::ui::SheetEdge::right;
        sheet->style.size = 620.0f;
        sheet->style.sounds.rumble = 0.0f;
    }
    reciter_sheet_.set_title("Reciters");
    reciter_sheet_.content = [this](hui::ui::Canvas &canvas, const hui::gfx::Rect &area, float)
    {
        reciters_.draw(canvas);
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Select"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, area, kHints, 2);
    };
    lang_sheet_.set_title("Translation language");
    lang_sheet_.content = [this](hui::ui::Canvas &canvas, const hui::gfx::Rect &area, float)
    {
        languages_.draw(canvas);
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Select"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, area, kHints, 2);
    };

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
    reading_settings_.reduced_motion = store_.get_setting("reduced_motion", "0") != "0";
    reciter_id_ = store_.get_setting("reciter", "yasser");
    translation_lang_ = store_.get_setting("translation_lang", "");
    translation_lang_label_ = store_.get_setting("translation_lang_label", "");
    if (translation_lang_label_.empty())
    {
        if (translation_lang_.empty() || translation_lang_ == "en.sahih")
            translation_lang_label_ = "English · Saheeh International";
        else
            translation_lang_label_ = translation_lang_;
    }
}

void App::persist_settings()
{
    store_.set_setting("theme_dark", reading_settings_.dark ? "1" : "0");
    store_.set_setting("show_translation", reading_settings_.show_translation ? "1" : "0");
    store_.set_setting("arabic_size", std::to_string(reading_settings_.arabic_size));
    store_.set_setting("translation_size", std::to_string(reading_settings_.translation_size));
    store_.set_setting("reduced_motion", reading_settings_.reduced_motion ? "1" : "0");
    store_.set_setting("reciter", reciter_id_);
    store_.set_setting("translation_lang", translation_lang_);
    store_.set_setting("translation_lang_label", translation_lang_label_);
}

void App::apply_settings()
{
    palette_ = reading_settings_.dark ? dark_reading_palette() : light_reading_palette();
    theme_ = pick_theme(reading_settings_.dark);
    reading_.set_palette(palette_);
    reading_.set_settings(reading_settings_);
    reading_.set_reciter_label(current_reciter_label());
    for (hui::ui::ListView *list :
         {&home_, &surahs_, &juz_, &bookmarks_, &settings_, &reciters_, &languages_, &quick_list_})
        list->style.theme = theme_;
    quick_sheet_.style.theme = theme_;
    reciter_sheet_.style.theme = theme_;
    lang_sheet_.style.theme = theme_;
    search_field_.style.theme = theme_;
    search_keyboard_.style.theme = theme_;
    restart_dialog_.style.theme = theme_;
    quick_sheet_.style.theme = theme_;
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
    rebuild_quick();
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
    rebuild_quick();
}

void App::toggle_reduced_motion()
{
    reading_settings_.reduced_motion = !reading_settings_.reduced_motion;
    persist_settings();
    apply_settings();
    rebuild_quick();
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
    // Open at the reader's place, not row zero: the list reveals the surah
    // the saved position sits in (owner request — having to scroll down to
    // find it was the complaint). Rows run 1..114 in order.
    surahs_.set_focus(std::clamp(store_.last_sura() - 1, 0, 113));
    surahs_.enter();
}

void App::show_juz()
{
    return_screen_ = screen_;
    screen_ = Screen::kJuz;
    juz_.set_active(true);
    // Open at the reader's juz: the row the saved position sits in (rows
    // run 1..30 in order).
    int juz = 1;
    const AyahInfo *last = db_.ayah(store_.last_sura(), store_.last_aya());
    if (last != nullptr)
        juz = last->juz;
    juz_.set_focus(std::clamp(juz - 1, 0, 29));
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

// The two picker screens open from Settings and from the quick menu; they
// remember which (picker_return_) so Circle — and a pick that lands — go
// back there. The recitation keeps playing behind either one.
void App::show_reciters()
{
    picker_return_ = screen_;
    screen_ = Screen::kReciters;
    rebuild_reciters();
    // The screen route re-gives the list its full-screen bounds: a sheet
    // opened before this one had rested it in the sheet's content rect.
    reciters_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    reciters_.set_active(true);
    reciters_.set_focus(selected_reciter_index());
    reciters_.enter();
}

// Circle on a picker: back to wherever it was opened from. Settings is
// re-entered with return_screen_ preserved — that slot belongs to the
// reading screen, and a picker detour must not steal it (a stolen slot
// would dump the reader on a picker the next time they left the Mushaf).
void App::leave_picker(hui::ui::Feedback &feedback)
{
    if (picker_return_ == Screen::kReading)
        screen_ = Screen::kReading;
    else
    {
        const Screen back = return_screen_;
        show_settings();
        return_screen_ = back;
    }
    feedback.play(hui::audio::Cue::back);
}

void App::show_languages()
{
    picker_return_ = screen_;
    screen_ = Screen::kLanguages;
    // The registry itself downloads on demand: first open pulls it, a
    // failed pull is not retried until the reader asks (the retry row).
    if (lang_entries_.empty() && lang_job_ == LangJob::kNone && !lang_worker_.joinable() &&
        !lang_registry_failed_)
        start_lang_fetch();
    rebuild_languages();
    // The screen route re-gives the list its full-screen bounds, and opens
    // on the selected language rather than row zero.
    languages_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    languages_.set_active(true);
    languages_.set_focus(selected_lang_index());
    languages_.enter();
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
    // The jump follows the reader like verse navigation does: a running
    // recitation restarts on the selected verse (play()'s new generation
    // drops the old stream), a paused one stops outright so the next
    // Triangle press starts the selected verse fresh, and an idle one stays
    // silent. Without this, opening a search result (or any list jump)
    // while audio played left the OLD verse reciting behind the Mushaf
    // (observed 2026-12-14).
    if (recitation_ != nullptr)
    {
        const RecitationPlayer::State state = recitation_->state();
        if (state == RecitationPlayer::State::kPlaying ||
            state == RecitationPlayer::State::kLoading)
        {
            recitation_->play(sura, aya);
        }
        else if (state == RecitationPlayer::State::kPaused)
        {
            recitation_->stop();
        }
    }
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
    rebuild_quick();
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
    // Quit exits the app — it opens nothing, so unlike every row above it
    // carries no chevron (the kit's chevron means "this opens something";
    // the original Settings Quit row was deliberately chevron-free too).
    items.push_back({"Quit", "Exit Noble Quran", "", "", {}, false, false, false, 5});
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
    items.push_back(row("Translation", "The translation beneath each verse",
                        reading_settings_.show_translation ? "On" : "Off", 1));
    items.push_back(row("Translation language", "Choose one; its pack downloads on selection",
                        translation_lang_label_, 2));
    items.push_back(row("Reciter", "Who recites the verses", current_reciter_label(), 3));
    items.push_back(row("Arabic text", "The size of the Quran itself",
                        arabic_size_label(reading_settings_.arabic_size), 4));
    items.push_back(row("Translation text", "The size of the translation",
                        translation_size_label(reading_settings_.translation_size), 5));
    items.push_back(row("About",
                        "by Zahir Ali  ·  jet2230@gmail.com  ·  text: Tanzil "
                        "(tanzil.net/trans)  ·  audio: everyayah.com",
                        about_version_, 6));
    items.push_back(row("Software update", "New versions from the project's GitHub releases",
                        updater_.status_text(), 7));
    settings_.set_items(items);
}

// The quick menu's rows: the reading screen's live choices, each showing
// its current value. Every row changes in place — the Reciter and Language
// rows are the exception: they jump to their picker screens. The values are
// rebuilt after each change, and the menu never has to be reopened to see
// its effect.
void App::rebuild_quick()
{
    std::vector<hui::ui::ListItem> items;
    auto row = [](const char *title, const std::string &subtitle, const std::string &value, int tag)
    {
        hui::ui::ListItem item;
        item.title = title;
        item.subtitle = subtitle;
        item.value = value;
        item.tag = tag;
        return item;
    };
    items.push_back(row("Arabic text", "The size of the Quran itself",
                        arabic_size_label(reading_settings_.arabic_size), 0));
    items.push_back(row("Translation text", "The size of the translation",
                        translation_size_label(reading_settings_.translation_size), 1));
    items.push_back(row("Translation", "The translation beneath each verse",
                        reading_settings_.show_translation ? "On" : "Off", 2));
    items.push_back(row("Theme", "The appearance of every screen",
                        reading_settings_.dark ? "Dark" : "Light", 3));
    hui::ui::ListItem repeat =
        row("Repeat", "Where the recitation goes when a verse ends", "Off", 4);
    if (recitation_ != nullptr)
    {
        switch (recitation_->repeat())
        {
        case RecitationPlayer::Repeat::kAyah:
            repeat.value = "Ayah";
            break;
        case RecitationPlayer::Repeat::kSurah:
            repeat.value = "Surah";
            break;
        case RecitationPlayer::Repeat::kNone:
            break;
        }
    }
    repeat.disabled = recitation_ == nullptr;
    items.push_back(std::move(repeat));
    items.push_back(row("Reduced motion", "Instant scrolling instead of gliding",
                        reading_settings_.reduced_motion ? "On" : "Off", 5));
    items.push_back(row("Reciter", "Who recites the verses", current_reciter_label(), 6));
    items.push_back(
        row("Language", "Translation shown beneath the Arabic", translation_lang_label_, 7));
    // The button hints are a drawn footer strip in the sheet's content (see
    // open_quick_menu's neighbour above), not a list row: they carry the
    // coloured DualSense glyphs, which a ListItem cannot.
    quick_list_.set_items(items);
}

void App::open_quick_menu(hui::ui::Feedback &feedback)
{
    // Re-opening the menu cancels a picker the closing animation had queued.
    pending_picker_ = PendingPicker::kNone;
    rebuild_quick();
    quick_list_.set_focus(0);
    quick_sheet_.open(feedback);
}

void App::close_quick_menu(hui::ui::Feedback &feedback)
{
    quick_sheet_.close(feedback);
}

// One Cross on a focused row: the change happens now — the row mutates the
// settings, persists them and re-applies, and the Mushaf behind the sheet
// re-lays itself out on its next draw. The recitation runs on its own
// threads, so nothing here ever stops the audio.
void App::apply_quick_row(hui::ui::Event event, hui::ui::Feedback &feedback)
{
    if (event != hui::ui::Event::activated)
        return;
    switch (tag_of(quick_list_.item(quick_list_.focus())))
    {
    case 0:
        cycle_arabic_size();
        feedback.play(hui::audio::Cue::slider);
        break;
    case 1:
        cycle_translation_size();
        feedback.play(hui::audio::Cue::slider);
        break;
    case 2:
        reading_settings_.show_translation = !reading_settings_.show_translation;
        persist_settings();
        apply_settings();
        rebuild_settings();
        rebuild_quick();
        feedback.play(hui::audio::Cue::toggle);
        break;
    case 3:
        toggle_theme();
        feedback.play(hui::audio::Cue::toggle);
        break;
    case 4:
        if (recitation_ != nullptr)
        {
            recitation_->cycle_repeat();
            rebuild_quick();
        }
        feedback.play(hui::audio::Cue::toggle);
        break;
    case 5:
        toggle_reduced_motion();
        feedback.play(hui::audio::Cue::toggle);
        break;
    case 6:
        // The picker opens as a side sheet once the quick menu has slid
        // out; the queue is consumed by the reading screen's input branch.
        close_quick_menu(feedback);
        pending_picker_ = PendingPicker::kReciters;
        feedback.play(hui::audio::Cue::open);
        break;
    case 7:
        close_quick_menu(feedback);
        pending_picker_ = PendingPicker::kLanguages;
        feedback.play(hui::audio::Cue::open);
        break;
    default:
        feedback.play(hui::audio::Cue::error);
        break;
    }
}

// The coloured button-hint strip at the foot of a sheet (or the home
// screen): the kit tints each button face in its DualSense colour
// (GlyphStyle::tinted_faces), so the row reads as the controller it
// describes instead of spelling button names out.
void App::draw_button_hints(hui::ui::Canvas &canvas, const hui::gfx::Rect &area,
                            const hui::ui::Hint *hints, int count, float hold_progress)
{
    hui::ui::HintLayout layout;
    layout.size = 26.0f;
    layout.text_size = 17.0f;
    layout.cy = area.y + area.h - 34.0f;
    const hui::ui::GlyphStyle glyphs =
        palette_.dark ? hui::ui::GlyphStyle::dark() : hui::ui::GlyphStyle::light();
    const float total = hui::ui::measure_hints(*fonts_, hints, count, layout);
    const float x = area.x + (area.w - total) * 0.5f;
    hui::ui::draw_hints(canvas.list, *fonts_, glyphs, hints, count, x, false, layout);
    if (hold_progress >= 0.0f && count > 0 && hints[0].button == hui::ui::Button::circle)
    {
        // The hold ring: a sector that fills as the hold accumulates, and is
        // full when the action fires. The kit's arc grows counter-clockwise
        // on screen for a positive sweep, so the sector's end is pinned at 12
        // o'clock (π/2) while its start sweeps back — the fill then reads the
        // conventional clockwise way, anchored at the top.
        constexpr float kTwoPi = 6.2831853f;
        constexpr float kHalfPi = 1.5707963f;
        const float progress = std::clamp(hold_progress, 0.0f, 1.0f);
        const float cx = x + hui::ui::button_width(hints[0].button, layout.size) * 0.5f;
        // The kit's circle tint (glyphs.cpp kCircle), so the ring reads as
        // part of the button it fills around.
        canvas.list.arc(cx, layout.cy, layout.size * 0.5f + 8.0f, 3.5f, kHalfPi - kTwoPi * progress,
                        kTwoPi * progress, hui::gfx::Color::rgb(0xff6b7d));
    }
}

int App::selected_reciter_index() const
{
    for (std::size_t i = 0; i < reciters().size(); ++i)
        if (std::string(reciters()[i].id) == reciter_id_)
            return static_cast<int>(i);
    return 0;
}

int App::selected_lang_index() const
{
    for (std::size_t i = 0; i < lang_entries_.size(); ++i)
        if (lang_entries_[i].id == translation_lang_)
            return static_cast<int>(i);
    return 0;
}

// The picker sheets: the quick menu's Reciter/Language rows (or R3 on the
// Mushaf) open the list in the same right-edge drawer, focused on the
// current choice; Circle closes the sheet back to the Quran. The recitation
// keeps playing behind the sheet, as it does behind the quick menu.
void App::open_reciter_sheet(hui::ui::Feedback &feedback)
{
    rebuild_reciters();
    // The list rests in the sheet's content rect while the sheet is open;
    // the Settings route re-gives it the full-screen bounds.
    reciters_.set_bounds(reciter_sheet_.content_rect());
    reciters_.set_active(true);
    reciters_.set_focus(selected_reciter_index());
    reciters_.enter();
    reciter_sheet_.open(feedback);
}

void App::close_reciter_sheet(hui::ui::Feedback &feedback)
{
    reciter_sheet_.close(feedback);
    reciters_.set_active(false);
}

void App::open_lang_sheet(hui::ui::Feedback &feedback)
{
    // The registry rule from the screen route: the first open pulls it, a
    // failed pull is not retried until the reader asks (the retry row).
    if (lang_entries_.empty() && lang_job_ == LangJob::kNone && !lang_worker_.joinable() &&
        !lang_registry_failed_)
        start_lang_fetch();
    rebuild_languages();
    languages_.set_bounds(lang_sheet_.content_rect());
    languages_.set_active(true);
    languages_.set_focus(selected_lang_index());
    languages_.enter();
    lang_sheet_.open(feedback);
}

void App::close_lang_sheet(hui::ui::Feedback &feedback)
{
    lang_sheet_.close(feedback);
    languages_.set_active(false);
}

// ---- reciters & translation languages ----

std::string App::current_reciter_label() const
{
    const Reciter *rec = find_reciter(reciter_id_);
    return rec != nullptr ? rec->label : default_reciter().label;
}

std::string App::translation_pack_path(const std::string &file) const
{
    return translations_dir_ + "/" + file;
}

void App::rebuild_reciters()
{
    std::vector<hui::ui::ListItem> items;
    for (std::size_t i = 0; i < reciters().size(); ++i)
    {
        const Reciter &rec = reciters()[i];
        hui::ui::ListItem item;
        item.title = rec.label;
        item.subtitle = "Streaming recitation";
        item.value = rec.id == reciter_id_ ? "Selected" : std::string();
        item.tag = static_cast<int>(i);
        items.push_back(std::move(item));
    }
    reciters_.set_items(items);
}

// The row's value says what the reader would pay to select this entry:
// nothing for the bundled English or an installed pack, a download for the
// rest — with the running percent while one is in flight.
std::string App::lang_value_for(const LangEntry &entry) const
{
    if (translation_lang_ == entry.id)
        return "Selected";
    if (entry.bundled)
        return "Bundled";
    // The failure state outranks file_exists: a pack that downloaded but
    // failed to load must not read as a healthy "Downloaded" — the user
    // needs the Cross-retry offer (observed 2026-12-14: a load failure was
    // invisible behind the Downloaded badge).
    if (lang_job_failed_for_ == entry.id)
        return "Failed · Cross retries";
    if (file_exists(translation_pack_path(entry.file)))
        return "Downloaded";
    if (lang_job_ == LangJob::kDownloading && lang_job_entry_ == entry.id)
    {
        const long long total = lang_job_total_.load(std::memory_order_relaxed);
        const long long got = lang_job_got_.load(std::memory_order_relaxed);
        if (total > 0)
            return "Downloading " + std::to_string(got * 100 / total) + "%";
        return "Downloading";
    }
    if (entry.size > 0)
    {
        char megabytes[24];
        std::snprintf(megabytes, sizeof(megabytes), "%.1f MB",
                      static_cast<double>(entry.size) / 1000000.0);
        return megabytes;
    }
    return {};
}

void App::rebuild_languages()
{
    std::vector<hui::ui::ListItem> items;
    if (lang_entries_.empty())
    {
        hui::ui::ListItem status;
        if (lang_job_ == LangJob::kFetching)
        {
            status.header = true; // the focus skips it: there is nothing to pick yet
            status.title = "Loading the language list…";
        }
        else if (lang_registry_failed_)
        {
            status.title = "Language list unavailable";
            status.subtitle = lang_job_error_;
            status.value = "Cross retries";
            status.tag = -1;
        }
        else
        {
            status.header = true;
            status.title = "No languages loaded";
        }
        items.push_back(status);
        languages_.set_items(items);
        return;
    }
    for (std::size_t i = 0; i < lang_entries_.size(); ++i)
    {
        const LangEntry &entry = lang_entries_[i];
        hui::ui::ListItem item;
        item.title = entry.name;
        item.subtitle = entry.lang;
        item.value = lang_value_for(entry);
        item.tag = static_cast<int>(i);
        items.push_back(std::move(item));
    }
    languages_.set_items(items);
}

// Selecting a reciter: the cache moves to the new reciter's subdirectory
// and the choice persists. A running recitation keeps the reader's place —
// it restarts on the highlighted verse with the new reciter (set_reciter
// stops the old stream itself), while a stopped or paused player stays
// stopped (owner request 2026-12-14: "if the audio was playing then start
// the audio for the new reciter, otherwise leave it not playing").
void App::load_sync_pack(const std::string &reciter_id)
{
    // The pack ships in the bundle under assets/sync/, keyed by the reciter's
    // slug. A reciter without one simply keeps the reader on its estimate;
    // nothing about the highlight depends on the pack being there.
    const std::string path = std::string("/app0/assets/sync/") + reciter_id + ".txt";
    std::string text;
    if (!hui::save::read_file(path, &text, 8u * 1024u * 1024u))
    {
        sync_pack_.reset();
        return;
    }
    auto pack = std::make_unique<SyncPack>();
    std::string error;
    if (!pack->load(text, &error))
    {
        hui::sys::log("[sync] pack %s rejected: %s", path.c_str(), error.c_str());
        sync_pack_.reset();
        return;
    }
    hui::sys::log("[sync] pack %s rev %d, %zu verses", pack->reciter.c_str(), pack->revision,
                  pack->verses.size());
    sync_pack_ = std::move(pack);
}

void App::select_reciter(std::size_t index)
{
    const std::vector<Reciter> &list = reciters();
    if (index >= list.size())
        return;
    const Reciter &rec = list[index];
    if (rec.id == reciter_id_)
        return;
    const bool was_playing =
        recitation_ != nullptr && (recitation_->state() == RecitationPlayer::State::kPlaying ||
                                   recitation_->state() == RecitationPlayer::State::kLoading);
    std::string error;
    if (recitation_ != nullptr && !recitation_->set_reciter(rec, &error))
    {
        hui::sys::log("[recitation] switch to %s failed: %s", rec.id, error.c_str());
        return;
    }
    reciter_id_ = rec.id;
    load_sync_pack(rec.id);
    persist_settings();
    reading_.set_reciter_label(rec.label);
    rebuild_reciters();
    rebuild_settings();
    rebuild_quick();
    hui::sys::log("[alquran] reciter -> %s", reciter_id_.c_str());
    if (was_playing)
    {
        recitation_->play(reading_.sura(), reading_.aya());
        prefetch_after(reading_.sura(), reading_.aya());
    }
}

// The CJK face tracks the active translation: the zh, ja and ko packs share
// code points whose glyph forms are region-specific, so only the selected
// language's face is loaded into the provider — switching resets its caches,
// because glyph indices only mean something per face list.
void App::sync_cjk_face()
{
    std::string face;
    if (translation_lang_.rfind("zh", 0) == 0)
        face = "/app0/assets/fonts/NotoSansCJKsc.ttf";
    else if (translation_lang_.rfind("ja", 0) == 0)
        face = "/app0/assets/fonts/NotoSansCJKjp.ttf";
    else if (translation_lang_.rfind("ko", 0) == 0)
        face = "/app0/assets/fonts/NotoSansCJKkr.ttf";
    if (!face.empty() && !file_exists(face))
        face.clear();
    uthmani_->set_cjk_face(face);
}

// Selecting a language: the bundled English swaps in memory with no
// download; an installed pack loads from disk; anything else starts the
// verified download (the worker's outcome lands in poll_lang_job).
void App::select_language(std::size_t index)
{
    if (index >= lang_entries_.size())
        return;
    const LangEntry &entry = lang_entries_[index];
    if (translation_lang_ == entry.id)
        return;
    if (entry.bundled)
    {
        db_.clear_translation_pack();
        translation_lang_ = entry.id;
        translation_lang_label_ = entry.lang + " · " + entry.name;
        persist_settings();
        sync_cjk_face();
        rebuild_languages();
        rebuild_settings();
        rebuild_quick();
        hui::sys::log("[languages] %s selected (bundled)", entry.id.c_str());
        std::fflush(stdout);
        return;
    }
    const std::string path = translation_pack_path(entry.file);
    if (file_exists(path))
    {
        std::string error;
        if (db_.load_translation_pack(path, entry.id, &error))
        {
            translation_lang_ = entry.id;
            translation_lang_label_ = entry.lang + " · " + entry.name;
            persist_settings();
            sync_cjk_face();
            hui::sys::log("[languages] %s selected (%d verses)", entry.id.c_str(),
                          db_.pack_coverage());
            std::fflush(stdout);
        }
        else
        {
            hui::sys::log("[languages] pack %s failed to load: %s", entry.id.c_str(),
                          error.c_str());
            std::fflush(stdout);
            lang_job_failed_for_ = entry.id;
        }
        rebuild_languages();
        return;
    }
    if (lang_job_ != LangJob::kNone || lang_worker_.joinable())
        return; // one transfer at a time; the running row shows its progress
    start_lang_download(entry);
}

// The registry fetch: one worker, one URL (dev override first), parsed on
// the worker so a malformed registry never touches the frame thread.
void App::start_lang_fetch()
{
    if (lang_job_ != LangJob::kNone || lang_worker_.joinable())
        return;
    lang_job_entry_.clear();
    lang_job_error_.clear();
    lang_job_ = LangJob::kFetching;
    lang_worker_ = std::thread(
        [this]
        {
            std::string url = kLanguagesUrl;
            std::string dev;
            if (hui::save::read_file(kDevLanguagesUrlPath, &dev, 4096))
            {
                dev = trim(dev);
                if (!dev.empty())
                {
                    url = dev;
                    hui::sys::log("[languages] dev override: %s", url.c_str());
                }
            }
            std::string body;
            std::string error;
            if (fetch::fetch_string(url, &body, &error))
            {
                std::vector<LangEntry> entries;
                if (parse_language_registry(body, &entries, &error))
                {
                    pending_registry_ = std::move(entries);
                    lang_job_ = LangJob::kRegistryReady;
                    return;
                }
                lang_job_error_ = "registry: " + error;
            }
            else
                lang_job_error_ = error;
            lang_job_ = LangJob::kFailed;
        });
}

// The pack download: to a .part name, verified against the registry's
// sha256, renamed into place only when the digest matches. An unverifiable
// file never installs — the same rule the update manager enforces on the
// store zip.
void App::start_lang_download(const LangEntry &entry)
{
    if (lang_job_ != LangJob::kNone || lang_worker_.joinable())
        return;
    if (!hui::save::ensure_directory(translations_dir_))
    {
        hui::sys::log("[languages] cannot create %s", translations_dir_.c_str());
        return;
    }
    lang_job_entry_ = entry.id;
    lang_job_error_.clear();
    lang_job_failed_for_.clear();
    lang_job_got_ = 0;
    lang_job_total_ = entry.size;
    lang_job_beat_us_ = 0;
    lang_job_ = LangJob::kDownloading;
    const std::string dest = translation_pack_path(entry.file);
    const std::string tmp = dest + ".part";
    // Phase boundaries of a multi-phase operation get flushed lines: the whole
    // buffer can die mid-operation on a hard kill, and the last flushed line
    // must name the phase that died.
    hui::sys::log("[languages] downloading %s (%lld B) -> %s", entry.id.c_str(), entry.size,
                  tmp.c_str());
    std::fflush(stdout);
    lang_worker_ = std::thread(
        [this, entry, dest, tmp]
        {
            std::string error;
            const bool fetched = fetch::fetch_file(entry.url, tmp, &lang_job_got_, &error);
            if (fetched)
            {
                hui::sys::log("[languages] fetch %s done: %lld bytes", entry.id.c_str(),
                              lang_job_got_.load(std::memory_order_relaxed));
                std::fflush(stdout);
                std::string digest;
                if (fetch::sha256_file(tmp, &digest, &error))
                {
                    if (digest == entry.sha256)
                    {
                        if (std::rename(tmp.c_str(), dest.c_str()) == 0)
                        {
                            hui::sys::log("[languages] %s renamed into place", entry.id.c_str());
                            std::fflush(stdout);
                            lang_job_ = LangJob::kApplied;
                            return;
                        }
                        error =
                            "cannot move the pack into place (errno " + std::to_string(errno) + ")";
                    }
                    else
                        error = "sha256 mismatch";
                }
                std::remove(tmp.c_str());
            }
            lang_job_error_ = error;
            lang_job_ = LangJob::kFailed;
        });
}

// The frame thread's side of the language worker: in-flight jobs refresh
// the downloading row's percent; finished jobs are reaped and their payloads
// applied here, because a pack load swaps the strings the Mushaf and search
// read and must never race them.
void App::poll_lang_job()
{
    const LangJob job = lang_job_.load(std::memory_order_acquire);
    if (job == LangJob::kNone)
        return;
    if (job == LangJob::kFetching || job == LangJob::kDownloading)
    {
        if (job == LangJob::kDownloading)
        {
            // Heartbeat: a stalled download must never be silent — curl's
            // timeout does not fire inside a stalled write callback, so one
            // line per ~10 s shows liveness even while the row is off-screen.
            const std::int64_t now_us = hui::sys::monotonic_us();
            if (now_us - lang_job_beat_us_ > 10000000)
            {
                lang_job_beat_us_ = now_us;
                hui::sys::log("[languages] still downloading %s: %lld of %lld bytes",
                              lang_job_entry_.c_str(),
                              lang_job_got_.load(std::memory_order_relaxed),
                              lang_job_total_.load(std::memory_order_relaxed));
                std::fflush(stdout);
            }
        }
        if (job == LangJob::kDownloading && screen_ == Screen::kLanguages)
        {
            for (std::size_t i = 0; i < lang_entries_.size(); ++i)
            {
                if (lang_entries_[i].id == lang_job_entry_)
                {
                    languages_.item(static_cast<int>(i)).value = lang_value_for(lang_entries_[i]);
                    break;
                }
            }
        }
        return;
    }
    if (lang_worker_.joinable())
        lang_worker_.join();
    if (job == LangJob::kRegistryReady)
    {
        lang_entries_ = std::move(pending_registry_);
        pending_registry_.clear();
        lang_registry_failed_ = false;
        lang_job_ = LangJob::kNone;
        hui::sys::log("[languages] registry loaded: %zu translations", lang_entries_.size());
        std::fflush(stdout);
        rebuild_languages();
        rebuild_settings();
        rebuild_quick();
    }
    else if (job == LangJob::kApplied)
    {
        std::string file = lang_job_entry_ + ".txt";
        for (const LangEntry &entry : lang_entries_)
            if (entry.id == lang_job_entry_)
            {
                file = entry.file;
                break;
            }
        std::string error;
        if (db_.load_translation_pack(translation_pack_path(file), lang_job_entry_, &error))
        {
            translation_lang_ = lang_job_entry_;
            for (const LangEntry &entry : lang_entries_)
                if (entry.id == lang_job_entry_)
                {
                    translation_lang_label_ = entry.lang + " · " + entry.name;
                    break;
                }
            persist_settings();
            sync_cjk_face();
            hui::sys::log("[languages] %s applied (%d of 6236 verses)", lang_job_entry_.c_str(),
                          db_.pack_coverage());
            std::fflush(stdout);
        }
        else
        {
            hui::sys::log("[languages] pack %s failed to load: %s", lang_job_entry_.c_str(),
                          error.c_str());
            std::fflush(stdout);
            lang_job_failed_for_ = lang_job_entry_;
        }
        lang_job_ = LangJob::kNone;
        rebuild_languages();
        rebuild_settings();
        rebuild_quick();
    }
    else // kFailed
    {
        hui::sys::log("[languages] %s failed: %s",
                      lang_job_entry_.empty() ? "registry fetch" : lang_job_entry_.c_str(),
                      lang_job_error_.c_str());
        std::fflush(stdout);
        if (lang_job_entry_.empty())
            lang_registry_failed_ = true;
        else
            lang_job_failed_for_ = lang_job_entry_;
        lang_job_ = LangJob::kNone;
        rebuild_languages();
    }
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

    // The quick sheet keeps animating while a screen change carries it out
    // from under it (the Reciter and Language rows jump straight to their
    // pickers), and the language worker's outcomes land here: a pack load
    // swaps the strings the Mushaf and search read, so it happens on this
    // thread only.
    if (quick_sheet_.visible())
        quick_sheet_.update(dt);
    if (reciter_sheet_.visible())
        reciter_sheet_.update(dt);
    if (lang_sheet_.visible())
        lang_sheet_.update(dt);
    poll_lang_job();

    switch (screen_)
    {
    case Screen::kHome:
    {
        // Circle on the root screen: held for kBackHoldSeconds it quits the
        // app — the quick way out; the Quit row is the deliberate one. A tap
        // does nothing (the legend under the list says what the hold does).
        if (input.is_pressed(Action::back))
            back_hold_ = 0.0f;
        if (input.is_held(Action::back))
        {
            back_hold_ += dt;
            if (back_hold_ >= kBackHoldSeconds)
                hui::sys::quit(); // [[noreturn]]
        }
        else
        {
            back_hold_ = 0.0f;
        }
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
        // The O button no longer quits with a tap; a held Circle quits (see
        // above), and the Quit row is the deliberate route.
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
            if (settings_.item(i).tag == 7)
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
                show_languages();
                feedback.play(hui::audio::Cue::open);
                break;
            case 3:
                show_reciters();
                feedback.play(hui::audio::Cue::open);
                break;
            case 4:
                cycle_arabic_size();
                feedback.play(hui::audio::Cue::slider);
                break;
            case 5:
                cycle_translation_size();
                feedback.play(hui::audio::Cue::slider);
                break;
            case 7:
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
    case Screen::kReciters:
    {
        const hui::ui::Event event = reciters_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            const int index = tag_of(reciters_.item(reciters_.focus()));
            const std::string before = reciter_id_;
            select_reciter(static_cast<std::size_t>(index >= 0 ? index : 0));
            const bool changed = reciter_id_ != before;
            feedback.play(changed ? hui::audio::Cue::open : hui::audio::Cue::toggle);
            // A pick that landed goes straight back to the Mushaf when the
            // quick menu sent us here; from Settings the list stays so the
            // "Selected" mark is visible.
            if (changed && picker_return_ == Screen::kReading)
                screen_ = Screen::kReading;
        }
        else if (event == hui::ui::Event::cancelled)
            leave_picker(feedback);
        reciters_.update(dt);
        // The recitation keeps playing behind the picker — and keeps
        // advancing across verses, which only RecitationPlayer::update
        // fires.
        if (recitation_ != nullptr)
            recitation_->update(dt);
        break;
    }
    case Screen::kLanguages:
    {
        const hui::ui::Event event = languages_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            const int tag = tag_of(languages_.item(languages_.focus()));
            if (tag < 0)
            {
                // The list-failed row: try the registry again.
                lang_registry_failed_ = false;
                start_lang_fetch();
                feedback.play(hui::audio::Cue::open);
            }
            else
            {
                const std::string before = translation_lang_;
                select_language(static_cast<std::size_t>(tag));
                feedback.play(hui::audio::Cue::open);
                // A language that applies at once (the bundled English, or
                // a pack already on disk) hands the reader straight back to
                // the Mushaf; a running download stays on the list so its
                // progress row keeps moving.
                if (translation_lang_ != before && picker_return_ == Screen::kReading)
                    screen_ = Screen::kReading;
            }
        }
        else if (event == hui::ui::Event::cancelled)
            leave_picker(feedback);
        languages_.update(dt);
        if (recitation_ != nullptr)
            recitation_->update(dt);
        break;
    }
    case Screen::kReading:
    {
        // The quick menu (Options) floats over the Mushaf and takes every
        // input while it is open; the recitation keeps playing behind it —
        // its threads never stop for the sheet.
        if (quick_sheet_.is_open())
        {
            if (input.is_pressed(Action::menu))
                close_quick_menu(feedback);
            else if (quick_sheet_.handle(input, feedback) == hui::ui::Event::none)
                apply_quick_row(quick_list_.handle(input, feedback), feedback);
            quick_list_.update(dt);
            if (recitation_ != nullptr)
                recitation_->update(dt);
            break;
        }
        // A picker queued by the quick menu opens once the menu has finished
        // sliding out, so the two drawers never overlap.
        if (pending_picker_ != PendingPicker::kNone && !quick_sheet_.visible())
        {
            if (pending_picker_ == PendingPicker::kReciters)
                open_reciter_sheet(feedback);
            else
                open_lang_sheet(feedback);
            pending_picker_ = PendingPicker::kNone;
        }
        // An open picker sheet takes every input the way the quick menu
        // does: Circle (or a pick that lands) closes it back to the Mushaf,
        // everything else goes to the list inside.
        if (reciter_sheet_.is_open() || lang_sheet_.is_open())
        {
            const bool reciter = reciter_sheet_.is_open();
            hui::ui::Sheet &sheet = reciter ? reciter_sheet_ : lang_sheet_;
            hui::ui::ListView &list = reciter ? reciters_ : languages_;
            const hui::ui::Event sheet_event = sheet.handle(input, feedback);
            hui::ui::Event event = hui::ui::Event::none;
            if (sheet_event == hui::ui::Event::none)
                event = list.handle(input, feedback);
            // The sheet closed itself on back (or the list refused one):
            // the list stops owning the focus.
            if ((sheet_event == hui::ui::Event::cancelled || event == hui::ui::Event::cancelled) &&
                event != hui::ui::Event::activated)
            {
                if (reciter)
                    reciters_.set_active(false);
                else
                    languages_.set_active(false);
            }
            if (event == hui::ui::Event::activated)
            {
                if (reciter)
                {
                    const int index = tag_of(list.item(list.focus()));
                    select_reciter(static_cast<std::size_t>(index >= 0 ? index : 0));
                    feedback.play(hui::audio::Cue::open);
                    close_reciter_sheet(feedback);
                }
                else
                {
                    const int tag = tag_of(list.item(list.focus()));
                    if (tag < 0)
                    {
                        // The list-failed row: try the registry again.
                        lang_registry_failed_ = false;
                        start_lang_fetch();
                        feedback.play(hui::audio::Cue::open);
                    }
                    else
                    {
                        const std::string before = translation_lang_;
                        select_language(static_cast<std::size_t>(tag));
                        feedback.play(hui::audio::Cue::open);
                        // Applied at once (bundled or installed): straight
                        // back to the Mushaf. A running download keeps the
                        // sheet open so its progress rows keep moving.
                        if (translation_lang_ != before)
                            close_lang_sheet(feedback);
                    }
                }
            }
            list.update(dt);
            if (recitation_ != nullptr)
                recitation_->update(dt);
            reading_.update(dt);
            break;
        }
        if (input.is_pressed(Action::menu))
        {
            open_quick_menu(feedback);
            break;
        }
        // R3 opens the reciter picker, the way the quick menu's row does.
        if (input.is_pressed(Action::r3))
        {
            open_reciter_sheet(feedback);
            break;
        }
        // The touchpad click opens the search.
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
    // the case above opened the quick-settings sheet instead.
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
        // The legend for the Circle hold, in the same coloured glyph strip
        // the sheets use: the quick exit is discoverable without a manual.
        // The ring fills around the glyph as the hold accumulates; full
        // means the app exits (kBackHoldSeconds).
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::circle, "Hold to exit"},
        };
        draw_button_hints(canvas, {0.0f, 912.0f, 1920.0f, 80.0f}, kHints, 1,
                          back_hold_ / kBackHoldSeconds);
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
    case Screen::kReciters:
    {
        hui::ui::text(list, fonts_->semibold, "Reciter", kSafeMargin, 160.0f, 44.0f, palette_.text);
        hui::ui::text(list, fonts_->regular, "Cross selects  ·  Circle goes back", kSafeMargin,
                      200.0f, 21.0f, palette_.text_muted);
        reciters_.draw(canvas);
        break;
    }
    case Screen::kLanguages:
    {
        hui::ui::text(list, fonts_->semibold, "Translation language", kSafeMargin, 160.0f, 44.0f,
                      palette_.text);
        hui::ui::text(list, fonts_->regular,
                      "Packs download when selected  ·  Cross selects  ·  Circle goes back",
                      kSafeMargin, 200.0f, 21.0f, palette_.text_muted);
        languages_.draw(canvas);
        break;
    }
    case Screen::kReading:
    {
        // The highlight's inputs: only while a verse's audio actually plays or
        // is held, so scrolling a silent Mushaf never lights a word.
        HighlightState highlight;
        if (recitation_ != nullptr)
        {
            const RecitationPlayer::State rstate = recitation_->state();
            if (rstate == RecitationPlayer::State::kPlaying ||
                rstate == RecitationPlayer::State::kPaused)
            {
                highlight.surah = recitation_->surah();
                highlight.ayah = recitation_->ayah();
                highlight.position_s = recitation_->position();
                highlight.cached_bytes = recitation_->cached_bytes(highlight.surah, highlight.ayah);
                highlight.duration_s = recitation_->verse_duration_ms() / 1000.0f;
                highlight.pack = sync_pack_.get();
            }
        }
        reading_.set_highlight(highlight);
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
    }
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

    // The quick menu floats over the Mushaf; the restart prompt stays on
    // top of everything.
    if (quick_sheet_.visible())
        quick_sheet_.draw(canvas);
    if (reciter_sheet_.visible())
        reciter_sheet_.draw(canvas);
    if (lang_sheet_.visible())
        lang_sheet_.draw(canvas);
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