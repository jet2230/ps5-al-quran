// Al-Quran - The application: screens, navigation and the reader's state.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/app.hpp"
#include "app/pack_fetch.hpp"
#include "app/self_update_ps5.hpp"
#include "app/uthmani_text.hpp"
#include "core/save_file.hpp"
#include "core/version.hpp"
#include "platform/ps5/system.hpp"
#include "ui/components/overlay.hpp"
#include "ui/glyphs.hpp"
#include "ui/widgets.hpp"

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

// The console-proven way out for the kit's apply step: the loader runs the
// shell's "exit" and the title closes cleanly. Returning from main or calling
// exit() crashes a native title (see runtime_shims.c), so this is the only
// sanctioned exit the update flow uses.
extern "C" int sceSystemServiceLoadExec(const char *path, const char **arguments);

namespace alquran
{

namespace
{

constexpr float kSafeMargin = 96.0f;
// The home main-menu backdrop (owner 2026-12-19): the Siamese Fighting Fish
// clip (Amazon Fire OS, Underwater/Fish) loops behind the menu from launch.
// Catalog id, matched by ShowcaseVideo::start_loop_single.
constexpr const char *kHomeBgClipId = "content-3fb8f0dc-83e9-43d8-a500-d95364e60fa4";
// The title id the update helper looks for (the same pattern build.sh
// validates in param.json): the kit offer carries it, so the helper finds
// exactly one installed copy of this title before it swaps anything.
constexpr const char *kTitleId = "PPSA99040";
// The countdown before the app closes itself once the helper has staged the
// update (owner 2026-12-20: "show something like a 5 sec timer").
constexpr float kUpdateCountdownSeconds = 5.0f;
// A triangle press shorter than this is a tap (pause/resume); at or above
// it the hold restarts the current verse from its top.
constexpr float kTriangleHoldSeconds = 0.6f;
// Circle held on the main screen: longer than the triangle hold, because a
// slip of the thumb on the root screen should never end the app.
constexpr float kBackHoldSeconds = 1.2f;
// The showcase gate (owner 2026-12-18): the entry loading bar gives up after
// this long and lets the verse carry over the gradient anyway — a dead
// catalog must not strand the screen on a bar.
constexpr float kShowcaseGateSeconds = 25.0f;
// The showcase lock (owner 2026-12-18): Triangle held this long releases the
// lock; a tap locks. The owner shortened the hold from two seconds to one the
// same day ("make the unlock procedure 1sec rather than 2 secs").
constexpr float kShowcaseUnlockSeconds = 1.0f;
// How long the unlock hint stays on after a pad press while locked (owner
// 2026-12-18): the locked display stays clean otherwise.
constexpr float kShowcaseLockHintSeconds = 3.0f;
// The showcase internet notice (owner 2026-12-22): the "Connection restored"
// toast's lifetime after the probe reports the connection back.
constexpr float kShowcaseRestoredSeconds = 4.0f;
// The showcase verse stack (owner 2026-12-18): the Arabic and the translation
// tight together, centred a touch below the middle (the hint strip owns the
// foot), the title beneath them. Long verses clip at the line caps — the
// Mushaf is where the whole text lives.
constexpr float kShowcaseArSize = 52.0f;
constexpr float kShowcaseArLine = 86.0f;
constexpr float kShowcaseArWidth = 1560.0f;
constexpr int kShowcaseMaxArLines = 6;
constexpr float kShowcaseTrSize = 28.0f;
constexpr float kShowcaseTrLine = 42.0f;
constexpr float kShowcaseTrWidth = 1400.0f;
constexpr int kShowcaseMaxTrLines = 5;
constexpr float kShowcaseCentreY = 560.0f;
constexpr float kShowcaseVerseGap = 40.0f;
constexpr float kShowcaseTitleGap = 44.0f;
constexpr float kShowcaseTitleBlock = 96.0f; // the two title lines, stacked
// The language quick filter's list ends above the on-screen keyboard, at the
// same line on the standalone screen and the quick sheet (the keyboard sits
// at y626 on both).
constexpr float kLangFilterListBottom = 606.0f;
// Drill-down tags: the language rows (level 0) carry kLangRowTagBase minus
// their language block — clear of the special rows (-1 list failed, -2 no
// matches) and the pack rows (tag >= 0, level 1).
constexpr int kLangRowTagBase = -10;
// The cadence of the chapter list's held LT/RT scroll: one chapter per
// tick — about 17 a second, the whole mushaf in some seven.
constexpr float kSurahScrollRepeat = 0.06f;

std::string to_text(int value)
{
    return std::to_string(value);
}

// Arabic-Indic digits (٠١٢٣٤٥٦٧٨٩, U+0660..U+0669) for the chapter list's
// Arabic side. They fall inside the Hafs provider's arabic_space range, so
// they shape and render in the same face as the chapter name. Digits are
// built most-significant-first; the bidi pass keeps a number a left-to-right
// island inside the right-to-left run, exactly as Arabic writes it.
std::string arabic_num(int value)
{
    static const char *const kDigits[10] = {"\u0660", "\u0661", "\u0662", "\u0663", "\u0664",
                                            "\u0665", "\u0666", "\u0667", "\u0668", "\u0669"};
    const std::string latin = to_text(value < 0 ? 0 : value);
    std::string out;
    out.reserve(latin.size() * 3);
    for (const char c : latin)
        if (c >= '0' && c <= '9')
            out += kDigits[c - '0'];
    return out;
}

// The verse a screen's list points at lives in the item's tag.
int tag_of(const hui::ui::ListItem &item)
{
    return item.tag;
}

// One custom-theme colour from the store: the hex when it parses, the
// default when it does not (a fresh install, or a hand-edited database).
hui::gfx::Color stored_color(const UserStore &store, const char *key, hui::gfx::Color fallback)
{
    std::uint32_t hex = 0;
    if (!hex_from_text(store.get_setting(key, ""), &hex))
        return fallback;
    return hui::gfx::Color::rgb(hex);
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

// Case-folded copy for the language quick filter. ASCII letters only: the
// on-screen keyboard emits them, and folding just the A-Z range keeps the
// filter byte-safe for any UTF-8 in the registry strings.
std::string ascii_lower(std::string value)
{
    for (char &c : value)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return value;
}

bool file_exists(const std::string &path)
{
    struct stat info
    {
    };
    return stat(path.c_str(), &info) == 0;
}

// The words of one wrapped line — the showcase's copy of the Mushaf's helper
// (reading.cpp keeps its own): the wrap only breaks at spaces, so a line's
// words are whole and splitting on the space is exact; the verse-global word
// index the highlight needs is the running sum of these counts across the
// verse's lines.
std::vector<std::string> split_line_words(const std::string &line)
{
    std::vector<std::string> words;
    std::size_t start = 0;
    while (start <= line.size())
    {
        const std::size_t space = line.find(' ', start);
        const std::size_t end = space == std::string::npos ? line.size() : space;
        if (end > start)
            words.push_back(line.substr(start, end - start));
        if (space == std::string::npos)
            break;
        start = space + 1;
    }
    return words;
}

std::size_t word_count(const std::string &line)
{
    std::size_t count = 0;
    bool in_word = false;
    for (const char c : line)
    {
        if (c == ' ')
            in_word = false;
        else if (!in_word)
        {
            in_word = true;
            ++count;
        }
    }
    return count;
}

// The Showcase Quran's gold material (owner 2026-12-18: "the font just looks
// yellow, you need to give it that golden look" — warm, lustrous, radiant).
// A flat gold fill reads as yellow; stamped metal comes from stacked draws:
// a deep bronze shadow for depth, a warm base stop peeking one pixel below
// the body, the pale sheen rim on the top-left where the light catches the
// letters, and the palette-gold body on top. Four draws per line — the
// Showcase draws a handful of lines, so the cost is nothing beside the video
// upload the frame already carries.
void draw_gold_text(hui::gfx::DrawList &list, const hui::ui::FontRef &font, const std::string &text,
                    float x, float y, float size, hui::gfx::Align align, hui::gfx::Color body,
                    float alpha = 1.0f)
{
    const hui::gfx::Color shadow = hui::gfx::Color::rgb(0x1c1303, 0.60f * alpha);
    const hui::gfx::Color base = hui::gfx::Color::rgb(0xa9770e).with_alpha(alpha);
    const hui::gfx::Color sheen = hui::gfx::Color::rgb(0xfaeec2).with_alpha(alpha);
    hui::ui::text(list, font, text, x + 2.0f, y + 2.0f, size, shadow, align);
    hui::ui::text(list, font, text, x, y + 1.0f, size, base, align);
    hui::ui::text(list, font, text, x - 1.0f, y - 1.0f, size, sheen, align);
    hui::ui::text(list, font, text, x, y, size, body, align);
}

// The recited-word stamp in pink gold (owner 2026-12-18: the flat blush
// tint read as a colour swap, not a metal). Same four-pass recipe as the
// gold stamp but in the rose-metal family: a deep rose-maroon drop shadow
// to lift it off the video, a dark rose under-edge for the metal's body,
// a champagne-pink sheen on the upper-left rim, and the blush-pink face
// on top. Four draws, one word per frame: nothing beside the video upload.
void draw_pink_gold_text(hui::gfx::DrawList &list, const hui::ui::FontRef &font,
                         const std::string &text, float x, float y, float size,
                         hui::gfx::Align align)
{
    const hui::gfx::Color shadow = hui::gfx::Color::rgb(0x240a10, 0.60f);
    const hui::gfx::Color base = hui::gfx::Color::rgb(0x9c5560);
    const hui::gfx::Color sheen = hui::gfx::Color::rgb(0xffdfe3);
    const hui::gfx::Color face = hui::gfx::Color::rgb(0xffb5c0);
    hui::ui::text(list, font, text, x + 2.0f, y + 2.0f, size, shadow, align);
    hui::ui::text(list, font, text, x, y + 1.0f, size, base, align);
    hui::ui::text(list, font, text, x - 1.0f, y - 1.0f, size, sheen, align);
    hui::ui::text(list, font, text, x, y, size, face, align);
}

// Readability pass for the light text riding the video backdrop (owner
// 2026-12-18: the white translation vanished over bright clips). A single
// offset drop shadow under the body — the owner rejected the eight-pass
// outline as a black halo. Two draws a line over a handful of lines:
// nothing beside the frame's video upload.
void draw_shadowed_text(hui::gfx::DrawList &list, const hui::ui::FontRef &font,
                        const std::string &text, float x, float y, float size,
                        hui::gfx::Align align, hui::gfx::Color body)
{
    const hui::gfx::Color shadow = hui::gfx::Color::rgb(0x000000, 0.55f);
    hui::ui::text(list, font, text, x + 2.0f, y + 2.0f, size, shadow, align);
    hui::ui::text(list, font, text, x, y, size, body, align);
}

// UTF-8 to UTF-32 for the shaping providers' cache prefill: the kit hands
// complex runs across as u32, the database stores UTF-8.
std::u32string utf8_to_u32(const std::string &s)
{
    std::u32string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size())
    {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = 0;
        std::size_t extra = 0;
        if (c < 0x80u)
            cp = c;
        else if ((c & 0xE0u) == 0xC0u)
        {
            cp = c & 0x1Fu;
            extra = 1;
        }
        else if ((c & 0xF0u) == 0xE0u)
        {
            cp = c & 0x0Fu;
            extra = 2;
        }
        else if ((c & 0xF8u) == 0xF0u)
        {
            cp = c & 0x07u;
            extra = 3;
        }
        else
        {
            ++i; // stray byte: skip rather than guess
            continue;
        }
        if (i + extra >= s.size())
            break;
        for (std::size_t k = 1; k <= extra; ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
        out.push_back(cp);
        i += extra + 1;
    }
    return out;
}

} // namespace

bool App::init(const std::string &db_path, const std::string &store_path,
               const hui::ui::Fonts *fonts, hui::audio::Mixer *mixer, std::string *error,
               hui::ui::FontRef *showcase_font)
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
    // The registry's cache sits beside it. Load it now so the picker opens
    // instantly and offline; the registry bundled inside the app is the
    // fallback for a first launch that has no cache yet.
    lang_cache_path_ = store_slash == std::string::npos
                           ? std::string("/download0/alquran/languages.json")
                           : store_path.substr(0, store_slash) + "/languages.json";
    {
        std::string cached;
        bool have = hui::save::read_file(lang_cache_path_, &cached) && !cached.empty();
        if (!have)
        {
            cached.clear();
            have = hui::save::read_file("/app0/assets/languages.json", &cached) && !cached.empty();
        }
        if (have)
        {
            std::vector<LangEntry> entries;
            std::string parse_error;
            if (parse_language_registry(cached, &entries, &parse_error) && !entries.empty())
            {
                lang_entries_ = std::move(entries);
                hui::sys::log("[languages] registry cache loaded: %zu translations",
                              lang_entries_.size());
                std::fflush(stdout);
            }
        }
    }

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
    // The Showcase Quran wears Amiri (owner 2026-12-18): a second provider on
    // the Amiri face, attached to the Showcase's own base font, so the
    // Showcase verse draws in Amiri while the Mushaf keeps Hafs. A missing
    // face or base font just leaves the Showcase on the shared stack.
    if (showcase_font != nullptr && showcase_font->font != nullptr)
    {
        auto amiri = std::make_unique<UthmaniText>();
        std::string amiri_error;
        if (amiri->init("/app0/assets/fonts/Amiri font/Amiri-Regular.ttf", &amiri_error))
        {
            showcase_font->font->set_complex(amiri.get());
            uthmani_showcase_ = std::move(amiri);
            showcase_font_ = showcase_font;
            hui::sys::log("[alquran] showcase Quran face: Amiri");
        }
        else
        {
            hui::sys::log("[alquran] showcase Amiri face unavailable (%s) — Hafs carries",
                          amiri_error.c_str());
        }
    }

    load_settings();
    apply_settings();

    // The startup update check: one HTTPS GET on the manager's worker, off
    // the render path. It stops at kUpdateAvailable; the frame thread turns
    // that into the offer dialog. A suppressed prompt skips the check.
    if (!update_suppressed_)
        updater_.check();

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

    // The in-process apply path is retired (the kit and the helper replaced
    // it): clear what an older build left staged. File work only, no UI.
    updater_.discard_staging();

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
    // "Downloaded audio: clear at launch" wipes the last session's fragments
    // before the player streams anything new (owner request 2026-12-16).
    if (recitation_ != nullptr && !audio_keep_cache_)
        purge_recitation_cache();
    // The showcase video backdrop (owner 2026-12-17: "yes of course, thats
    // the whole of this feature"): loads the bundled clip catalog and starts
    // its worker. A missing or unparseable catalog just logs once — the
    // themed gradient keeps carrying the screen, as it always did.
    {
        std::string video_error;
        if (showcase_video_.init(&video_error))
        {
            showcase_video_ok_ = true;
            // The home backdrop clip downloads once to /app0 (owner
            // 2026-12-20: it plays on every launch and every return to the
            // menu — cached, it starts instantly, network-free).
            showcase_video_.cache_home_clip(kHomeBgClipId);
        }
        else
            hui::sys::log("[alquran] showcase video disabled: %s", video_error.c_str());
    }
    // Bulk downloads that died mid-flight (power cut, title closed) resume
    // on their own: the player re-queues every reciter whose cursor file
    // says "running", the cached verses are skipped, and the rest continues
    // in the background while the reader reads. A cancelled or failed job
    // waits for Square — that decision belongs to the reader, not the
    // launcher.
    if (recitation_ != nullptr && audio_keep_cache_)
    {
        const int resumed = recitation_->queue_crashed_bulk_jobs(bulk_verses());
        if (resumed > 0)
        {
            hui::sys::log("[alquran] offline audio download resumed for %d reciter(s)", resumed);
            std::fflush(stdout);
        }
    }
    load_sync_pack(reciter->id);

    style_list(home_, 92.0f, 30.0f);
    style_list(surahs_, 84.0f, 27.0f);
    // The chapter list's value carries the Arabic name (with its Arabic-Indic
    // chapter number); the owner asked for it larger than the default 0.8x
    // value size so it reads comfortably from the sofa (2026-12-16).
    surahs_.style.value_size = 34.0f;
    style_list(juz_, 80.0f, 27.0f);
    style_list(bookmarks_, 84.0f, 27.0f);
    // The bookmark value is the chapter's Arabic name; the owner asked for
    // the same sofa size as the chapter list (2026-12-16).
    bookmarks_.style.value_size = 34.0f;
    style_list(settings_, 84.0f, 27.0f);
    style_list(reciters_, 84.0f, 27.0f);
    style_list(languages_, 72.0f, 23.0f);
    style_list(quick_list_, 72.0f, 23.0f);
    // The theme picker and its colour editor: the same house list. The
    // picker carries eight rows (seven presets + Custom), so its rows sit a
    // touch tighter to fit the 700px bounds without scrolling.
    style_list(themes_, 80.0f, 27.0f);
    style_list(theme_custom_, 84.0f, 27.0f);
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

    // The three picker sheets: the same right-edge drawer as the quick menu,
    // opened from its Reciter/Language/Theme rows (or R3 on the Mushaf).
    // Their lists rest in the sheet's content rect while a sheet is open and
    // are re-bounded to the full screen for the Settings route (see
    // show_reciters/show_languages/show_themes).
    for (hui::ui::Sheet *sheet : {&reciter_sheet_, &lang_sheet_, &theme_sheet_})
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
            {hui::ui::Button::square, "Download"},
            {hui::ui::Button::triangle, "Delete audio"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, area, kHints, 4);
    };
    lang_sheet_.set_title("Translation language");
    lang_sheet_.content = [this](hui::ui::Canvas &canvas, const hui::gfx::Rect &area, float)
    {
        languages_.draw(canvas);
        if (lang_search_active_)
            return; // the keyboard is on screen; its Cancel closes the filter
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Select"},
            {hui::ui::Button::square, "Delete"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, area, kHints, 3);
    };
    theme_sheet_.set_title("Theme");
    theme_sheet_.content = [this](hui::ui::Canvas &canvas, const hui::gfx::Rect &area, float)
    {
        themes_.draw(canvas);
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Keep"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, area, kHints, 2);
    };

    // The modals — update offer and failure, pack-delete and audio-delete
    // confirms — get the same silent pad as every other surface: the kit
    // rumbles on activation by default, and a confirm click should not buzz
    // the pad.
    for (hui::ui::Dialog *dialog :
         {&update_dialog_, &update_error_dialog_, &lang_delete_dialog_, &audio_delete_dialog_})
        dialog->style.sounds.rumble = 0.0f;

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
    // The language screen's filter keyboard: same standard bindings, but the
    // letters it emits narrow the language list live (owner request
    // 2026-12-16: touchpad opens the search, typing filters as it goes).
    lang_search_kb_.style.bindings = hui::ui::KeyboardBindings::standard();
    lang_search_kb_.style.max_length = 48;
    lang_search_kb_.style.sounds.rumble = 0.0f;
    lang_search_kb_.set_bounds({430.0f, 626.0f, 1060.0f, 414.0f});
    lang_search_kb_.set_active(false);
    lang_search_kb_.on_text = [this](std::string_view utf8)
    {
        lang_filter_ += utf8;
        lang_search_kb_.set_length(static_cast<int>(lang_filter_.size()));
        rebuild_languages();
    };
    lang_search_kb_.on_backspace = [this]()
    {
        if (!lang_filter_.empty())
            lang_filter_.pop_back();
        lang_search_kb_.set_length(static_cast<int>(lang_filter_.size()));
        rebuild_languages();
    };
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
    // The theme: the chosen preset, or the reader's own custom paint. The
    // old dark/light switch migrates on first run of the theme picker.
    theme_id_ = store_.get_setting("theme", "");
    if (theme_id_.empty())
        theme_id_ = store_.get_setting("theme_dark", "1") != "0" ? "night" : "day";
    if (theme_id_ != "custom" && find_theme_preset(theme_id_) == nullptr)
        theme_id_ = "night";
    const CustomTheme fallback;
    custom_theme_.page = stored_color(store_, "custom_page", fallback.page);
    custom_theme_.text = stored_color(store_, "custom_text", fallback.text);
    custom_theme_.translation = stored_color(store_, "custom_translation", fallback.translation);
    custom_theme_.accent = stored_color(store_, "custom_accent", fallback.accent);
    reading_settings_.show_translation = store_.get_setting("show_translation", "1") != "0";
    const std::string arabic = store_.get_setting("arabic_size", "");
    reading_settings_.arabic_size =
        arabic.empty() ? 54.0f : static_cast<float>(std::atof(arabic.c_str()));
    const std::string translation = store_.get_setting("translation_size", "");
    reading_settings_.translation_size =
        translation.empty() ? 26.0f : static_cast<float>(std::atof(translation.c_str()));
    reading_settings_.reduced_motion = store_.get_setting("reduced_motion", "0") != "0";
    // The showcase translation: shown by default (owner 2026-12-17 spec),
    // hideable with Square and persisted.
    showcase_translation_ = store_.get_setting("showcase_translation", "1") != "0";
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
    // "Do not update" on the startup offer suppresses the popup (and the
    // background check with it) until a manual check re-enables it.
    update_suppressed_ = store_.get_setting("update_prompt_suppressed", "0") == "1";
    audio_keep_cache_ = store_.get_setting("audio_keep_cache", "1") != "0";
}

void App::persist_settings()
{
    store_.set_setting("theme", theme_id_);
    store_.set_setting("custom_page", hex_to_text(color_to_hex(custom_theme_.page)));
    store_.set_setting("custom_text", hex_to_text(color_to_hex(custom_theme_.text)));
    store_.set_setting("custom_translation", hex_to_text(color_to_hex(custom_theme_.translation)));
    store_.set_setting("custom_accent", hex_to_text(color_to_hex(custom_theme_.accent)));
    store_.set_setting("show_translation", reading_settings_.show_translation ? "1" : "0");
    store_.set_setting("arabic_size", std::to_string(reading_settings_.arabic_size));
    store_.set_setting("translation_size", std::to_string(reading_settings_.translation_size));
    store_.set_setting("reduced_motion", reading_settings_.reduced_motion ? "1" : "0");
    store_.set_setting("reciter", reciter_id_);
    store_.set_setting("translation_lang", translation_lang_);
    store_.set_setting("translation_lang_label", translation_lang_label_);
    store_.set_setting("audio_keep_cache", audio_keep_cache_ ? "1" : "0");
}

void App::apply_settings()
{
    // The chosen appearance: a preset, or the reader's own custom paint.
    // Both the Mushaf's palette and every kit surface follow it in one step.
    ThemeDef def;
    if (theme_id_ == "custom")
        def = custom_theme_def(custom_theme_);
    else
    {
        const ThemeDef *preset = find_theme_preset(theme_id_);
        def = preset != nullptr ? *preset : theme_presets()[0];
    }
    palette_ = def.palette;
    theme_ = build_kit_theme(def);
    reading_settings_.dark = palette_.dark;
    reading_.set_palette(palette_);
    reading_.set_settings(reading_settings_);
    reading_.set_reciter_label(current_reciter_label());
    for (hui::ui::ListView *list : {&home_, &surahs_, &juz_, &bookmarks_, &settings_, &reciters_,
                                    &languages_, &quick_list_, &themes_, &theme_custom_})
        list->style.theme = theme_;
    quick_sheet_.style.theme = theme_;
    reciter_sheet_.style.theme = theme_;
    lang_sheet_.style.theme = theme_;
    search_field_.style.theme = theme_;
    search_keyboard_.style.theme = theme_;
    lang_search_kb_.style.theme = theme_;
    lang_progress_.style.theme = theme_;
    lang_progress_.label = "Downloading";
    // The offline-download bar: no label of its own on the Mushaf's foot
    // strip (the badge line carries the numbers), just the fill.
    audio_bulk_progress_.style.theme = theme_;
    audio_bulk_progress_.style.placement = hui::ui::LabelPlacement::none;
    audio_bulk_progress_.style.height = 8.0f;
    // The showcase loading bar: the same treatment — no label, a thin fill,
    // the app's theme carrying its colours (owner 2026-12-18).
    showcase_bar_.style.theme = theme_;
    showcase_bar_.style.placement = hui::ui::LabelPlacement::none;
    showcase_bar_.style.height = 10.0f;
    update_dialog_.style.theme = theme_;
    update_error_dialog_.style.theme = theme_;
    // The update modal's bar: the showcase treatment — no label, a thin
    // fill, the app's theme carrying its colours.
    update_bar_.style.theme = theme_;
    update_bar_.style.placement = hui::ui::LabelPlacement::none;
    update_bar_.style.height = 12.0f;
    lang_delete_dialog_.style.theme = theme_;
    audio_delete_dialog_.style.theme = theme_;
    quick_sheet_.style.theme = theme_;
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
    // The quick filter never outlives the screen.
    lang_search_active_ = false;
    lang_filter_.clear();
    lang_search_kb_.set_active(false);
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
    // A fresh visit starts unfiltered at the language list, whatever the
    // last visit did.
    lang_search_active_ = false;
    lang_filter_.clear();
    lang_search_kb_.set_active(false);
    lang_level_ = 0;
    lang_browse_lang_.clear();
    picker_return_ = screen_;
    screen_ = Screen::kLanguages;
    // The registry opens from the local cache (loaded at init), so the picker
    // is instant and works offline. With no cache yet the first open pulls it
    // (a failed pull waits for the reader's retry row). Once cached rows are
    // showing, a background pull refreshes them at most once per session, so
    // newly published packs appear without the reader ever waiting.
    if (lang_entries_.empty() && lang_job_ == LangJob::kNone && !lang_worker_.joinable() &&
        !lang_registry_failed_)
        start_lang_fetch();
    else if (!lang_entries_.empty() && !lang_session_refreshed_ && lang_job_ == LangJob::kNone &&
             !lang_worker_.joinable())
        start_lang_fetch();
    rebuild_languages();
    // The screen route re-gives the list its full-screen bounds, and opens
    // on the reader's own language.
    languages_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    languages_.set_active(true);
    focus_active_language();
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
        // Bookmarks are the one list whose contents change while the reader
        // is away (Square toggles a favourite mid-recitation), so re-entering
        // it must rebuild or a removed/added verse stays stale until the user
        // exits to home and comes back (owner 2026-12-16).
        rebuild_bookmarks();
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

// ---- themes ----

// The picker (owner 2026-12-17: "add a bunch of different themes"): the
// presets in one list, each row previewed by its accent dot, the selected
// one tinted and marked. Cross on a preset paints the whole app at once and
// stays put so the mark is visible; Cross on the Custom row opens the
// colour editor. Circle leaves back to wherever the picker was opened from
// — Settings, or the Mushaf via the quick menu (picker_return_).
void App::show_themes()
{
    picker_return_ = screen_;
    screen_ = Screen::kThemes;
    rebuild_themes();
    themes_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
    themes_.set_active(true);
    themes_.set_focus(selected_theme_row());
    themes_.enter();
}

// The row the picker opens on: the selected preset, or the Custom row.
int App::selected_theme_row() const
{
    const std::vector<ThemeDef> &presets = theme_presets();
    for (int i = 0; i < static_cast<int>(presets.size()); ++i)
        if (theme_id_ == presets[i].id)
            return i;
    return static_cast<int>(presets.size());
}

std::string App::current_theme_name() const
{
    if (theme_id_ == "custom")
        return "Custom";
    const ThemeDef *def = find_theme_preset(theme_id_);
    return def != nullptr ? def->name : theme_presets()[0].name;
}

void App::select_theme(const std::string &id)
{
    theme_id_ = id;
    persist_settings();
    apply_settings();
    rebuild_settings();
    rebuild_quick();
    rebuild_themes();
}

void App::rebuild_themes()
{
    std::vector<hui::ui::ListItem> items;
    const std::vector<ThemeDef> &presets = theme_presets();
    for (int i = 0; i < static_cast<int>(presets.size()); ++i)
    {
        hui::ui::ListItem item;
        item.title = presets[i].name;
        item.subtitle = presets[i].summary;
        // The leading dot previews the theme's accent; the selected row is
        // tinted and marked, the way every other picker marks its choice.
        item.swatch = presets[i].palette.accent;
        item.chevron = true;
        item.tag = i;
        if (theme_id_ == presets[i].id)
        {
            item.value = "Selected";
            item.tint = palette_.accent;
        }
        items.push_back(std::move(item));
    }
    hui::ui::ListItem custom;
    custom.title = "Custom theme";
    custom.subtitle = "Paint the app in your own colours";
    custom.swatch = custom_theme_.accent;
    custom.chevron = true;
    custom.tag = -1;
    if (theme_id_ == "custom")
    {
        custom.value = "Selected";
        custom.tint = palette_.accent;
    }
    items.push_back(std::move(custom));
    themes_.set_items(items);
}

// The colour editor: four rows — page, Quran text, translation, highlight —
// each walking its curated swatches with the d-pad's left/right (or Cross).
// Every step repaints the whole app live, preview card included, so the
// reader sees what a colour does before leaving the screen.
void App::show_theme_custom()
{
    screen_ = Screen::kThemeCustom;
    rebuild_theme_custom();
    theme_custom_.set_bounds({kSafeMargin, 260.0f, 820.0f, 560.0f});
    theme_custom_.set_active(true);
    theme_custom_.set_focus(std::clamp(custom_slot_, 0, 3));
    theme_custom_.enter();
}

// The backdrop follows the screen: home loops the fish clip (owner
// 2026-12-19), Showcase keeps the catalog walk, every other screen rests.
void App::sync_backdrop()
{
    switch (screen_)
    {
    case Screen::kHome:
        // Launch lands here, so the fish clip starts with the app; every
        // return to the menu restarts it (a showcase visit took the worker).
        if (bg_mode_ != BgMode::kHomeFish)
        {
            bg_mode_ = BgMode::kHomeFish;
            showcase_video_.start_loop_single(kHomeBgClipId);
            // Prime the first Showcase clip while the fish loops (owner
            // 2026-12-20): the menu -> showcase switch then steals the
            // pre-opened handoff instead of probing from cold.
            showcase_video_.prime_first_showcase_clip();
        }
        return;
    case Screen::kShowcase:
        return; // show_showcase() owns the catalog walk
    default:
        if (bg_mode_ != BgMode::kOff)
        {
            bg_mode_ = BgMode::kOff;
            showcase_video_.stop();
        }
        return;
    }
}

// The showcase (owner 2026-12-17: "where is the showcase setting, it should
// be a option on the main menu"). The cursor opens where the recitation
// already is, or at the reader's saved place when the player is idle — and
// because this screen IS a playback screen (the owner opened it to recite),
// an idle player starts on the cursor verse. The one place navigation may
// start audio; everywhere else the standing rule holds. The video backdrop
// starts with it (owner 2026-12-17: "yes of course, thats the whole of this
// feature") — ambient, not synced to the recitation; when it fails the
// themed gradient carries the screen.
void App::show_showcase()
{
    if (recitation_ != nullptr && recitation_->state() != RecitationPlayer::State::kIdle)
    {
        showcase_sura_ = recitation_->surah();
        showcase_aya_ = recitation_->ayah();
    }
    else
    {
        showcase_sura_ = store_.last_sura();
        showcase_aya_ = store_.last_aya();
    }
    return_screen_ = screen_;
    screen_ = Screen::kShowcase;
    // The loading gate and the lock reset with the visit (owner 2026-12-18):
    // every entry shows the bar until the first frame, and no lock survives
    // the trip home.
    showcase_video_seen_ = false;
    showcase_load_s_ = 0.0f;
    showcase_locked_ = false;
    showcase_lock_hold_ = 0.0f;
    showcase_lock_hint_s_ = 0.0f;
    // The internet notice resets with the visit (owner 2026-12-22): fresh
    // probe, no stale banner or toast riding in from the last trip.
    showcase_probe_prev_ = ConnectivityProbe::Verdict::kUnknown;
    showcase_video_paused_ = false;
    showcase_notice_prev_ = false;
    showcase_restored_s_ = 0.0f;
    connectivity_.start();
    showcase_video_.start();
    bg_mode_ = BgMode::kShowcase;
    if (recitation_ != nullptr && recitation_->state() == RecitationPlayer::State::kIdle)
    {
        recitation_->play(showcase_sura_, showcase_aya_);
        prefetch_after(showcase_sura_, showcase_aya_);
    }
}

// One verse step of the showcase cursor, in the mushaf's global order,
// clamped at the ends. Playback follows the cursor the way the Mushaf's
// navigation does: a running recitation restarts on the new verse, a paused
// one stops outright, an idle one stays silent.
void App::showcase_step(int dir)
{
    const AyahInfo *current = db_.ayah(showcase_sura_, showcase_aya_);
    if (current == nullptr)
        return;
    const int global = current->global + dir;
    if (global < 1 || global > static_cast<int>(db_.ayahs().size()))
        return;
    const AyahInfo *next = db_.ayah_at_global(global);
    if (next == nullptr)
        return;
    showcase_sura_ = next->sura;
    showcase_aya_ = next->aya;
    if (recitation_ != nullptr)
    {
        const RecitationPlayer::State state = recitation_->state();
        if (state == RecitationPlayer::State::kPlaying ||
            state == RecitationPlayer::State::kLoading)
        {
            recitation_->play(showcase_sura_, showcase_aya_);
            prefetch_after(showcase_sura_, showcase_aya_);
        }
        else if (state == RecitationPlayer::State::kPaused)
        {
            recitation_->stop();
        }
    }
}

// The showcase's draining loading bar (owner 2026-12-18: "decreases in
// length to indicate the loading of the next bg video"): the fill is what
// REMAINS of the bring-up — full when the clip's fetch starts, empty when its
// first frame lands — so the bar visibly decreases in length as the next
// background video loads. The kit eases the fill, so the worker's milestones
// step it down and the first frame empties it for good.
void App::draw_showcase_loading_bar(hui::ui::Canvas &canvas, float y)
{
    const float remaining = 1.0f - showcase_video_.load_progress();
    showcase_bar_.set_bounds({660.0f, y, 600.0f, 10.0f});
    showcase_bar_.set_value(remaining);
    showcase_bar_.draw(canvas);
}

void App::start_kit_update(hui::ui::Feedback &feedback)
{
    // The offer's coordinates come from the manager's last check; without
    // them there is nothing to hand the kit.
    if (update_job_active_ || updater_.available_tag().empty())
        return;
    if (about_version_ == "unknown")
    {
        show_update_error("The installed version could not be read; the update cannot run.",
                          feedback);
        return;
    }
    self_update_offer offer{};
    const auto copy = [](char *dst, std::size_t size, const std::string &src)
    { std::snprintf(dst, size, "%s", src.c_str()); };
    copy(offer.title, sizeof(offer.title), kTitleId);
    copy(offer.name, sizeof(offer.name), "Noble Quran PS5");
    copy(offer.installed, sizeof(offer.installed), about_version_);
    copy(offer.available, sizeof(offer.available), updater_.available_tag());
    // The version doubles as the notification's label: the helper posts
    // "Noble Quran PS5 was updated to <version>. Open it again."
    copy(offer.version, sizeof(offer.version), updater_.available_tag());
    copy(offer.artifact, sizeof(offer.artifact), updater_.available_asset_url());
    copy(offer.sha256, sizeof(offer.sha256), updater_.available_digest());
    offer.size = static_cast<std::uint64_t>(updater_.available_size());
    offer.page[0] = '\0';
    if (self_update_start(&update_job_, self_update_console::platform(), &offer) != 1)
    {
        show_update_error("The update could not be started.", feedback);
        return;
    }
    update_job_active_ = true;
    update_job_cancel_sent_ = false;
    update_countdown_ = kUpdateCountdownSeconds;
    update_status_ = {};
    update_bar_.set_value(0.0f, true); // a fresh bar for the new job
    feedback.play(hui::audio::Cue::open);
    hui::sys::log("[update] kit job started: %s -> %s (%s)", about_version_.c_str(),
                  offer.available, offer.artifact);
}

void App::show_update_error(const std::string &reason, hui::ui::Feedback &feedback)
{
    hui::sys::log("[update] failed: %s", reason.c_str());
    hui::ui::DialogContent content;
    content.icon = hui::ui::StatusKind::danger;
    content.title = "Update failed";
    content.body = reason;
    content.buttons = {{"OK", hui::ui::ButtonKind::primary, false}};
    content.default_button = 0;
    update_error_dialog_.open(content, feedback);
}

void App::draw_update_progress(hui::ui::Canvas &canvas)
{
    // The update modal (owner 2026-12-20): the kit's own panel look — a
    // scrim, the frosted card, the heading and body faces — with the kit's
    // bar and the phase's words. Built here because the kit's Dialog shows
    // answers, not a live progress; the early return in update() keeps the
    // screen behind still while the job runs.
    hui::gfx::DrawList &list = canvas.list;
    list.rounded_rect({0.0f, 0.0f, 1920.0f, 1080.0f}, 0.0f,
                      hui::gfx::Color{0.0f, 0.0f, 0.0f, 0.55f});
    const hui::gfx::Rect panel{520.0f, 350.0f, 880.0f, 380.0f};
    draw_overlay_panel(canvas, theme_, panel, true, 0.55f);
    hui::ui::Painter paint(list, canvas.fonts, theme_, canvas.glass);
    constexpr float kPadding = 56.0f;
    constexpr float kHeadingSize = 30.0f;
    constexpr float kBodySize = 20.0f;
    float y = panel.y + kPadding;
    paint.heading("Updating Noble Quran PS5", panel.x + kPadding, y + kHeadingSize * 0.88f,
                  kHeadingSize, theme_.text, hui::gfx::Align::left);
    y += kHeadingSize * 0.88f + 34.0f;
    // The phase's words: the kit's smoothed speed and its "about 20 s left".
    std::string line;
    switch (update_status_.phase)
    {
    case SELF_UPDATE_STARTING:
        line = "Starting the update helper...";
        break;
    case SELF_UPDATE_DOWNLOADING:
        line = "Downloading the update";
        if (update_status_.total > 0)
        {
            const int percent = static_cast<int>(100.0 * static_cast<double>(update_status_.done) /
                                                 static_cast<double>(update_status_.total));
            line += " — " + std::to_string(percent) + "%";
        }
        if (update_status_.time_left[0] != '\0')
            line += std::string(" — ") + update_status_.time_left;
        break;
    case SELF_UPDATE_UNPACKING:
        line = "Preparing the update...";
        break;
    case SELF_UPDATE_READY:
    {
        const int seconds = static_cast<int>(std::ceil(std::max(0.0f, update_countdown_)));
        line = "The update is ready — Noble Quran PS5 closes in " + std::to_string(seconds) + " s.";
        break;
    }
    default:
        line = "Updating...";
        break;
    }
    for (const std::string &wrapped :
         hui::ui::wrap_body(paint, line, kBodySize, panel.w - 2.0f * kPadding, 3))
    {
        paint.body(wrapped, panel.x + kPadding, y + kBodySize * 0.95f, kBodySize, theme_.text_muted,
                   hui::gfx::Align::left);
        y += kBodySize * 1.45f;
    }
    // The bar: the kit's spring-eased fill, full once the update is staged.
    update_bar_.set_bounds(
        {panel.x + kPadding, panel.y + 250.0f, panel.w - 2.0f * kPadding, 12.0f});
    update_bar_.draw(canvas);
    // The way out while the job runs: Circle cancels, and the helper throws
    // its staging away. Nothing has touched the app folder until then.
    const hui::ui::Hint cancel[] = {{hui::ui::Button::circle, "Cancel"}};
    draw_button_hints(canvas, panel, cancel, 1);
}

void App::rebuild_theme_custom()
{
    // One row per colour slot. The value is the swatch's name; the leading
    // dot is the colour itself, so the row reads as a paint chip.
    struct Slot
    {
        const char *title;
        const char *subtitle;
        hui::gfx::Color color;
        const std::vector<Swatch> *swatches;
    };
    const Slot slots[4] = {
        {"Page", "The colour behind everything", custom_theme_.page, &canvas_swatches()},
        {"Quran text", "The Arabic, and the interface around it", custom_theme_.text,
         &ink_swatches()},
        {"Translation", "The line beneath the Arabic", custom_theme_.translation, &ink_swatches()},
        {"Highlight", "The recited word, the markers and the rules", custom_theme_.accent,
         &accent_swatches()},
    };
    std::vector<hui::ui::ListItem> items;
    for (int i = 0; i < 4; ++i)
    {
        hui::ui::ListItem item;
        item.title = slots[i].title;
        item.subtitle = slots[i].subtitle;
        item.swatch = slots[i].color;
        item.tag = i;
        const std::vector<Swatch> &swatches = *slots[i].swatches;
        const int idx = std::clamp(custom_slot_idx_[i], 0, static_cast<int>(swatches.size()) - 1);
        item.value = swatches[static_cast<std::size_t>(idx)].name;
        items.push_back(std::move(item));
    }
    theme_custom_.set_items(items);
}

// One step of the focused slot's swatch walk. The first tweak makes the
// custom theme the live one: the screen you are looking at repaints into
// it as you walk — the preview IS the editor.
void App::cycle_custom_color(int dir)
{
    const int slot = std::clamp(theme_custom_.focus(), 0, 3);
    custom_slot_ = slot;
    switch (slot)
    {
    case 0:
    {
        const std::vector<Swatch> &swatches = canvas_swatches();
        int &idx = custom_slot_idx_[0];
        idx = (idx + dir + static_cast<int>(swatches.size())) % static_cast<int>(swatches.size());
        custom_theme_.page = hui::gfx::Color::rgb(swatches[static_cast<std::size_t>(idx)].hex);
        break;
    }
    case 1:
    {
        const std::vector<Swatch> &swatches = ink_swatches();
        int &idx = custom_slot_idx_[1];
        idx = (idx + dir + static_cast<int>(swatches.size())) % static_cast<int>(swatches.size());
        custom_theme_.text = hui::gfx::Color::rgb(swatches[static_cast<std::size_t>(idx)].hex);
        break;
    }
    case 2:
    {
        const std::vector<Swatch> &swatches = ink_swatches();
        int &idx = custom_slot_idx_[2];
        idx = (idx + dir + static_cast<int>(swatches.size())) % static_cast<int>(swatches.size());
        custom_theme_.translation =
            hui::gfx::Color::rgb(swatches[static_cast<std::size_t>(idx)].hex);
        break;
    }
    default:
    {
        const std::vector<Swatch> &swatches = accent_swatches();
        int &idx = custom_slot_idx_[3];
        idx = (idx + dir + static_cast<int>(swatches.size())) % static_cast<int>(swatches.size());
        custom_theme_.accent = hui::gfx::Color::rgb(swatches[static_cast<std::size_t>(idx)].hex);
        break;
    }
    }
    theme_id_ = "custom";
    persist_settings();
    apply_settings();
    rebuild_theme_custom();
    rebuild_themes();
    rebuild_settings();
    rebuild_quick();
}

// The preview card: a slice of the Mushaf painted in `pal` — the surah's
// heading, an ayah roundel, the Arabic, a highlighted verse and its
// translation — real content, real shaping. The theme picker hands it the
// colours of the row under the focus, so walking the list shows every theme
// on real content before Cross applies it; the colour editor hands it the
// live custom palette, so every swatch step shows on the thing itself.
void App::draw_theme_preview(hui::ui::Canvas &canvas, const ReadingPalette &pal)
{
    const hui::gfx::Rect card{1010.0f, 250.0f, 780.0f, 620.0f};
    canvas.list.shadow(card, 24.0f, 18.0f, theme_.shadow);
    canvas.list.bordered_rect(card, 24.0f, pal.page, 2.0f, pal.rule);

    // The heading: which surah the slice is taken from, in this theme's inks.
    const SurahInfo *surah = db_.surah(1);
    if (surah != nullptr)
    {
        hui::ui::text(canvas.list, fonts_->semibold, surah->name_en.c_str(), card.cx(),
                      card.y + 84.0f, 30.0f, pal.text, hui::gfx::Align::center);
        hui::ui::text(canvas.list, fonts_->regular,
                      (surah->name_translit + " · " + surah->type).c_str(), card.cx(),
                      card.y + 120.0f, 20.0f, pal.text_muted, hui::gfx::Align::center);
    }

    // The roundel: the accent disc with the verse number in its ink.
    const float roundel_cy = card.y + 186.0f;
    canvas.list.circle(card.cx(), roundel_cy, 24.0f, pal.accent);
    hui::ui::text(canvas.list, fonts_->mono, "1", card.cx(), roundel_cy + 8.0f, 24.0f,
                  pal.marker_text, hui::gfx::Align::center);

    const AyahInfo *first = db_.ayah(1, 1);
    const AyahInfo *second = db_.ayah(1, 2);
    if (first == nullptr || second == nullptr)
        return;

    // One Arabic line, fitted to the card: measured at the display size and
    // scaled down when the verse is wider than the page allows.
    auto arabic_line =
        [&](const std::string &value, float baseline, float size, hui::gfx::Color color)
    {
        const float avail = card.w - 120.0f;
        const float width = fonts_->regular.measure(value, size);
        if (width > avail && width > 0.0f)
            size *= avail / width;
        hui::ui::text(canvas.list, fonts_->regular, value, card.cx(), baseline, size, color,
                      hui::gfx::Align::center);
    };
    arabic_line(first->arabic, card.y + 268.0f, 38.0f, pal.arabic);
    // The highlighted verse: the accent wash under the accent ink, the way
    // the recitation lights the current verse.
    canvas.list.rounded_rect({card.x + 50.0f, card.y + 296.0f, card.w - 100.0f, 88.0f}, 16.0f,
                             pal.accent_soft);
    arabic_line(second->arabic, card.y + 354.0f, 38.0f, pal.accent);
    hui::ui::paragraph(canvas.list, fonts_->regular, second->translation, card.cx(),
                       card.y + 440.0f, 20.0f, card.w - 150.0f, 28.0f, pal.translation, 3,
                       hui::gfx::Align::center);
    // The footer: the page the slice stands on, the way the reader's foot
    // strip names the page — a theme's feel includes that furniture.
    hui::ui::text(canvas.list, fonts_->mono, to_text(second->page), card.cx(), card.y + 580.0f,
                  20.0f, pal.text_muted, hui::gfx::Align::center);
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
    // No entrance cascade. The kit staggers rows by their ABSOLUTE index at
    // 0.03 s apiece, and enter() replays it on every open, so a long list
    // reopened part-way down — the surah list opens at the reader's saved
    // place — kept its visible rows hidden for one to three seconds before
    // they faded in (owner 2026-12-16: "they should be loading instantly").
    // A zero step swaps the cascade for one quick uniform fade-in.
    list.style.entrance_step = 0.0f;
    // Overflow scroll: a menu item whose text is wider than its column no
    // longer ends in "..." — on the focused row it glides across so the whole
    // line can be read (owner 2026-12-16). Only the focused row moves, and
    // only when the text actually overflows, so short lists are unaffected.
    list.style.overflow_scroll_speed = 55.0f;
}

void App::rebuild_home()
{
    // No leading dot on the home rows: gfx::Color's default alpha is 1, so
    // an aggregate-init `{}` swatch would paint an opaque black bullet on
    // every row (owner 2026-12-16: "the black bullet points dont look nice").
    constexpr hui::gfx::Color kNoSwatch{0.0f, 0.0f, 0.0f, 0.0f};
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
    items.push_back({"Continue Reading", subtitle, "", "", kNoSwatch, true, false, false, 0});
    items.push_back(
        {"Browse Surahs", "All 114 surahs of the Quran", "", "", kNoSwatch, true, false, false, 1});
    items.push_back({"Browse Juz", "The 30 juz, from Al-Fatiha to An-Nas", "", "", kNoSwatch, true,
                     false, false, 2});
    items.push_back({"Bookmarks",
                     to_text(static_cast<int>(store_.bookmarks().size())) + " saved verses", "", "",
                     kNoSwatch, true, false, false, 3});
    // The showcase (owner 2026-12-17: "where is the showcase setting, it
    // should be a option on the main menu"): the Quran recited verse by
    // verse over a cinematic backdrop. The video layer lands with the M1
    // decode port; until then the row opens the recitation screen.
    items.push_back({"Showcase", "Recite verse by verse over a backdrop", "", "", kNoSwatch, true,
                     false, false, 4});
    items.push_back(
        {"Settings", "Theme, text sizes, translation", "", "", kNoSwatch, true, false, false, 5});
    // Quit exits the app — it opens nothing, so unlike every row above it
    // carries no chevron (the kit's chevron means "this opens something";
    // the original Settings Quit row was deliberately chevron-free too).
    items.push_back({"Quit", "Exit Noble Quran", "", "", kNoSwatch, false, false, false, 6});
    home_.set_items(items);
}

// One LT/RT step of the chapter list: clamp at the ends, no wrap — the
// reader who holds RT to the bottom stays at the last chapter.
void App::scroll_surah_list(int dir)
{
    const int count = static_cast<int>(surahs_.items().size());
    int next = surahs_.focus() + dir;
    if (next < 0)
        next = 0;
    else if (next >= count)
        next = count - 1;
    if (next != surahs_.focus())
        surahs_.set_focus(next);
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
        // Arabic-Indic chapter number alongside the Latin one in the badge,
        // then the name (owner 2026-12-16). Number first in logical order so
        // the bidi pass sets it beside the name in the right-to-left run.
        item.value = arabic_num(surah.index) + "  " + surah.name_ar;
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
    items.push_back(row("Theme", "The appearance of every screen", current_theme_name(), 0));
    items.push_back(row("Translation", "The translation beneath each verse",
                        reading_settings_.show_translation ? "On" : "Off", 1));
    items.push_back(row("Translation language", "Choose one; its pack downloads on selection",
                        translation_lang_label_, 2));
    items.push_back(row("Reciter", "Who recites the verses", current_reciter_label(), 3));
    items.push_back(row("Arabic text", "The size of the Quran itself",
                        arabic_size_label(reading_settings_.arabic_size), 4));
    items.push_back(row("Translation text", "The size of the translation",
                        translation_size_label(reading_settings_.translation_size), 5));
    items.push_back(row("Downloaded audio", "Keep verse audio on the console for instant replay",
                        audio_keep_cache_ ? "Keep" : "Clear at launch", 8));
    items.push_back(row("Software update", "New versions from the project's GitHub releases",
                        updater_.status_text(), 7));
    // About closes the list and carries no chevron: it has no options
    // behind it — Cross on it does nothing (owner 2026-12-16: "any item
    // ... which does not have additional options should not show the '>'").
    hui::ui::ListItem about = row("About",
                                  "by Zahir Ali  ·  jet2230@gmail.com  ·  text: Tanzil "
                                  "(tanzil.net/trans)  ·  audio: everyayah.com",
                                  about_version_, 6);
    about.chevron = false;
    items.push_back(std::move(about));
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
    items.push_back(row("Theme", "The appearance of every screen", current_theme_name(), 3));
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
        // The theme sheet opens over the LIVE Mushaf once the quick menu has
        // slid out, the way the reciter and language rows do.
        close_quick_menu(feedback);
        pending_picker_ = PendingPicker::kThemes;
        feedback.play(hui::audio::Cue::open);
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

// The list row that shows a registry entry. The language sections insert
// header rows, so item indices and registry indices diverge; headers carry
// no entry and are skipped by the focus.
int App::lang_row_for(int registry_index) const
{
    const std::vector<hui::ui::ListItem> &items = languages_.items();
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
        if (!items[i].header && items[i].tag == registry_index)
            return i;
    return -1;
}

void App::focus_language_row(int registry_index)
{
    int row = lang_row_for(registry_index);
    if (row < 0)
    {
        // Not on screen (a filter hides it): land on the first selectable
        // row rather than leaving the focus on a stale index.
        const std::vector<hui::ui::ListItem> &items = languages_.items();
        for (int i = 0; i < static_cast<int>(items.size()); ++i)
            if (!items[i].header)
            {
                row = i;
                break;
            }
    }
    if (row >= 0)
        languages_.set_focus(row);
}

// The registry's language blocks sorted A-Z, each with its pack count. The
// picker lists languages alphabetically (owner 2026-12-16), and every place
// that maps a level-0 row tag (kLangRowTagBase - block) back to a language
// goes through this one order, so rows, tags and focus always agree.
void App::lang_blocks(std::vector<std::string> *blocks, std::vector<int> *counts) const
{
    blocks->clear();
    counts->clear();
    for (const LangEntry &entry : lang_entries_)
    {
        bool seen = false;
        for (std::size_t k = 0; k < blocks->size(); ++k)
            if ((*blocks)[k] == entry.lang)
            {
                ++(*counts)[k];
                seen = true;
                break;
            }
        if (!seen)
        {
            blocks->push_back(entry.lang);
            counts->push_back(1);
        }
    }
    // Sort the names and carry their counts along.
    std::vector<std::size_t> order(blocks->size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(),
              [blocks](std::size_t a, std::size_t b) { return (*blocks)[a] < (*blocks)[b]; });
    std::vector<std::string> sorted_blocks;
    std::vector<int> sorted_counts;
    sorted_blocks.reserve(blocks->size());
    sorted_counts.reserve(counts->size());
    for (const std::size_t i : order)
    {
        sorted_blocks.push_back((*blocks)[i]);
        sorted_counts.push_back((*counts)[i]);
    }
    blocks->swap(sorted_blocks);
    counts->swap(sorted_counts);
}

// Level 0 opens on the reader's own language, so the picker lands where the
// selection lives rather than on the first language alphabetically.
void App::focus_active_language()
{
    std::string active;
    for (const LangEntry &entry : lang_entries_)
        if (entry.id == translation_lang_)
        {
            active = entry.lang;
            break;
        }
    if (!active.empty())
    {
        std::vector<std::string> blocks;
        std::vector<int> counts;
        lang_blocks(&blocks, &counts);
        for (int b = 0; b < static_cast<int>(blocks.size()); ++b)
            if (blocks[b] == active)
            {
                focus_language_row(kLangRowTagBase - b);
                return;
            }
    }
    focus_language_row(selected_lang_index());
}

// Where focus lands when there is no kept tag: the reader's language at
// level 0, the selected pack's row at level 1.
void App::focus_selection_or_language()
{
    if (lang_level_ == 0)
        focus_active_language();
    else
        focus_language_row(selected_lang_index());
}

// Re-focus after the quick filter closes: the kept tag is a language row
// (level 0) or a pack row (level 1); the special rows (-1 failed, -2 no
// matches) are not worth keeping.
void App::refocus_language(int keep)
{
    if (keep <= kLangRowTagBase || keep >= 0)
    {
        focus_language_row(keep);
        return;
    }
    focus_selection_or_language();
}

// Cross on a language row: open that language's packs. The drill-down starts
// unfiltered — a language name in the filter would match nothing inside the
// language.
void App::enter_language_level(const std::string &lang)
{
    lang_level_ = 1;
    lang_browse_lang_ = lang;
    lang_search_active_ = false;
    lang_filter_.clear();
    lang_search_kb_.set_active(false);
    rebuild_languages();
    // Land on the reader's pack when it lives in this language, else row zero.
    int row = lang_row_for(selected_lang_index());
    if (row < 0)
    {
        const std::vector<hui::ui::ListItem> &items = languages_.items();
        for (int i = 0; i < static_cast<int>(items.size()); ++i)
            if (!items[i].header)
            {
                row = i;
                break;
            }
    }
    if (row >= 0)
        languages_.set_focus(row);
}

// Circle at the pack level: step back out to the language list, focused on
// the language the reader came from.
void App::leave_language_level()
{
    const std::string origin = lang_browse_lang_;
    lang_level_ = 0;
    lang_browse_lang_.clear();
    rebuild_languages();
    int row = -1;
    const std::vector<hui::ui::ListItem> &items = languages_.items();
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
        if (!items[i].header && items[i].tag <= kLangRowTagBase && items[i].title == origin)
        {
            row = i;
            break;
        }
    if (row < 0)
        focus_active_language();
    else
        languages_.set_focus(row);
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

// The theme sheet: the same right-edge drawer over the LIVE Mushaf. Walking
// the list paints the theme under the focus on the real view as it goes
// (the reading screen's input branch calls select_theme), so the reader sees
// every appearance on the actual Quran page before keeping it; Circle puts
// the opening theme back. The Custom row hands over to the colour editor
// once the sheet has finished closing.
void App::open_theme_sheet(hui::ui::Feedback &feedback)
{
    theme_sheet_return_id_ = theme_id_;
    rebuild_themes();
    themes_.set_bounds(theme_sheet_.content_rect());
    themes_.set_active(true);
    themes_.set_focus(selected_theme_row());
    themes_.enter();
    theme_sheet_.open(feedback);
}

void App::close_theme_sheet(hui::ui::Feedback &feedback)
{
    theme_sheet_.close(feedback);
    themes_.set_active(false);
}

void App::open_lang_sheet(hui::ui::Feedback &feedback)
{
    // The sheet route never carries the screen's quick filter, and always
    // opens at the language list, never inside a drill-down.
    lang_search_active_ = false;
    lang_filter_.clear();
    lang_search_kb_.set_active(false);
    lang_level_ = 0;
    lang_browse_lang_.clear();
    // The registry rule from the screen route: cached rows open instantly,
    // the first open with no cache pulls it, and a background pull refreshes
    // the cache at most once per session (see show_languages).
    if (lang_entries_.empty() && lang_job_ == LangJob::kNone && !lang_worker_.joinable() &&
        !lang_registry_failed_)
        start_lang_fetch();
    else if (!lang_entries_.empty() && !lang_session_refreshed_ && lang_job_ == LangJob::kNone &&
             !lang_worker_.joinable())
        start_lang_fetch();
    rebuild_languages();
    languages_.set_bounds(lang_sheet_.content_rect());
    languages_.set_active(true);
    focus_active_language();
    languages_.enter();
    lang_sheet_.open(feedback);
}

void App::close_lang_sheet(hui::ui::Feedback &feedback)
{
    lang_sheet_.close(feedback);
    languages_.set_active(false);
    // A closed sheet never carries the quick filter or a drill-down level:
    // the next open — sheet or screen — starts at the language list.
    lang_search_active_ = false;
    lang_filter_.clear();
    lang_search_kb_.set_active(false);
    lang_level_ = 0;
    lang_browse_lang_.clear();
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
        item.value = reciter_value_for(i);
        if (rec.id == reciter_id_)
            item.tint = palette_.accent;
        item.tag = static_cast<int>(i);
        items.push_back(std::move(item));
    }
    reciters_.set_items(items);
}

// Every row can carry a download state now — the queue spans reciters
// (owner 2026-12-16) — so the value tells the focused reciter's story: the
// live percent while its job runs, "queued" while it waits its turn, "audio
// ready" when the whole set is cached, the retry offer when the worker gave
// up, and "paused" when the reader stopped it mid-walk. The selected
// reciter's row keeps its "Selected" mark on top of that.
std::string App::reciter_value_for(std::size_t index) const
{
    const Reciter &rec = reciters()[index];
    std::string value;
    if (rec.id == reciter_id_)
        value = "Selected";
    if (recitation_ == nullptr)
        return value;
    if (recitation_->bulk_running_for(rec.id))
    {
        const int total = recitation_->bulk_total();
        const int done = recitation_->bulk_done();
        if (total > 0)
            value += " · " + std::to_string(done * 100 / total) + "%";
        return value;
    }
    if (recitation_->bulk_queue_position(rec.id) >= 0)
    {
        value += " · queued";
        return value;
    }
    int cursor = 0;
    switch (recitation_->bulk_cursor_for(rec.id, &cursor))
    {
    case RecitationPlayer::BulkCursorState::kDone:
        value += " · audio ready";
        break;
    case RecitationPlayer::BulkCursorState::kFailed:
        value += " · download failed";
        break;
    case RecitationPlayer::BulkCursorState::kPaused:
        value += " · paused";
        break;
    case RecitationPlayer::BulkCursorState::kRunning:
    case RecitationPlayer::BulkCursorState::kNone:
        break;
    }
    return value;
}

// Every verse of the mushaf in order — the bulk download's queue. Built once
// from the database (6236 verses) and stable across sessions, so the
// player's persisted cursor keeps meaning the same verse.
const std::vector<std::pair<int, int>> &App::bulk_verses()
{
    if (bulk_verses_.empty())
    {
        for (const SurahInfo &surah : db_.surahs())
            for (int aya = 1; aya <= surah.ayah_count; ++aya)
                bulk_verses_.emplace_back(surah.index, aya);
    }
    return bulk_verses_;
}

// Square on a reciter's row: queue that reciter's offline full-audio
// download, or stop it — a running job parks at its next verse boundary
// (cursor kept) and the rest of the queue carries on, a queued job leaves
// the queue. The bulk worker lives in the player, so the Mushaf, the
// streaming and the navigation keep running through the whole ~1 GB walk
// (owner 2026-12-16).
void App::toggle_bulk_download(std::size_t index, hui::ui::Feedback &feedback)
{
    if (recitation_ == nullptr || index >= reciters().size())
    {
        feedback.play(hui::audio::Cue::error);
        return;
    }
    const Reciter &rec = reciters()[index];
    if (recitation_->bulk_running_for(rec.id) || recitation_->bulk_queue_position(rec.id) >= 0)
    {
        recitation_->cancel_bulk_for(rec.id);
        feedback.play(hui::audio::Cue::toggle);
        return;
    }
    // An offline download only means anything when the cache survives the
    // session: "clear at launch" would wipe the whole set at the next boot,
    // so starting one keeps the cache from then on (logged and persisted).
    if (!audio_keep_cache_)
    {
        audio_keep_cache_ = true;
        persist_settings();
        rebuild_settings();
        hui::sys::log("[alquran] offline download started; 'Downloaded audio' now keeps the cache");
    }
    std::string error;
    if (!recitation_->start_bulk(rec, bulk_verses(), &error))
    {
        hui::sys::log("[alquran] bulk download refused: %s", error.c_str());
        feedback.play(hui::audio::Cue::error);
        return;
    }
    feedback.play(hui::audio::Cue::launch);
}

// Triangle on a reciter's row: offer to delete that reciter's downloaded
// audio — a partially walked job or a finished set alike (owner
// 2026-12-16). Rows that never held an offline download refuse quietly,
// the same route the language-pack delete takes; the confirm dialog is
// modal (the frame loop handles it).
void App::offer_reciter_audio_delete(std::size_t index, hui::ui::Feedback &feedback)
{
    if (recitation_ == nullptr || index >= reciters().size())
        return;
    const Reciter &rec = reciters()[index];
    const bool has_job =
        recitation_->bulk_running_for(rec.id) || recitation_->bulk_queue_position(rec.id) >= 0;
    int cursor = 0;
    const bool has_cache =
        recitation_->bulk_cursor_for(rec.id, &cursor) != RecitationPlayer::BulkCursorState::kNone;
    if (!has_job && !has_cache)
        return; // nothing was ever downloaded for this reciter
    audio_delete_index_ = index;
    hui::ui::DialogContent content;
    content.icon = hui::ui::StatusKind::warning;
    content.title = "Delete downloaded audio?";
    content.body = std::string(rec.label) +
                   "'s downloaded audio will be removed from this console. It can be downloaded "
                   "again any time.";
    content.buttons = {{"Cancel", hui::ui::ButtonKind::secondary, false},
                       {"Delete", hui::ui::ButtonKind::primary, true}};
    content.default_button = 0;
    audio_delete_dialog_.open(content, feedback);
}

void App::delete_reciter_audio(std::size_t index, hui::ui::Feedback &feedback)
{
    if (recitation_ == nullptr || index >= reciters().size())
        return;
    const Reciter &rec = reciters()[index];
    // Stops the reciter's jobs, suppresses their cursor writes and walks
    // the cache off the frame thread; the row goes quiet through poll_bulk.
    recitation_->delete_reciter_audio(rec.id, bulk_verses());
    hui::sys::log("[alquran] deleted offline audio for %s", rec.id);
    std::fflush(stdout);
    feedback.play(hui::audio::Cue::select);
}

// Feeds the offline-download bar and the reciter rows from the player's
// bulk state — the frame-thread twin of poll_lang_job. Every row is edited
// in place (the language picker's pattern), so focus, the selection tint
// and the sheet's animation all survive the live percents; the cursor
// states come from the player's mirror, so no row refresh touches the disk.
void App::poll_bulk(float dt)
{
    if (recitation_ == nullptr)
        return;
    if (recitation_->bulk_state() == RecitationPlayer::BulkState::kRunning)
    {
        const int total = recitation_->bulk_total();
        const int done = recitation_->bulk_done();
        audio_bulk_progress_.set_value(
            total > 0 ? static_cast<float>(done) / static_cast<float>(total) : 0.0f);
    }
    audio_bulk_progress_.update(dt);
    if (screen_ == Screen::kReciters || reciter_sheet_.is_open())
    {
        const auto &items = reciters_.items();
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            const std::string value = reciter_value_for(i);
            if (items[i].value != value)
                reciters_.item(static_cast<int>(i)).value = value;
        }
    }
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
    // The quick filter (touchpad on this screen): every letter typed narrows
    // the list. At the pack level a row's tag stays its registry index, so
    // select and delete keep working on filtered rows.
    //
    // Drill-down (owner 2026-12-16: "where i click english then it would go
    // into the english selection"): level 0 lists the languages themselves —
    // one row per language — and Cross opens that language's packs at level
    // 1. The languages list A-Z (owner 2026-12-16); language rows carry
    // tags below every special row.
    const std::string needle = ascii_lower(lang_filter_);
    int shown = 0;
    if (lang_level_ == 0)
    {
        // One row per language: the name and how many packs it carries. The
        // reader's own adds "Selected"; one being fetched says "Downloading".
        std::string active_lang;
        for (const LangEntry &entry : lang_entries_)
            if (entry.id == translation_lang_)
            {
                active_lang = entry.lang;
                break;
            }
        std::string downloading_lang;
        if (lang_job_ == LangJob::kDownloading && !lang_job_entry_.empty())
            for (const LangEntry &entry : lang_entries_)
                if (entry.id == lang_job_entry_)
                {
                    downloading_lang = entry.lang;
                    break;
                }
        std::vector<std::string> blocks;
        std::vector<int> counts;
        lang_blocks(&blocks, &counts);
        // The green dot: languages that already carry a pack on the device
        // (owner 2026-12-16: "show indication of the language packs which
        // have been downloaded").
        std::vector<std::string> downloaded_langs;
        for (const LangEntry &entry : lang_entries_)
            if (!entry.bundled && file_exists(translation_pack_path(entry.file)) &&
                std::find(downloaded_langs.begin(), downloaded_langs.end(), entry.lang) ==
                    downloaded_langs.end())
                downloaded_langs.push_back(entry.lang);
        for (int b = 0; b < static_cast<int>(blocks.size()); ++b)
        {
            const std::string &lang = blocks[b];
            if (!needle.empty() && ascii_lower(lang).find(needle) == std::string::npos)
                continue;
            hui::ui::ListItem item;
            item.title = lang;
            const std::string count_text =
                std::to_string(counts[b]) + (counts[b] == 1 ? " translation" : " translations");
            if (lang == downloading_lang)
                item.value = "Downloading";
            else if (lang == active_lang)
                // The reader's own language keeps its count as well (owner
                // 2026-12-16: "make sure the number of trans for that
                // language is still displayed").
                item.value = "Selected · " + count_text;
            else
                item.value = count_text;
            if (lang == active_lang)
                item.tint = palette_.accent;
            if (std::find(downloaded_langs.begin(), downloaded_langs.end(), lang) !=
                downloaded_langs.end())
                item.swatch = palette_.downloaded;
            item.tag = kLangRowTagBase - b;
            items.push_back(std::move(item));
            ++shown;
        }
    }
    else
    {
        // Level 1: the packs of the language the reader drilled into. The
        // language is already known, so the rows carry no subtitle.
        for (std::size_t i = 0; i < lang_entries_.size(); ++i)
        {
            const LangEntry &entry = lang_entries_[i];
            if (entry.lang != lang_browse_lang_)
                continue;
            if (!needle.empty() &&
                ascii_lower(entry.id + " " + entry.name).find(needle) == std::string::npos)
                continue;
            hui::ui::ListItem item;
            item.title = entry.name;
            item.value = lang_value_for(entry);
            if (translation_lang_ == entry.id)
                item.tint = palette_.accent;
            if (!entry.bundled && file_exists(translation_pack_path(entry.file)))
                item.swatch = palette_.downloaded;
            item.tag = static_cast<int>(i);
            items.push_back(std::move(item));
            ++shown;
        }
    }
    if (!needle.empty() && shown == 0)
    {
        hui::ui::ListItem none;
        none.title = "No matches";
        none.subtitle = "Try different letters";
        none.tag = -2;
        items.push_back(std::move(none));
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
    // The resume verse is read BEFORE set_reciter: it stops the old stream
    // and zeroes the player's target, so surah()/ayah() answer 0 after it
    // (owner 2026-12-18: swapping reciters from the showcase stopped the
    // recitation — play(0,0) loads nothing). The Mushaf cursor never moves
    // behind the showcase, so there the resume rides the verse the
    // recitation is actually on.
    int surah = reading_.sura();
    int ayah = reading_.aya();
    if (screen_ == Screen::kShowcase && recitation_ != nullptr)
    {
        surah = recitation_->surah();
        ayah = recitation_->ayah();
    }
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
        recitation_->play(surah, ayah);
        prefetch_after(surah, ayah);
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

// Square on a language row: offer to delete its downloaded pack. The
// confirm dialog is modal (the frame loop handles it); bundled entries,
// rows with no file on disk and the row mid-download all refuse quietly.
void App::offer_language_pack_delete(std::size_t index, hui::ui::Feedback &feedback)
{
    if (index >= lang_entries_.size())
        return;
    const LangEntry &entry = lang_entries_[index];
    if (entry.bundled || !file_exists(translation_pack_path(entry.file)))
        return;
    if (lang_job_ == LangJob::kDownloading && lang_job_entry_ == entry.id)
        return; // the transfer in flight owns its file
    lang_delete_index_ = index;
    hui::ui::DialogContent content;
    content.icon = hui::ui::StatusKind::warning;
    content.title = "Delete the pack?";
    content.body =
        entry.name + " will be removed from this console. It can be downloaded again any time.";
    content.buttons = {{"Cancel", hui::ui::ButtonKind::secondary, false},
                       {"Delete", hui::ui::ButtonKind::primary, true}};
    content.default_button = 0;
    lang_delete_dialog_.open(content, feedback);
}

void App::delete_language_pack(std::size_t index, hui::ui::Feedback &feedback)
{
    if (index >= lang_entries_.size())
        return;
    const LangEntry &entry = lang_entries_[index];
    if (entry.bundled)
        return;
    const std::string path = translation_pack_path(entry.file);
    if (!file_exists(path))
        return;
    if (std::remove(path.c_str()) != 0)
    {
        hui::sys::log("[languages] delete of %s failed", entry.file.c_str());
        std::fflush(stdout);
        feedback.play(hui::audio::Cue::error);
        return;
    }
    hui::sys::log("[languages] deleted pack %s (%s)", entry.file.c_str(), entry.id.c_str());
    std::fflush(stdout);
    if (lang_job_failed_for_ == entry.id)
        lang_job_failed_for_.clear();
    if (translation_lang_ == entry.id)
    {
        // The deleted pack was the active translation: the strings fall
        // back to the bundled English exactly like a failed load would.
        db_.clear_translation_pack();
        translation_lang_ = "en.sahih";
        translation_lang_label_ = "English · Saheeh International";
        for (const LangEntry &bundled : lang_entries_)
        {
            if (bundled.bundled)
            {
                translation_lang_ = bundled.id;
                translation_lang_label_ = bundled.lang + " · " + bundled.name;
                break;
            }
        }
        persist_settings();
        sync_cjk_face();
        rebuild_settings();
        rebuild_quick();
    }
    rebuild_languages();
    // Focus lands on the selection, never on the row that was just deleted:
    // a stray Cross there re-selected the empty row and started downloading
    // the pack the player had just removed (observed 2026-12-16).
    focus_selection_or_language();
    feedback.play(hui::audio::Cue::select);
}

// "Downloaded audio: clear at launch" — removes every recitation cache. The
// active reciter's folder holds the streaming fragments too (they accumulate
// with every play), so it is always wiped; the other reciters' offline sets
// only exist when a bulk job touched them, and their cursor file is the
// gate — walking all fifteen folders at every launch would cost a second of
// stats for caches that usually aren't there. The player owns the wipe: it
// stops the reciter's jobs, suppresses their cursor writes and walks the
// files off the frame thread.
void App::purge_recitation_cache()
{
    if (recitation_ == nullptr)
        return;
    for (const Reciter &rec : reciters())
    {
        if (rec.id != reciter_id_)
        {
            int cursor = 0;
            if (recitation_->bulk_cursor_for(rec.id, &cursor) ==
                RecitationPlayer::BulkCursorState::kNone)
                continue;
        }
        recitation_->delete_reciter_audio(rec.id, bulk_verses());
    }
    hui::sys::log("[alquran] cleared the recitation caches");
    std::fflush(stdout);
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
                    // Cache the raw registry beside the store so the next
                    // launch's picker opens instantly and offline.
                    const std::string write_error = hui::save::write_atomic(lang_cache_path_, body);
                    if (!write_error.empty())
                        hui::sys::log("[languages] cache write failed: %s", write_error.c_str());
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
    lang_progress_.set_value(0.0f, true); // a fresh bar for the new download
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
                    // The row is found by tag: the section headers shift
                    // item indices away from registry indices.
                    const int row = lang_row_for(static_cast<int>(i));
                    if (row >= 0)
                        languages_.item(row).value = lang_value_for(lang_entries_[i]);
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
        lang_session_refreshed_ = true;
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

void App::set_logo_texture(std::uint32_t texture, int width, int height)
{
    logo_texture_ = texture;
    logo_w_ = width;
    logo_h_ = height;
}

// Pre-shape the next verse word by word (owner 2026-12-18: the whole-app
// hitch at every verse boundary was the switch frame shaping the new verse's
// words cold on both providers — a 160-210 ms frame). The shape caches are
// keyed per logical run, so two words per frame during the CURRENT verse's
// playback leave the switch frame a cache hit.
void App::preshape_next_verse()
{
    if (recitation_ == nullptr)
        return;
    const RecitationPlayer::State rstate = recitation_->state();
    if (rstate != RecitationPlayer::State::kPlaying && rstate != RecitationPlayer::State::kPaused &&
        rstate != RecitationPlayer::State::kLoading)
        return;
    int ns = recitation_->surah();
    int na = recitation_->ayah() + 1;
    const SurahInfo *cur = db_.surah(ns);
    if (cur != nullptr && na > cur->ayah_count)
    {
        ns += 1;
        na = 1;
    }
    if (ns > 114)
        return;
    if (ns != preshape_sura_ || na != preshape_aya_)
    {
        preshape_sura_ = ns;
        preshape_aya_ = na;
        preshape_word_ = 0;
        const AyahInfo *next = db_.ayah(ns, na);
        preshape_run_ = next != nullptr ? utf8_to_u32(next->arabic) : std::u32string();
    }
    std::size_t pos = preshape_word_;
    for (int k = 0; k < 2 && pos < preshape_run_.size(); ++k)
    {
        std::size_t end = pos;
        while (end < preshape_run_.size() && preshape_run_[end] != U' ')
            ++end;
        if (end > pos)
        {
            const std::u32string word = preshape_run_.substr(pos, end - pos);
            if (uthmani_ != nullptr)
                uthmani_->shaped(word);
            if (uthmani_showcase_ != nullptr)
                uthmani_showcase_->shaped(word);
        }
        pos = end + 1;
    }
    preshape_word_ = pos;
}

long long App::dbg_rec_lock_us() const
{
    return recitation_ != nullptr ? recitation_->dbg_lock_us_.load() : 0;
}

long long App::dbg_rec_total_us() const
{
    return recitation_ != nullptr ? recitation_->dbg_total_us_.load() : 0;
}

long long App::dbg_video_publish_us() const
{
    return showcase_video_.dbg_publish_us_.load();
}

long long App::dbg_video_draw_us() const
{
    return showcase_video_.dbg_draw_us_.load();
}

long long App::dbg_video_upload_us() const
{
    return showcase_video_.dbg_upload_us_.load();
}

void App::update(const hui::InputFrame &input, float dt, hui::ui::Feedback &feedback)
{
    using hui::Action;
    using hui::InputFrame;

    // The backdrop follows the screen: home loops the fish clip, Showcase
    // walks the catalog (show_showcase owns that), every other screen rests.
    sync_backdrop();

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

    // Verse-boundary pre-shape: the NEXT verse's words go into both shape
    // caches two at a time while this one plays, so the switch frame never
    // pays for HarfBuzz cold (owner 2026-12-18 whole-app hitch).
    const auto pre_t0 = std::chrono::steady_clock::now();
    preshape_next_verse();
    dbg_preshape_us_ = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now() - pre_t0)
                           .count();

    // The kit-driven update (owner 2026-12-20): once started, the job is a
    // modal — the bar downloads, the countdown closes the app, and the
    // helper posts the system notification once the title is gone. The kit's
    // worker thread does the work; this frame polls, drives the countdown
    // and takes the input, so the screen behind waits. Circle cancels while
    // the transfer runs or during the countdown (the helper throws its
    // staging away); nothing is changed on disk until the helper stages.
    if (update_job_active_)
    {
        self_update_poll(&update_job_, &update_status_);
        switch (update_status_.phase)
        {
        case SELF_UPDATE_READY:
            update_bar_.set_value(1.0f);
            update_countdown_ -= dt;
            if (input.is_pressed(Action::back) && !update_job_cancel_sent_)
            {
                update_job_cancel_sent_ = true;
                self_update_cancel(&update_job_);
            }
            else if (update_countdown_ <= 0.0f)
            {
                const bool applied = self_update_apply(&update_job_) == 1;
                if (applied)
                {
                    // The helper holds the go-ahead and waits for this title
                    // to disappear; the system notification follows.
                    hui::sys::log("[update] applied — closing the app for the helper");
                    (void)sceSystemServiceLoadExec("exit", nullptr);
                }
                // LoadExec returning means the title is still alive: report
                // it rather than leaving the user staring at a frozen modal.
                update_job_active_ = false;
                self_update_finish(&update_job_);
                show_update_error(applied ? "The app could not close for the update."
                                          : "The update helper stopped",
                                  feedback);
            }
            break;
        case SELF_UPDATE_FAILED:
            update_job_active_ = false;
            self_update_finish(&update_job_);
            show_update_error(update_status_.error[0] != '\0' ? std::string(update_status_.error)
                                                              : std::string("The update failed"),
                              feedback);
            break;
        case SELF_UPDATE_CANCELLED:
            update_job_active_ = false;
            self_update_finish(&update_job_);
            feedback.play(hui::audio::Cue::back);
            break;
        default:
            if (input.is_pressed(Action::back) && !update_job_cancel_sent_)
            {
                update_job_cancel_sent_ = true;
                self_update_cancel(&update_job_);
            }
            break;
        }
        if (update_status_.phase == SELF_UPDATE_DOWNLOADING ||
            update_status_.phase == SELF_UPDATE_UNPACKING)
        {
            update_bar_.set_value(update_status_.total > 0
                                      ? static_cast<float>(update_status_.done) /
                                            static_cast<float>(update_status_.total)
                                      : 0.0f);
        }
        update_bar_.update(dt);
        return;
    }

    // The startup offer: the check worker stopped at kUpdateAvailable, so a
    // newer release is waiting. Shown once per launch, never when the
    // prompt is suppressed.
    if (!update_offer_shown_ && !update_suppressed_ &&
        updater_.state() == UpdateManager::State::kUpdateAvailable)
    {
        update_offer_shown_ = true;
        hui::ui::DialogContent content;
        content.icon = hui::ui::StatusKind::info;
        content.title = "Update available";
        content.body = "Version " + updater_.available_tag() + " is newer than the installed " +
                       about_version_ + ".";
        content.buttons = {{"Update now", hui::ui::ButtonKind::primary, false},
                           {"Later", hui::ui::ButtonKind::secondary, false},
                           {"Do not update", hui::ui::ButtonKind::secondary, true}};
        content.default_button = 0;
        update_dialog_.open(content, feedback);
    }
    // Modal like the restart prompt: while it is open the screen behind
    // waits. "Update now" runs the full flow, whose kApplied prompt follows.
    if (update_dialog_.is_open())
    {
        const hui::ui::Event event = update_dialog_.handle(input, feedback);
        update_dialog_.update(dt);
        if (event == hui::ui::Event::activated)
        {
            const int choice = update_dialog_.choice();
            if (choice == 0)
                start_kit_update(feedback);
            else if (choice == 2)
            {
                update_suppressed_ = true;
                store_.set_setting("update_prompt_suppressed", "1");
                hui::sys::log("[update] startup offer suppressed by the user");
            }
            // Later (1) and the back-dismiss close for this launch only.
        }
        return;
    }
    update_dialog_.update(dt);

    // The kit's failure report: modal, one answer, then the Settings row is
    // again. The job is already finished by the time this opens.
    if (update_error_dialog_.is_open())
    {
        update_error_dialog_.handle(input, feedback);
        update_error_dialog_.update(dt);
        return;
    }
    update_error_dialog_.update(dt);

    // The language-pack delete confirm, opened by Square on the language
    // list. Modal the same way: the list behind waits for the answer.
    if (lang_delete_dialog_.is_open())
    {
        const hui::ui::Event event = lang_delete_dialog_.handle(input, feedback);
        lang_delete_dialog_.update(dt);
        if (event == hui::ui::Event::activated && lang_delete_dialog_.choice() == 1)
            delete_language_pack(lang_delete_index_, feedback);
        return;
    }
    lang_delete_dialog_.update(dt);

    // The reciter-audio delete confirm, opened by Triangle on the reciter
    // list or sheet. Modal the same way: the list behind waits for the
    // answer, and Delete stops the reciter's jobs before the walk.
    if (audio_delete_dialog_.is_open())
    {
        const hui::ui::Event event = audio_delete_dialog_.handle(input, feedback);
        audio_delete_dialog_.update(dt);
        if (event == hui::ui::Event::activated && audio_delete_dialog_.choice() == 1)
            delete_reciter_audio(audio_delete_index_, feedback);
        return;
    }
    audio_delete_dialog_.update(dt);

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
    if (theme_sheet_.visible())
        theme_sheet_.update(dt);
    poll_lang_job();
    // The languages screen's download bar follows the worker's byte counters;
    // update() eases the fill toward the target every frame.
    if (lang_job_ == LangJob::kDownloading)
    {
        const long long total = lang_job_total_.load(std::memory_order_relaxed);
        const long long got = lang_job_got_.load(std::memory_order_relaxed);
        lang_progress_.set_value(total > 0 ? static_cast<float>(got) / static_cast<float>(total)
                                           : 0.0f);
    }
    lang_progress_.update(dt);
    // The offline audio download's bar and the picker's live percent ride
    // the same frame thread (see poll_bulk).
    poll_bulk(dt);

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
            case 4:
                show_showcase();
                feedback.play(hui::audio::Cue::open);
                break;
            case 5:
                show_settings();
                feedback.play(hui::audio::Cue::open);
                break;
            case 6:
                // Quit lives on the main menu: leave the app. The O button
                // no longer quits anywhere.
                hui::sys::quit(); // [[noreturn]]
            default:
                feedback.play(hui::audio::Cue::error);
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
        // LT/RT fast-scrolls the chapter list (owner 2026-12-16: "browsing
        // the chapters ... takes a while if I want to choose one at the
        // end"): a fresh press steps one chapter at once, and holding keeps
        // stepping until the trigger is released.
        const bool trigger_down = input.is_held(Action::jump_next);
        const bool trigger_up = input.is_held(Action::jump_prev);
        const int scroll_dir = trigger_down == trigger_up ? 0 : (trigger_down ? 1 : -1);
        if (scroll_dir == 0)
            surah_scroll_dir_ = 0;
        else
        {
            if (scroll_dir != surah_scroll_dir_)
            {
                surah_scroll_dir_ = scroll_dir;
                surah_scroll_timer_ = kSurahScrollRepeat;
                scroll_surah_list(scroll_dir);
            }
            surah_scroll_timer_ -= dt;
            while (surah_scroll_timer_ <= 0.0f)
            {
                surah_scroll_timer_ += kSurahScrollRepeat;
                scroll_surah_list(scroll_dir);
            }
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
                show_themes();
                feedback.play(hui::audio::Cue::open);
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
            case 6:
                // About: credits and version only — no options behind it,
                // so Cross does nothing, and the error cue would only
                // suggest a fault.
                break;
            case 7:
                // The kit flow (owner 2026-12-20): an offer already found
                // starts the helper job straight away; otherwise re-check,
                // and the offer dialog appears when the check lands. A
                // manual check re-enables the startup offer: "Do not
                // update" silences the popup, not the wish to update again
                // later.
                if (updater_.state() == UpdateManager::State::kUpdateAvailable)
                    start_kit_update(feedback);
                else
                {
                    update_offer_shown_ = false;
                    if (update_suppressed_)
                    {
                        update_suppressed_ = false;
                        store_.set_setting("update_prompt_suppressed", "0");
                    }
                    updater_.check();
                }
                feedback.play(hui::audio::Cue::open);
                break;
            case 8:
                // "Downloaded audio": keep the recitation cache between
                // sessions (the default), or clear it at launch so the
                // fragments never linger on the console.
                audio_keep_cache_ = !audio_keep_cache_;
                persist_settings();
                rebuild_settings();
                feedback.play(hui::audio::Cue::toggle);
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
        // Square toggles the focused reciter's offline download (owner
        // 2026-12-16): queue the whole verse set in the background, or stop
        // a running/queued job — the queue spans reciters, so every row
        // takes it. Triangle offers to delete that reciter's downloaded
        // audio; rows that never held one refuse quietly.
        if (event == hui::ui::Event::none && input.is_pressed(Action::west))
        {
            const int tag = tag_of(reciters_.item(reciters_.focus()));
            if (tag >= 0)
                toggle_bulk_download(static_cast<std::size_t>(tag), feedback);
            else
                feedback.play(hui::audio::Cue::error);
        }
        if (event == hui::ui::Event::none && input.is_pressed(Action::north))
        {
            const int tag = tag_of(reciters_.item(reciters_.focus()));
            if (tag >= 0)
                offer_reciter_audio_delete(static_cast<std::size_t>(tag), feedback);
        }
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
        // The touchpad click toggles the quick filter: the keyboard takes
        // the letters and the list refilters on every keystroke.
        if (input.is_pressed(Action::touch))
        {
            // Remember the focused entry so turning the filter off lands
            // back on it, not on whatever row shares its old index.
            const int keep = lang_search_active_ ? tag_of(languages_.item(languages_.focus())) : -1;
            lang_search_active_ = !lang_search_active_;
            lang_filter_.clear();
            lang_search_kb_.set_active(lang_search_active_);
            if (lang_search_active_)
                lang_search_kb_.enter();
            languages_.set_bounds(lang_search_active_
                                      ? hui::gfx::Rect{kSafeMargin, 300.0f, 820.0f, 306.0f}
                                      : hui::gfx::Rect{kSafeMargin, 260.0f, 820.0f, 700.0f});
            rebuild_languages();
            if (!lang_search_active_)
                refocus_language(keep);
            feedback.play(hui::audio::Cue::open);
            languages_.update(dt);
            lang_search_kb_.update(dt);
            if (recitation_ != nullptr)
                recitation_->update(dt);
            break;
        }
        hui::ui::Event event = hui::ui::Event::none;
        if (lang_search_active_)
        {
            // The keyboard eats the letters (and Circle, and Square as
            // backspace); everything else — Cross above all — falls through
            // to the list, so a filtered row still selects.
            event = lang_search_kb_.handle(input, feedback);
            if (event == hui::ui::Event::cancelled)
            {
                // Circle closes the filter first, the screen second. The
                // focused entry survives the rebuild: remember its registry
                // index and re-focus it in the restored full list, so the
                // selection stays on what was searched instead of snapping
                // back to whatever row shared the old (filtered) index.
                const int keep = tag_of(languages_.item(languages_.focus()));
                lang_search_active_ = false;
                lang_filter_.clear();
                lang_search_kb_.set_active(false);
                languages_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
                rebuild_languages();
                refocus_language(keep);
                languages_.update(dt);
                lang_search_kb_.update(dt);
                if (recitation_ != nullptr)
                    recitation_->update(dt);
                break;
            }
            if (event == hui::ui::Event::none)
                event = languages_.handle(input, feedback);
        }
        else
            event = languages_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            const int tag = tag_of(languages_.item(languages_.focus()));
            if (tag == -2)
            {
                // The "no matches" row: drop the filter, show everything,
                // and land on the selection (there is no searched row to
                // keep).
                lang_search_active_ = false;
                lang_filter_.clear();
                lang_search_kb_.set_active(false);
                languages_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
                rebuild_languages();
                focus_selection_or_language();
            }
            else if (tag <= kLangRowTagBase)
            {
                // A language row: Cross opens that language's packs (owner
                // 2026-12-16: "where i click english then it would go into
                // the english selection").
                enter_language_level(languages_.item(languages_.focus()).title);
                languages_.set_bounds({kSafeMargin, 260.0f, 820.0f, 700.0f});
                feedback.play(hui::audio::Cue::open);
            }
            else if (tag < 0)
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
        {
            // Circle at the pack level steps back out to the language list;
            // at the language list it leaves the picker, as before.
            if (lang_level_ == 1)
            {
                leave_language_level();
                feedback.play(hui::audio::Cue::open);
            }
            else
                leave_picker(feedback);
        }
        else if (!lang_search_active_ && input.is_pressed(Action::west))
        {
            // Square offers to delete the focused row's downloaded pack;
            // the confirm dialog (modal, handled in the frame loop) guards
            // the actual removal. Bundled and mid-download rows refuse.
            // While the filter is open, Square is the keyboard's backspace.
            const int tag = tag_of(languages_.item(languages_.focus()));
            if (tag >= 0)
                offer_language_pack_delete(static_cast<std::size_t>(tag), feedback);
        }
        languages_.update(dt);
        lang_search_kb_.update(dt);
        if (recitation_ != nullptr)
            recitation_->update(dt);
        break;
    }
    case Screen::kThemes:
    {
        const hui::ui::Event event = themes_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            const int tag = tag_of(themes_.item(themes_.focus()));
            if (tag < 0)
            {
                // The Custom row: the colour editor.
                show_theme_custom();
                feedback.play(hui::audio::Cue::open);
            }
            else
            {
                select_theme(theme_presets()[static_cast<std::size_t>(tag)].id);
                feedback.play(hui::audio::Cue::toggle);
            }
        }
        else if (event == hui::ui::Event::cancelled)
            leave_picker(feedback);
        themes_.update(dt);
        // The recitation keeps playing behind the picker.
        if (recitation_ != nullptr)
            recitation_->update(dt);
        break;
    }
    case Screen::kThemeCustom:
    {
        // Left/Right walks the focused row's swatches; holding keeps
        // walking. Cross does the same on the focused row, so one button
        // can paint the whole app.
        int dir = 0;
        if (input.is_pressed(Action::left))
            dir = -1;
        else if (input.is_pressed(Action::right))
            dir = 1;
        else if (input.is_held(Action::left) || input.is_held(Action::right))
        {
            theme_color_timer_ -= dt;
            if (theme_color_timer_ <= 0.0f)
            {
                dir = input.is_held(Action::left) ? -1 : 1;
                theme_color_timer_ = 0.14f;
            }
        }
        else
            theme_color_timer_ = 0.22f;
        if (dir != 0)
        {
            cycle_custom_color(dir);
            feedback.play(hui::audio::Cue::slider);
        }
        const hui::ui::Event event = theme_custom_.handle(input, feedback);
        if (event == hui::ui::Event::activated)
        {
            cycle_custom_color(1);
            feedback.play(hui::audio::Cue::slider);
        }
        else if (event == hui::ui::Event::cancelled)
        {
            // Back to the theme list: the Custom row now carries its own
            // colours — and, if it was tweaked, the Selected mark.
            custom_slot_ = std::clamp(theme_custom_.focus(), 0, 3);
            screen_ = Screen::kThemes;
            rebuild_themes();
            themes_.set_active(true);
            themes_.set_focus(selected_theme_row());
            feedback.play(hui::audio::Cue::back);
        }
        theme_custom_.update(dt);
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
            else if (pending_picker_ == PendingPicker::kLanguages)
                open_lang_sheet(feedback);
            else
                open_theme_sheet(feedback);
            pending_picker_ = PendingPicker::kNone;
        }
        // The custom editor queued behind the theme sheet: once the drawer
        // has finished closing, the two never overlap.
        if (theme_custom_pending_ && !theme_sheet_.visible())
        {
            theme_custom_pending_ = false;
            show_theme_custom();
        }
        // An open picker sheet takes every input the way the quick menu
        // does: Circle (or a pick that lands) closes it back to the Mushaf,
        // everything else goes to the list inside.
        if (reciter_sheet_.is_open() || lang_sheet_.is_open() || theme_sheet_.is_open())
        {
            const bool reciter = reciter_sheet_.is_open();
            const bool theme = theme_sheet_.is_open();
            hui::ui::Sheet &sheet = reciter ? reciter_sheet_ : (theme ? theme_sheet_ : lang_sheet_);
            hui::ui::ListView &list = reciter ? reciters_ : (theme ? themes_ : languages_);
            // The language sheet carries the standalone screen's quick
            // filter (owner 2026-12-16): the touchpad click toggles the
            // on-screen keyboard, the letters narrow the list live, and
            // Circle closes the filter first and the sheet second.
            if (!reciter && !theme && input.is_pressed(Action::touch))
            {
                const int keep = lang_search_active_ ? tag_of(list.item(list.focus())) : -1;
                lang_search_active_ = !lang_search_active_;
                lang_filter_.clear();
                lang_search_kb_.set_active(lang_search_active_);
                if (lang_search_active_)
                    lang_search_kb_.enter();
                // The keyboard sits at the screen's foot: while it is up the
                // sheet's list narrows to the rows above it, the way the
                // standalone screen's filtered list does.
                const hui::gfx::Rect full = sheet.content_rect();
                list.set_bounds(lang_search_active_ ? hui::gfx::Rect{full.x, full.y, full.w,
                                                                     kLangFilterListBottom - full.y}
                                                    : full);
                rebuild_languages();
                if (!lang_search_active_)
                    refocus_language(keep);
                feedback.play(hui::audio::Cue::open);
                list.update(dt);
                if (recitation_ != nullptr)
                    recitation_->update(dt);
                reading_.update(dt);
                break;
            }
            hui::ui::Event event = hui::ui::Event::none;
            hui::ui::Event sheet_event = hui::ui::Event::none;
            if (!reciter && lang_search_active_)
            {
                // The keyboard eats the letters (and Circle as the
                // close-filter cancel); everything else — Cross above all —
                // falls through to the sheet and the list, so a filtered row
                // still selects.
                event = lang_search_kb_.handle(input, feedback);
                if (event == hui::ui::Event::cancelled)
                {
                    // Circle closed the FILTER: restore the full list and
                    // re-focus the entry the reader had, by its registry
                    // index, exactly as the standalone screen does.
                    const int keep = tag_of(list.item(list.focus()));
                    lang_search_active_ = false;
                    lang_filter_.clear();
                    lang_search_kb_.set_active(false);
                    list.set_bounds(sheet.content_rect());
                    rebuild_languages();
                    refocus_language(keep);
                    feedback.play(hui::audio::Cue::open);
                    list.update(dt);
                    if (recitation_ != nullptr)
                        recitation_->update(dt);
                    reading_.update(dt);
                    break;
                }
            }
            // Circle at the pack level steps back out to the language list —
            // the sheet stays open; its own cancel would close it.
            if (!reciter && !theme && lang_level_ == 1 && !lang_search_active_ &&
                event == hui::ui::Event::none && input.is_pressed(Action::back))
            {
                leave_language_level();
                list.set_bounds(sheet.content_rect());
                feedback.play(hui::audio::Cue::open);
                list.update(dt);
                if (recitation_ != nullptr)
                    recitation_->update(dt);
                reading_.update(dt);
                break;
            }
            if (event == hui::ui::Event::none)
            {
                sheet_event = sheet.handle(input, feedback);
                if (sheet_event == hui::ui::Event::none)
                    event = list.handle(input, feedback);
            }
            // Square on the language sheet offers to delete the focused
            // pack, the same route the standalone screen takes; the confirm
            // dialog (modal in the frame loop) guards the removal.
            if (!reciter && !theme && !lang_search_active_ && event == hui::ui::Event::none &&
                input.is_pressed(Action::west))
            {
                const int tag = tag_of(list.item(list.focus()));
                if (tag >= 0)
                    offer_language_pack_delete(static_cast<std::size_t>(tag), feedback);
            }
            // Square on the reciter sheet toggles that reciter's offline
            // download and Triangle offers its delete — the same routes the
            // standalone screen takes, on any row.
            if (reciter && event == hui::ui::Event::none && input.is_pressed(Action::west))
            {
                const int tag = tag_of(list.item(list.focus()));
                if (tag >= 0)
                    toggle_bulk_download(static_cast<std::size_t>(tag), feedback);
                else
                    feedback.play(hui::audio::Cue::error);
            }
            if (reciter && event == hui::ui::Event::none && input.is_pressed(Action::north))
            {
                const int tag = tag_of(list.item(list.focus()));
                if (tag >= 0)
                    offer_reciter_audio_delete(static_cast<std::size_t>(tag), feedback);
            }
            // The theme sheet paints live: every step applies the theme under
            // the focus, so the Mushaf behind the drawer shows each appearance
            // on the real Quran view before the reader keeps it (owner
            // 2026-12-17: "the actual live quran view is kept").
            if (theme && event == hui::ui::Event::moved)
            {
                const int tag = tag_of(list.item(list.focus()));
                if (tag >= 0)
                    select_theme(theme_presets()[static_cast<std::size_t>(tag)].id);
            }
            // The sheet closed itself on back (or the list refused one):
            // the list stops owning the focus.
            if ((sheet_event == hui::ui::Event::cancelled || event == hui::ui::Event::cancelled) &&
                event != hui::ui::Event::activated)
            {
                if (reciter)
                    reciters_.set_active(false);
                else if (theme)
                {
                    // Circle is the cancel: the walk painted the theme the
                    // reader stopped on — put back the one the sheet opened
                    // with, the way the reciter sheet keeps its pick.
                    select_theme(theme_sheet_return_id_);
                    themes_.set_active(false);
                }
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
                else if (theme)
                {
                    const int tag = tag_of(list.item(list.focus()));
                    if (tag < 0)
                    {
                        // The Custom row: the colour editor takes over once
                        // the drawer has finished closing.
                        close_theme_sheet(feedback);
                        theme_custom_pending_ = true;
                    }
                    else
                        // A preset row: the walk already applied it — keep.
                        close_theme_sheet(feedback);
                    feedback.play(hui::audio::Cue::open);
                }
                else
                {
                    const int tag = tag_of(list.item(list.focus()));
                    if (tag == -2)
                    {
                        // The "no matches" row: drop the filter and show
                        // everything again — there is no searched row to
                        // keep.
                        lang_search_active_ = false;
                        lang_filter_.clear();
                        lang_search_kb_.set_active(false);
                        list.set_bounds(sheet.content_rect());
                        rebuild_languages();
                        focus_selection_or_language();
                        feedback.play(hui::audio::Cue::open);
                    }
                    else if (tag <= kLangRowTagBase)
                    {
                        // A language row: Cross opens that language's packs.
                        enter_language_level(list.item(list.focus()).title);
                        list.set_bounds(sheet.content_rect());
                        feedback.play(hui::audio::Cue::open);
                    }
                    else if (tag < 0)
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
    case Screen::kShowcase:
    {
        // The reciter sheet floats over the showcase the way it floats over
        // the Mushaf (owner 2026-12-18): R3 slides the list in from the
        // right, an open drawer takes every input, and the recitation keeps
        // ticking behind it as it does on every other screen.
        if (reciter_sheet_.is_open())
        {
            hui::ui::Event sheet_event = reciter_sheet_.handle(input, feedback);
            hui::ui::Event event = hui::ui::Event::none;
            if (sheet_event == hui::ui::Event::none)
                event = reciters_.handle(input, feedback);
            if (event == hui::ui::Event::activated)
            {
                const int index = tag_of(reciters_.item(reciters_.focus()));
                select_reciter(static_cast<std::size_t>(index >= 0 ? index : 0));
                feedback.play(hui::audio::Cue::open);
                close_reciter_sheet(feedback);
            }
            else if ((sheet_event == hui::ui::Event::cancelled ||
                      event == hui::ui::Event::cancelled) &&
                     event != hui::ui::Event::activated)
            {
                // Circle closed the sheet: the list stops owning the focus.
                reciters_.set_active(false);
            }
            reciters_.update(dt);
            if (recitation_ != nullptr)
                recitation_->update(dt);
            break;
        }
        // The gate timer and the bar tick every frame (owner 2026-12-18):
        // the bar drains with the clip's bring-up; the gate gives up after
        // kShowcaseGateSeconds so a dead catalog never strands the screen.
        if (!showcase_video_seen_)
            showcase_load_s_ += dt;
        showcase_bar_.update(dt);
        // The recitation keeps ticking underneath everything, lock or no
        // lock: the verse the highlight follows must keep advancing.
        if (recitation_ != nullptr)
            recitation_->update(dt);
        // The internet notice (owner 2026-12-22): the probe verdict is the
        // trigger. The Showcase backdrop streams from the catalog and the
        // recitation streams from the probe host, so a confirmed-offline
        // probe means the screen can't carry on — inform now, resume on the
        // offline->online edge below; the recitation's own state adapts the
        // banner's wording in draw(). NOTE: clip_ready() is deliberately NOT
        // part of this condition — it is the loading-gate flag, true for a
        // clip's whole life and only cleared when the NEXT clip starts, which
        // never happens while the link is down; gating on it (the first cut)
        // froze the notice off entirely. The frame thread only reads atomics.
        const ConnectivityProbe::Verdict verdict = connectivity_.verdict();
        showcase_video_paused_ = connectivity_.offline();
        // The offline -> online edge is the resume moment (owner: "when the
        // internet connection is picked up it let it resume"): nudge both
        // players — the recitation's kError retry rides an immediate play()
        // (the 60 s cooldown would otherwise sit out the notice), and the
        // backdrop worker wakes from its cooldown through request_resume().
        // Gated on the verdict transition, not the banner state, so a backdrop
        // that came ready mid-outage still gets its nudge; the toast only when
        // the notice had been up.
        if (showcase_probe_prev_ == ConnectivityProbe::Verdict::kOffline &&
            verdict == ConnectivityProbe::Verdict::kOnline)
        {
            if (showcase_notice_prev_)
                showcase_restored_s_ = kShowcaseRestoredSeconds;
            if (recitation_ != nullptr &&
                recitation_->state() == RecitationPlayer::State::kError)
                recitation_->play(showcase_sura_, showcase_aya_);
            showcase_video_.request_resume();
        }
        showcase_probe_prev_ = verdict;
        showcase_notice_prev_ = showcase_video_paused_;
        if (showcase_restored_s_ > 0.0f)
            showcase_restored_s_ -= dt;
        // Triangle lock (owner 2026-12-18): a tap locks the screen — every
        // button dead but the Triangle hold that releases it after one
        // second. The hold counts from the lock itself, so one long press
        // locks and then unlocks; a tap stays locked until the hold.
        if (showcase_locked_)
        {
            // Any pad press (or the Triangle hold itself) re-arms the unlock
            // hint for a few seconds (owner 2026-12-18): the locked display
            // stays clean otherwise, but a button that does nothing should
            // still tell the owner how to get out.
            const bool pressed_any =
                input.is_pressed(Action::up) || input.is_pressed(Action::down) ||
                input.is_pressed(Action::left) || input.is_pressed(Action::right) ||
                input.is_pressed(Action::confirm) || input.is_pressed(Action::back) ||
                input.is_pressed(Action::north) || input.is_pressed(Action::west) ||
                input.is_pressed(Action::page_prev) || input.is_pressed(Action::page_next) ||
                input.is_pressed(Action::menu) || input.is_pressed(Action::r3);
            if (pressed_any || input.is_held(Action::north))
                showcase_lock_hint_s_ = kShowcaseLockHintSeconds;
            else if (showcase_lock_hint_s_ > 0.0f)
                showcase_lock_hint_s_ -= dt;
            if (input.is_held(Action::north))
            {
                showcase_lock_hold_ += dt;
                if (showcase_lock_hold_ >= kShowcaseUnlockSeconds)
                {
                    showcase_locked_ = false;
                    showcase_lock_hold_ = 0.0f;
                    showcase_lock_hint_s_ = 0.0f;
                    feedback.play(hui::audio::Cue::toggle);
                }
            }
            else
            {
                showcase_lock_hold_ = 0.0f;
            }
            break;
        }
        if (input.is_pressed(Action::north))
        {
            showcase_locked_ = true;
            showcase_lock_hold_ = 0.0f;
            feedback.play(hui::audio::Cue::toggle);
            break;
        }
        // R3 slides the reciter list in from the right, the way the Mushaf
        // and the quick menu open it (owner 2026-12-18).
        if (input.is_pressed(Action::r3))
        {
            open_reciter_sheet(feedback);
            feedback.play(hui::audio::Cue::open);
            break;
        }
        // Cross plays or pauses the cursor verse; the recitation keeps
        // advancing on its own, and the overlay follows it through
        // advance_recitation's showcase branch (the Mushaf never moves).
        if (recitation_ != nullptr)
        {
            if (input.is_pressed(Action::confirm))
            {
                recitation_->toggle(showcase_sura_, showcase_aya_);
                feedback.play(hui::audio::Cue::toggle);
            }
        }
        // L1/R1 step a verse (owner 2026-12-18: the bumpers, not the
        // triggers), clamped at the ends of the mushaf.
        if (input.is_pressed(Action::page_prev))
        {
            showcase_step(-1);
            feedback.play(hui::audio::Cue::tick);
        }
        if (input.is_pressed(Action::page_next))
        {
            showcase_step(1);
            feedback.play(hui::audio::Cue::tick);
        }
        // Square toggles the translation under the verse (owner's spec:
        // shown by default, hideable), persisted like the other settings.
        if (input.is_pressed(Action::west))
        {
            showcase_translation_ = !showcase_translation_;
            store_.set_setting("showcase_translation", showcase_translation_ ? "1" : "0");
            feedback.play(hui::audio::Cue::toggle);
        }
        if (input.is_pressed(Action::back))
        {
            // Leaving stops the recitation — the home screen does not tick
            // the player, so a running verse would stall mid-air. The video
            // backdrop stops with it (the worker parks at its next boundary),
            // and the internet probe disarms with the screen (owner 2026-12-22).
            if (recitation_ != nullptr)
                recitation_->stop();
            showcase_video_.stop();
            connectivity_.stop();
            screen_ = Screen::kHome;
            rebuild_home();
            home_.set_active(true);
            home_.set_focus(0);
            home_.enter();
            feedback.play(hui::audio::Cue::back);
        }
        break;
    }
    }

    // Options on any list screen opens the settings; on the reading screen
    // the case above opened the quick-settings sheet instead. The showcase
    // keeps Options to itself: detouring to Settings would leave a running
    // recitation unticked (Settings does not advance it), stalling the verse.
    if (screen_ != Screen::kReading && screen_ != Screen::kSettings && screen_ != Screen::kSearch &&
        screen_ != Screen::kShowcase && input.is_pressed(Action::menu))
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
        // The fish backdrop (owner 2026-12-19) sits behind everything: the
        // quad goes in first, the logo/title/list/hints ride on top.
        showcase_video_.draw(list);
        // One display title, risen and faded in over the first moments after
        // launch; `time` is seconds since the frame loop started. Gold in
        // both scripts (owner 2026-12-18: the plain white face read dull
        // next to the Showcase) — the same stamp the chapter names wear,
        // the Arabic word for Quran beside the Latin name.
        const float t = std::clamp(time / 0.7f, 0.0f, 1.0f);
        const float ease = 1.0f - std::pow(1.0f - t, 3.0f); // ease-out cubic
        if (logo_texture_ != 0 && logo_w_ > 0 && logo_h_ > 0)
        {
            // Logo card in the title band (owner 2026-12-18): the bundled
            // mark takes the place of the text title. The band ends where
            // the home list starts (y=320), so the card fits inside it.
            const float lh = 256.0f;
            const float lw = lh * static_cast<float>(logo_w_) / static_cast<float>(logo_h_);
            list.image(logo_texture_, {kSafeMargin, 48.0f, lw, lh}, {0.0f, 0.0f, 1.0f, 1.0f},
                       hui::gfx::Color::rgb(0xffffff, ease));
        }
        else
        {
            const hui::gfx::Color gold = palette_.showcase_arabic.with_alpha(ease);
            const float title_y = 196.0f + (1.0f - ease) * 28.0f;
            draw_gold_text(list, fonts_->display, "Noble Quran", kSafeMargin, title_y, 76.0f,
                           hui::gfx::Align::left, gold, ease);
            const hui::ui::FontRef &title_ar_face =
                showcase_font_ != nullptr ? *showcase_font_ : fonts_->regular;
            const float latin_w = fonts_->display.font->measure("Noble Quran", 76.0f);
            draw_gold_text(list, title_ar_face, "القرآن", kSafeMargin + latin_w + 36.0f, title_y,
                           80.0f, hui::gfx::Align::left, gold, ease);
        }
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
        if (screen_ == Screen::kBookmarks)
            // Bookmarks explains where verses come from, not this screen's
            // buttons — it stays prose; the other two get glyph legends.
            hui::ui::text(list, fonts_->regular, "Verses saved with Square while reading",
                          kSafeMargin, 200.0f, 21.0f, palette_.text_muted);
        else if (screen_ == Screen::kSurahs)
        {
            // The chapter list carries the LT/RT fast scroll, so the legend
            // teaches it (owner 2026-12-16: "add to legend").
            static const hui::ui::Hint kHints[] = {
                {hui::ui::Button::cross, "Open"},
                {hui::ui::Button::l2, "Up"},
                {hui::ui::Button::r2, "Down"},
                {hui::ui::Button::circle, "Back"},
            };
            draw_button_hints(canvas, {0.0f, 175.0f, 1920.0f, 64.0f}, kHints, 4);
        }
        else
        {
            static const hui::ui::Hint kHints[] = {
                {hui::ui::Button::cross, "Open"},
                {hui::ui::Button::circle, "Back"},
            };
            draw_button_hints(canvas, {0.0f, 175.0f, 1920.0f, 64.0f}, kHints, 2);
        }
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
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Change"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, {0.0f, 175.0f, 1920.0f, 64.0f}, kHints, 2);
        settings_.draw(canvas);
        break;
    }
    case Screen::kReciters:
    {
        hui::ui::text(list, fonts_->semibold, "Reciter", kSafeMargin, 160.0f, 44.0f, palette_.text);
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Select"},
            {hui::ui::Button::square, "Download"},
            {hui::ui::Button::triangle, "Delete audio"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, {0.0f, 175.0f, 1920.0f, 64.0f}, kHints, 4);
        reciters_.draw(canvas);
        break;
    }
    case Screen::kLanguages:
    {
        // At the pack level the title names the language being browsed.
        const std::string title = lang_level_ == 1 && !lang_browse_lang_.empty()
                                      ? lang_browse_lang_ + " translations"
                                      : "Translation language";
        hui::ui::text(list, fonts_->semibold, title.c_str(), kSafeMargin, 160.0f, 44.0f,
                      palette_.text);
        if (lang_search_active_)
        {
            // The filter prompt: the letters typed so far, or a hint before
            // the first keystroke.
            hui::ui::text(list, fonts_->regular,
                          lang_filter_.empty() ? "Type to filter…" : lang_filter_, kSafeMargin,
                          244.0f, 26.0f,
                          lang_filter_.empty() ? palette_.text_muted : palette_.text);
        }
        else if (lang_job_ == LangJob::kDownloading)
        {
            // The download bar takes the legend band while a pack is in
            // flight (owner 2026-12-16: "show a download progress bar"); the
            // hints return when it lands.
            lang_progress_.set_bounds({kSafeMargin, 180.0f, 820.0f, 52.0f});
            lang_progress_.draw(canvas);
        }
        else
        {
            // The button legend as glyphs, not prose (owner 2026-12-16:
            // "they need to have images of the buttons").
            static const hui::ui::Hint kHints[] = {
                {hui::ui::Button::cross, "Select"},
                {hui::ui::Button::square, "Delete"},
                {hui::ui::Button::circle, "Back"},
                {hui::ui::Button::touchpad, "Search"},
            };
            draw_button_hints(canvas, {0.0f, 175.0f, 1920.0f, 64.0f}, kHints, 4);
        }
        languages_.draw(canvas);
        if (lang_search_active_)
            lang_search_kb_.draw(canvas);
        break;
    }
    case Screen::kThemes:
    {
        hui::ui::text(list, fonts_->semibold, "Theme", kSafeMargin, 160.0f, 44.0f, palette_.text);
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Choose"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, {0.0f, 175.0f, 1920.0f, 64.0f}, kHints, 2);
        themes_.draw(canvas);
        // The live preview on the right: a slice of the Mushaf in the colours
        // of the row under the focus, so walking the list shows every theme
        // on real Quran content before Cross applies it (owner 2026-12-17:
        // "display it on the right side with the quran view ... rather come
        // back out of the themes then viewing").
        const int tag = tag_of(themes_.item(themes_.focus()));
        if (tag >= 0)
        {
            const ThemeDef *def =
                find_theme_preset(theme_presets()[static_cast<std::size_t>(tag)].id);
            draw_theme_preview(canvas, def != nullptr ? def->palette : palette_);
        }
        else
            draw_theme_preview(canvas, custom_reading_palette(custom_theme_));
        break;
    }
    case Screen::kThemeCustom:
    {
        hui::ui::text(list, fonts_->semibold, "Custom theme", kSafeMargin, 160.0f, 44.0f,
                      palette_.text);
        hui::ui::text(list, fonts_->regular, "Left and right paint the focused row", kSafeMargin,
                      210.0f, 22.0f, palette_.text_muted);
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Change"},
            {hui::ui::Button::circle, "Back"},
        };
        draw_button_hints(canvas, {0.0f, 175.0f, 1920.0f, 64.0f}, kHints, 2);
        theme_custom_.draw(canvas);
        draw_theme_preview(canvas, palette_);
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
        // The offline download's viewer (owner 2026-12-16: "user should be
        // able to read the quran/stream audio while the download is taking
        // place"): a slim bar in the free strip under the Mushaf while the
        // bulk job runs, and the numbers ride the badge line. Nothing here
        // touches the reader or the player — both carry on underneath.
        const bool bulk_running =
            recitation_ != nullptr &&
            recitation_->bulk_state() == RecitationPlayer::BulkState::kRunning;
        if (bulk_running)
        {
            audio_bulk_progress_.set_bounds(
                {kSafeMargin, 1010.0f, 1920.0f - 2.0f * kSafeMargin, 12.0f});
            audio_bulk_progress_.draw(canvas);
        }
        std::string badge;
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
            badge = state_label;
            badge += "  ·  " + to_text(recitation_->surah()) + ":" + to_text(recitation_->ayah());
            if (recitation_->repeat() == RecitationPlayer::Repeat::kAyah)
                badge += "  ·  repeat ayah";
            else if (recitation_->repeat() == RecitationPlayer::Repeat::kSurah)
                badge += "  ·  repeat surah";
        }
        if (bulk_running)
        {
            const int total = recitation_->bulk_total();
            const int done = recitation_->bulk_done();
            std::string offline =
                "Offline audio  " + std::to_string(done) + "/" + std::to_string(total);
            if (total > 0)
                offline += "  ·  " + std::to_string(done * 100 / total) + "%";
            const int queued = recitation_->bulk_queued_count();
            if (queued > 0)
                offline += "  ·  " + std::to_string(queued) + " more queued";
            badge = badge.empty() ? std::move(offline) : badge + "  ·  " + offline;
        }
        if (!badge.empty())
            hui::ui::text(list_, fonts_->regular, badge.c_str(), kSafeMargin, 1064.0f, 19.0f,
                          palette_.text_muted);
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
    case Screen::kShowcase:
    {
        // The showcase (owner 2026-12-17, reworked 2026-12-18): one verse at
        // a time, recited, over the streaming video backdrop. The entry gate:
        // nothing but the loading bar until the clip's first frame is ready
        // (or the gate times out, so a dead catalog never strands the screen).
        // After the first frame the same bar rides the foot as the between-
        // clips transition, draining with the next clip's bring-up.
        const bool video_ready = showcase_video_.clip_ready();
        if (video_ready)
            showcase_video_seen_ = true;
        // A confirmed-offline probe breaks the gate early (owner 2026-12-22):
        // the verse + notice carry over the gradient instead of a loading bar
        // pointing at a dead network; the worker keeps trying, so a link that
        // comes back mid-visit still brings the video.
        if (showcase_video_ok_ && !showcase_video_seen_ && showcase_load_s_ < kShowcaseGateSeconds &&
            !connectivity_.offline())
        {
            draw_showcase_loading_bar(canvas, 540.0f);
            hui::ui::text(list, fonts_->regular, "Loading background", 960.0f, 588.0f, 24.0f,
                          palette_.text_muted, hui::gfx::Align::center);
            break;
        }
        // While the notice claims the background is paused, the quad stays
        // down: the frozen last frame reads as a crash (owner-plan 2026-12-22
        // recommendation), so the themed gradient carries instead. Skipping
        // the draw is ring-safe — reading_slot_ stays free, so the worker's
        // publishes never block on the guard.
        if (!showcase_video_paused_)
            showcase_video_.draw(list);
        const AyahInfo *verse = db_.ayah(showcase_sura_, showcase_aya_);
        const SurahInfo *surah = db_.surah(showcase_sura_);
        // The Quran face: Amiri through its own provider when the face loaded
        // (owner 2026-12-18), the shared Hafs stack otherwise.
        const hui::ui::FontRef &quran_font =
            showcase_font_ != nullptr ? *showcase_font_ : fonts_->regular;
        const hui::gfx::Font *quran_face = quran_font.font;
        if (verse != nullptr)
        {
            // Word-level highlight (owner 2026-12-18): the Mushaf's own
            // pipeline — measured spans when the sync pack carries the verse,
            // the duration-weighted estimate otherwise.
            const RecitationPlayer::State rstate =
                recitation_ != nullptr ? recitation_->state() : RecitationPlayer::State::kIdle;
            const bool live = rstate == RecitationPlayer::State::kPlaying ||
                              rstate == RecitationPlayer::State::kLoading ||
                              rstate == RecitationPlayer::State::kPaused;
            const bool highlight_on = recitation_ != nullptr && live &&
                                      recitation_->surah() == showcase_sura_ &&
                                      recitation_->ayah() == showcase_aya_;
            const SyncVerse *timing = nullptr;
            SyncVerse duration_only;
            if (highlight_on)
            {
                if (sync_pack_ != nullptr)
                    timing = sync_pack_->find(verse_key(showcase_sura_, showcase_aya_));
                if (timing == nullptr)
                {
                    const std::int32_t ms = recitation_->verse_duration_ms();
                    if (ms > 0)
                    {
                        duration_only.dur_ms = ms;
                        timing = &duration_only;
                    }
                }
            }
            const int current_word =
                highlight_on && timing != nullptr
                    ? recited_word(timing, verse->arabic, recitation_->position(),
                                   recitation_->cached_bytes(showcase_sura_, showcase_aya_))
                    : -1;
            // The verse stack (owner 2026-12-18): no wash, the Arabic and the
            // translation tight together and centred, the title below them —
            // and in lock mode the title steps aside too (nothing but the
            // Quran, the translation and the video).
            std::vector<std::string> ar_lines =
                quran_face->wrap(verse->arabic, kShowcaseArSize, kShowcaseArWidth);
            if (static_cast<int>(ar_lines.size()) > kShowcaseMaxArLines)
                ar_lines.resize(kShowcaseMaxArLines);
            const bool show_tr = showcase_translation_ && !verse->translation.empty();
            std::vector<std::string> tr_lines;
            if (show_tr)
            {
                tr_lines = fonts_->regular.font->wrap(verse->translation, kShowcaseTrSize,
                                                      kShowcaseTrWidth);
                if (static_cast<int>(tr_lines.size()) > kShowcaseMaxTrLines)
                    tr_lines.resize(kShowcaseMaxTrLines);
            }
            const bool with_title = !showcase_locked_ && surah != nullptr;
            const float ar_h = static_cast<float>(ar_lines.size()) * kShowcaseArLine;
            const float tr_h =
                show_tr ? static_cast<float>(tr_lines.size()) * kShowcaseTrLine : 0.0f;
            const float stack_h = ar_h + (show_tr ? kShowcaseVerseGap + tr_h : 0.0f) +
                                  (with_title ? kShowcaseTitleGap + kShowcaseTitleBlock : 0.0f);
            float top = kShowcaseCentreY - stack_h * 0.5f;
            if (top + stack_h > 935.0f)
                top = 935.0f - stack_h;
            if (top < 140.0f)
                top = 140.0f;
            // The Arabic, line by line: one run when nothing is reciting,
            // word by word when the recitation touches this verse — the same
            // right-to-left pen walk the Mushaf runs (reading.cpp), so the
            // lit word lands exactly where the run had it.
            float baseline = top + kShowcaseArLine * 0.78f;
            int verse_word = 0;
            for (const std::string &line : ar_lines)
            {
                if (current_word < 0)
                {
                    draw_gold_text(list, quran_font, line, 960.0f, baseline, kShowcaseArSize,
                                   hui::gfx::Align::center, palette_.showcase_arabic);
                    verse_word += static_cast<int>(word_count(line));
                    baseline += kShowcaseArLine;
                    continue;
                }
                const std::vector<std::string> words = split_line_words(line);
                if (words.empty())
                {
                    verse_word += static_cast<int>(word_count(line));
                    baseline += kShowcaseArLine;
                    continue;
                }
                const float space_width = quran_face->measure(" ", kShowcaseArSize);
                float total = 0.0f;
                for (const std::string &word : words)
                    total += quran_face->measure(word, kShowcaseArSize) + space_width;
                total -= space_width;
                // pen is the RIGHT edge of the word being drawn (the Mushaf's
                // walk: Align::left would let a wide word slide back over the
                // previous one).
                float pen = 960.0f + total * 0.5f;
                for (const std::string &word : words)
                {
                    const float width = quran_face->measure(word, kShowcaseArSize);
                    const bool lit = verse_word == current_word;
                    // Lit word: the pink-gold stamp (owner 2026-12-18); its
                    // own shadow passes replace the old tight dark pass.
                    // Unlit words keep the plain gold stamp.
                    if (lit)
                        draw_pink_gold_text(list, quran_font, word, pen, baseline, kShowcaseArSize,
                                            hui::gfx::Align::right);
                    else
                        draw_gold_text(list, quran_font, word, pen, baseline, kShowcaseArSize,
                                       hui::gfx::Align::right, palette_.showcase_arabic);
                    pen -= width + space_width;
                    ++verse_word;
                }
                baseline += kShowcaseArLine;
            }
            // The translation, tight beneath the Arabic.
            if (show_tr)
            {
                float tr_baseline = top + ar_h + kShowcaseVerseGap + kShowcaseTrLine * 0.78f;
                for (const std::string &line : tr_lines)
                {
                    draw_shadowed_text(list, fonts_->regular, line, 960.0f, tr_baseline,
                                       kShowcaseTrSize, hui::gfx::Align::center,
                                       palette_.translation);
                    tr_baseline += kShowcaseTrLine;
                }
            }
            // The title below the verse (owner 2026-12-18): the surah and the
            // verse number, the surah's own name in the Quran face.
            if (with_title)
            {
                const std::string heading =
                    surah->name_en + "  ·  " + to_text(surah->index) + ":" + to_text(showcase_aya_);
                const float ty =
                    top + ar_h + (show_tr ? kShowcaseVerseGap + tr_h : 0.0f) + kShowcaseTitleGap;
                draw_shadowed_text(list, fonts_->semibold, heading, 960.0f, ty + 27.0f, 34.0f,
                                   hui::gfx::Align::center, palette_.text);
                draw_shadowed_text(list, quran_font, surah->name_ar, 960.0f, ty + 67.0f, 30.0f,
                                   hui::gfx::Align::center, palette_.text_muted);
            }
        }
        else if (surah != nullptr && !showcase_locked_)
        {
            // No verse row (a bad cursor): the title still orients.
            const std::string heading = surah->name_en + "  ·  " + to_text(surah->index);
            draw_shadowed_text(list, fonts_->semibold, heading, 960.0f, 540.0f, 34.0f,
                               hui::gfx::Align::center, palette_.text);
        }
        // The hint strip — not in lock mode: the owner's spec keeps the
        // locked screen to the Quran, the translation and the video. The
        // state badge that used to ride the foot went with the owner's ask
        // (2026-12-18: "remove the 'Reciting' text from showcase"); the
        // Cross hint below already carries play vs pause.
        if (!showcase_locked_)
        {
            // Cross carries the recitation's state (owner 2026-12-18): "Pause"
            // while it plays, "Play" when it does not. Prev/Next ride the
            // bumpers now (owner: "change the Prev / Next to LB and RB").
            const bool playing =
                recitation_ != nullptr && recitation_->state() == RecitationPlayer::State::kPlaying;
            const hui::ui::Hint hints[] = {
                {hui::ui::Button::cross, playing ? "Pause" : "Play"},
                {hui::ui::Button::l1, "Prev"},
                {hui::ui::Button::r1, "Next"},
                {hui::ui::Button::square, "Translation"},
                {hui::ui::Button::right_stick, "Reciters"},
                {hui::ui::Button::circle, "Back"},
                {hui::ui::Button::triangle, "Lock"},
            };
            draw_button_hints(canvas, {0.0f, 980.0f, 1920.0f, 70.0f}, hints, 7);
        }
        else if (showcase_lock_hint_s_ > 0.0f)
        {
            // The unlock hint (owner 2026-12-18): after any pad press while
            // locked, a Triangle hint sits in the bottom-right corner for a
            // few seconds — the rest of the locked screen stays clean.
            const hui::ui::Hint hints[] = {{hui::ui::Button::triangle, "Hold 1s to unlock"}};
            hui::ui::HintLayout layout;
            layout.size = 26.0f;
            layout.text_size = 17.0f;
            layout.cy = 1012.0f;
            const hui::ui::GlyphStyle glyphs =
                palette_.dark ? hui::ui::GlyphStyle::dark() : hui::ui::GlyphStyle::light();
            const float total = hui::ui::measure_hints(*fonts_, hints, 1, layout);
            hui::ui::draw_hints(list, *fonts_, glyphs, hints, 1, 1920.0f - 40.0f - total, false,
                                layout);
        }
        // The between-clips transition bar over the frozen frame.
        if (showcase_video_seen_ && !video_ready && !showcase_locked_)
            draw_showcase_loading_bar(canvas, 1044.0f);
        // The internet notice (owner 2026-12-22): one adapted line up top —
        // the claims match what is ACTUALLY paused. A cached recitation
        // carries on and is named as continuing; a recitation that reached a
        // verse with no local copy (kError) joins the notice; a recitation
        // the user paused (or never started) is not named at all. Shown in
        // lock mode too — the notice IS the "inform" ask, and the top band is
        // clear in both modes. The restored toast replaces it for a few
        // seconds once the connection is back.
        if (showcase_restored_s_ > 0.0f)
        {
            draw_shadowed_text(list, fonts_->regular, "Connection restored", 960.0f, 60.0f, 24.0f,
                               hui::gfx::Align::center, palette_.text);
        }
        else if (showcase_video_paused_)
        {
            const RecitationPlayer::State rstate =
                recitation_ != nullptr ? recitation_->state() : RecitationPlayer::State::kIdle;
            std::string notice;
            if (rstate == RecitationPlayer::State::kError)
                notice = "No internet connection — recitation and background paused. "
                         "Playing resumes when the connection returns.";
            else if (rstate == RecitationPlayer::State::kPlaying ||
                     rstate == RecitationPlayer::State::kLoading)
                notice = "No internet connection — background paused. Recitation continues.";
            else
                notice = "No internet connection — background paused.";
            draw_shadowed_text(list, fonts_->regular, notice, 960.0f, 60.0f, 22.0f,
                               hui::gfx::Align::center, palette_.text);
        }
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
    {
        lang_sheet_.draw(canvas);
        // The quick filter's keyboard floats over the open sheet, the way
        // it floats over the standalone screen.
        if (lang_search_active_)
            lang_search_kb_.draw(canvas);
    }
    if (theme_sheet_.visible())
        theme_sheet_.draw(canvas);
    if (update_dialog_.visible())
        update_dialog_.draw(canvas);
    if (update_error_dialog_.visible())
        update_error_dialog_.draw(canvas);
    if (update_job_active_)
        draw_update_progress(canvas);
    if (lang_delete_dialog_.visible())
        lang_delete_dialog_.draw(canvas);
    if (audio_delete_dialog_.visible())
        audio_delete_dialog_.draw(canvas);
}

hui::gfx::BackdropSpec App::backdrop(float time) const
{
    hui::gfx::BackdropSpec spec = theme_.backdrop;
    // The Mushaf keeps its own appearance in both themes: a charcoal-navy
    // gradient at night, warm paper by day. The showcase rides the same
    // gradient until its video backdrop lands (M1).
    if (screen_ == Screen::kReading || screen_ == Screen::kShowcase)
    {
        spec.mode = palette_.backdrop;
        spec.colors[0] = palette_.backdrop_top;
        spec.colors[1] = palette_.backdrop_bottom;
    }
    // The backdrop quad IS the frame's base layer: nothing else clears the
    // framebuffer on this platform (the renderer's only glClear belongs to
    // the glass-capture pass), so a "none" mode would composite every frame
    // on top of the last and leave the last one's glows, marks and text on
    // screen as afterimages (owner 2026-12-17: High Contrast trailed a
    // distorted band across the theme list). "None" therefore degrades to a
    // solid fill of the page colour — the same look, repainted every frame.
    if (spec.mode == hui::gfx::BackdropMode::none)
    {
        spec.mode = hui::gfx::BackdropMode::gradient;
        spec.colors[0] = palette_.page;
        spec.colors[1] = palette_.page;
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
    // The showcase keeps its own cursor: the Mushaf never moves behind it
    // (owner 2026-12-17), so the overlay follows the recitation instead.
    if (screen_ == Screen::kShowcase)
    {
        showcase_sura_ = next_s;
        showcase_aya_ = next_a;
        return;
    }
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