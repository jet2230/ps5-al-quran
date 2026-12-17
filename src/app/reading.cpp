// Al-Quran - The reading screen: a digital Mushaf, not a list of rows.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/reading.hpp"
#include "platform/ps5/system.hpp"

#include "ui/glyphs.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace alquran
{

namespace
{

constexpr float kSafeMargin = 96.0f;
constexpr int kTotalAyahs = 6236;
// Verse-glide rates: a held trigger repeats after a short initial delay,
// and the interval between steps shrinks from kGlideIntervalMax (lightest
// touch) to kGlideIntervalMin (full pull). The right stick steps at once on
// a fresh deflection and then repeats on the same scaled interval.
constexpr float kGlideInitialDelay = 0.40f;
constexpr float kGlideIntervalMax = 0.36f;
constexpr float kGlideIntervalMin = 0.10f;
float glide_interval(float amount)
{
    return kGlideIntervalMax -
           (kGlideIntervalMax - kGlideIntervalMin) * std::clamp(amount, 0.0f, 1.0f);
}
// Pixels per second at full stick deflection: a whole page in a few seconds.
constexpr float kStickSpeed = 1050.0f;

// One UTF-8 code point at text[i]; the consumed byte count, or 0 when the
// sequence is truncated or malformed (the caller then passes the byte
// through as-is).
std::size_t decode_utf8(std::string_view text, std::size_t i, char32_t &out)
{
    const auto head = static_cast<unsigned char>(text[i]);
    if (head < 0x80)
    {
        out = head;
        return 1;
    }
    std::size_t extra = 0;
    char32_t cp = 0;
    if ((head & 0xE0) == 0xC0)
    {
        cp = head & 0x1Fu;
        extra = 1;
    }
    else if ((head & 0xF0) == 0xE0)
    {
        cp = head & 0x0Fu;
        extra = 2;
    }
    else if ((head & 0xF8) == 0xF0)
    {
        cp = head & 0x07u;
        extra = 3;
    }
    else
        return 0;
    if (i + extra >= text.size())
        return 0;
    for (std::size_t k = 1; k <= extra; ++k)
    {
        const auto cont = static_cast<unsigned char>(text[i + k]);
        if ((cont & 0xC0) != 0x80)
            return 0;
        cp = (cp << 6) | (cont & 0x3F);
    }
    out = cp;
    return extra + 1;
}

// True for the CJK blocks the zh/ja/ko packs draw from. These break between
// any two characters: the packs carry no spaces to wrap on (the Chinese
// translation runs ~2,500 unique characters and not one of them is a space),
// so the kit's space-only wrap overflowed the column (2026-12-14).
bool is_cjk(char32_t c)
{
    return (c >= 0x3000 && c <= 0x303F) || (c >= 0x3040 && c <= 0x30FF) ||
           (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) ||
           (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) ||
           (c >= 0xFF00 && c <= 0xFFEF);
}

// Wraps one translation line: spaces break Latin, Arabic and Indic text; CJK
// breaks between characters. Token widths are measured once and summed —
// re-measuring every candidate line would re-shape the verse once per token.
std::vector<std::string> wrap_translation(const hui::gfx::Font *font, std::string_view text,
                                          float size, float max_width)
{
    std::vector<std::string> lines;
    if (text.empty())
        return lines;
    if (max_width <= 0.0f)
    {
        lines.emplace_back(text);
        return lines;
    }

    struct Token
    {
        std::string text;
        float width = 0.0f;
        bool space_before = false;
    };
    std::vector<Token> tokens;
    std::string word;
    bool space_pending = false;
    const auto flush_word = [&]()
    {
        if (word.empty())
            return;
        tokens.push_back(Token{word, font->measure(word, size), space_pending});
        word.clear();
        space_pending = false;
    };
    for (std::size_t i = 0; i < text.size();)
    {
        char32_t c = 0;
        const std::size_t n = decode_utf8(text, i, c);
        if (n == 0) // malformed byte: pass it through inside the word
        {
            word += text.substr(i, 1);
            ++i;
            continue;
        }
        i += n;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
        {
            flush_word();
            space_pending = true;
            continue;
        }
        if (is_cjk(c))
        {
            flush_word();
            const std::string atom = std::string(text.substr(i - n, n));
            tokens.push_back(Token{atom, font->measure(atom, size), space_pending});
            space_pending = false;
            continue;
        }
        word += text.substr(i - n, n);
    }
    flush_word();

    const float space_width = font->measure(" ", size);
    std::string line;
    float width = 0.0f;
    for (const Token &token : tokens)
    {
        const bool gap = token.space_before && !line.empty();
        const float add = token.width + (gap ? space_width : 0.0f);
        if (!line.empty() && width + add > max_width)
        {
            lines.push_back(std::move(line));
            line = token.text;
            width = token.width;
        }
        else
        {
            if (gap)
                line += " ";
            line += token.text;
            width += add;
        }
    }
    if (!line.empty())
        lines.push_back(std::move(line));
    return lines;
}

// The first baseline of a line sits this far below the line's top: enough
// for the tallest diacritics the Uthmani face carries without clipping.
constexpr float kBaselineShare = 0.78f;

std::string to_text(int value)
{
    return std::to_string(value);
}

// Arabic-Indic digits (٠١٢٣٤٥٦٧٨٩, U+0660..U+0669) — the chapter list already
// shows them and the reader's heading and verse markers do too (owner
// 2026-12-16). They fall inside the Hafs provider's arabic_space range, so
// they shape and render in the same face as the Arabic text; the bidi pass
// keeps a number a left-to-right island.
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

// The words of one wrapped line. The wrap only breaks at spaces, so a line's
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

} // namespace

void ReadingView::set_settings(const ReadingSettings &settings)
{
    const bool typography_changed = settings.arabic_size != settings_.arabic_size ||
                                    settings.translation_size != settings_.translation_size ||
                                    settings.show_translation != settings_.show_translation;
    settings_ = settings;
    // The palette arrives through set_palette — the app's theme choice, be
    // it a preset or the reader's custom paint. Re-deriving it from the old
    // dark flag here would wash that choice out on every settings apply.
    if (typography_changed)
    {
        cache_signature_.clear(); // the next draw rebuilds the layout
        // ... and re-anchors the selected verse at the top afterwards: the
        // new line heights move the highlight, and losing track of it was
        // the complaint (owner, 2026-12-14).
        reanchor_current_ = true;
    }
}

void ReadingView::open(int sura, int aya)
{
    if (db_ == nullptr)
        return;
    const SurahInfo *info = db_->surah(sura);
    if (info == nullptr)
        return;
    sura_ = info->index;
    aya_ = std::clamp(aya, 1, info->ayah_count);
    steps_since_save_ = 0;
    rebuild_blocks();
    scroll_ = 0.0f;
    scroll_target_ = 0.0f;
    ensure_current_visible();
    scroll_ = scroll_target_;
}

void ReadingView::open_juz(int juz)
{
    if (db_ == nullptr)
        return;
    const JuzStart *start = db_->juz(juz);
    const AyahInfo *ayah = start != nullptr ? db_->ayah_at_global(start->global) : nullptr;
    if (ayah != nullptr)
        open(ayah->sura, ayah->aya);
}

void ReadingView::follow(int sura, int aya)
{
    if (db_ == nullptr)
        return;
    const SurahInfo *info = db_->surah(sura);
    if (info == nullptr)
        return;
    const int target = std::clamp(aya, 1, info->ayah_count);
    if (sura == sura_ && target == aya_)
        return;
    const bool crossed = sura != sura_;
    sura_ = info->index;
    aya_ = target;
    steps_since_save_ = 0;
    if (crossed)
    {
        rebuild_blocks();
        scroll_ = 0.0f;
    }
    ensure_current_visible();
}

void ReadingView::persist(UserStore &store) const
{
    store.set_last_position(sura_, aya_);
}

int ReadingView::sura() const
{
    return sura_;
}

int ReadingView::aya() const
{
    return aya_;
}

float ReadingView::progress() const
{
    const SurahInfo *info = db_ != nullptr ? db_->surah(sura_) : nullptr;
    if (info == nullptr || info->ayah_count < 2)
        return 0.0f;
    return static_cast<float>(aya_ - 1) / static_cast<float>(info->ayah_count - 1);
}

bool ReadingView::is_bookmarked() const
{
    return bookmarked_;
}

ReadingResult ReadingView::handle(const hui::InputFrame &input, float dt)
{
    ReadingResult result;
    bool glided = false; // a repeat step landed this frame (not a tap)
    // Verse glide: a tap steps one verse; holding R2/L2 keeps stepping, the
    // repeat rate scaling with trigger pressure. The right stick glides the
    // same way — its first step lands at once on a fresh deflection and then
    // repeats, the depth setting the rate (down = next, up = prev).
    const bool r2_held = input.is_held(hui::Action::jump_next);
    const bool l2_held = input.is_held(hui::Action::jump_prev);
    if (input.is_pressed(hui::Action::jump_next))
        step_ayah(+1, result);
    else if (input.is_pressed(hui::Action::jump_prev))
        step_ayah(-1, result);
    if (r2_held && !l2_held)
    {
        if (glide_hold_dir_ != +1)
        {
            glide_hold_dir_ = +1;
            glide_hold_t_ = 0.0f;
            glide_next_step_ = kGlideInitialDelay;
        }
        glide_hold_t_ += dt;
        if (glide_hold_t_ >= glide_next_step_)
        {
            step_ayah(+1, result);
            glided = true;
            glide_next_step_ = glide_hold_t_ + glide_interval(input.trigger_r);
        }
    }
    else if (l2_held && !r2_held)
    {
        if (glide_hold_dir_ != -1)
        {
            glide_hold_dir_ = -1;
            glide_hold_t_ = 0.0f;
            glide_next_step_ = kGlideInitialDelay;
        }
        glide_hold_t_ += dt;
        if (glide_hold_t_ >= glide_next_step_)
        {
            step_ayah(-1, result);
            glided = true;
            glide_next_step_ = glide_hold_t_ + glide_interval(input.trigger_l);
        }
    }
    else
    {
        glide_hold_dir_ = 0;
    }
    const float stick2_y = input.stick2_y; // deadzoned; down is positive
    if (std::fabs(stick2_y) > 0.05f)
    {
        const int dir = stick2_y > 0.0f ? +1 : -1;
        if (stick_glide_dir_ != dir)
        {
            stick_glide_dir_ = dir;
            stick_glide_t_ = 0.0f;
            stick_glide_next_ = 0.0f; // the first step lands at once
        }
        stick_glide_t_ += dt;
        if (stick_glide_t_ >= stick_glide_next_)
        {
            step_ayah(dir, result);
            glided = true;
            stick_glide_next_ = stick_glide_t_ + glide_interval(std::fabs(stick2_y));
        }
    }
    else
    {
        stick_glide_dir_ = 0;
        stick_glide_t_ = 0.0f;
        stick_glide_next_ = 0.0f;
    }
    // Glide heartbeat: during a sustained glide episode, one line per two
    // seconds with the live state. The next "stuck scrolling" report then
    // reads from the log: steps continuing while the picture stays frozen
    // is a view bug; the log going quiet while a button is held means the
    // input never arrived.
    if (glided)
    {
        glide_log_t_ += dt;
        if (glide_log_t_ >= 2.0f)
        {
            glide_log_t_ = 0.0f;
            hui::sys::log("[reading] glide %d:%d scroll=%.0f target=%.0f blocks=%zu", sura_, aya_,
                          scroll_, scroll_target_, blocks_.size());
        }
    }
    else
    {
        glide_log_t_ = 0.0f;
    }
    if (input.is_pressed(hui::Action::page_next))
        change_surah(+1, result);
    else if (input.is_pressed(hui::Action::page_prev))
        change_surah(-1, result);

    if (input.is_pressed(hui::Action::up))
        scroll_by(-160.0f);
    if (input.is_pressed(hui::Action::down))
        scroll_by(+160.0f);
    if (input.is_pressed(hui::Action::left))
        scroll_by(-920.0f);
    if (input.is_pressed(hui::Action::right))
        scroll_by(+920.0f);

    // A held D-pad or the left stick glides the page: velocity now, motion
    // per frame in update(), instead of one jump per repeat tick.
    float velocity = input.stick_y;
    if (input.is_held(hui::Action::up))
        velocity -= 1.0f;
    if (input.is_held(hui::Action::down))
        velocity += 1.0f;
    stick_velocity_ = std::clamp(velocity, -1.6f, 1.6f);

    // Options no longer toggles the theme inside the view: the app opens a
    // quick-settings sheet over the Mushaf instead, and the theme is one of
    // its rows. The view only reports what it did itself.
    if (input.is_pressed(hui::Action::back))
        result.back = true;
    return result;
}

void ReadingView::update(float dt)
{
    // Analog velocity drives the target; the glide only chases it so taps
    // still settle smoothly. Reduced motion snaps instead.
    if (stick_velocity_ != 0.0f)
    {
        scroll_target_ += stick_velocity_ * kStickSpeed * dt;
        const float body_height = layout_.body_bottom - layout_.body_top;
        scroll_target_ =
            std::clamp(scroll_target_, 0.0f, std::max(0.0f, total_height_ - body_height));
    }
    const float rate = settings_.reduced_motion ? 60.0f : 14.0f;
    const float step = (scroll_target_ - scroll_) * std::min(1.0f, dt * rate);
    scroll_ += std::fabs(step) < 0.5f ? scroll_target_ - scroll_ : step;
}

void ReadingView::step_ayah(int direction, ReadingResult &result)
{
    if (db_ == nullptr)
        return;
    const SurahInfo *info = db_->surah(sura_);
    if (info == nullptr)
        return;
    int global = info->start_global + aya_ - 1 + direction;
    global = std::clamp(global, 1, kTotalAyahs);
    const AyahInfo *ayah = db_->ayah_at_global(global);
    if (ayah == nullptr)
        return;
    const bool crossed = ayah->sura != sura_;
    sura_ = ayah->sura;
    aya_ = ayah->aya;
    if (crossed)
    {
        rebuild_blocks();
        scroll_ = 0.0f;
    }
    ensure_current_visible();
    result.position_changed = true;
    if (++steps_since_save_ >= 10)
    {
        steps_since_save_ = 0;
        // Fast gliding steps up to ten verses a second; persisting on every
        // step put an fsync-bound insert on the UI thread each time and
        // froze the screen (observed 2026-12-13). The owner saves at most
        // every ten verses and persists again when the reader leaves.
        result.save_position = true;
    }
}

void ReadingView::change_surah(int direction, ReadingResult &result)
{
    if (db_ == nullptr)
        return;
    const int next = std::clamp(sura_ + direction, 1, static_cast<int>(db_->surahs().size()));
    if (next == sura_)
        return;
    sura_ = next;
    aya_ = 1;
    steps_since_save_ = 0;
    rebuild_blocks();
    scroll_ = 0.0f;
    scroll_target_ = 0.0f;
    result.position_changed = true;
    result.save_position = true; // a deliberate surah change is worth one insert
}

void ReadingView::scroll_by(float pixels)
{
    const float body_height = layout_.body_bottom - layout_.body_top;
    scroll_target_ =
        std::clamp(scroll_target_ + pixels, 0.0f, std::max(0.0f, total_height_ - body_height));
}

void ReadingView::ensure_current_visible()
{
    if (blocks_.empty())
        return;
    const std::size_t at =
        std::clamp<std::size_t>(static_cast<std::size_t>(aya_ - 1), 0, blocks_.size() - 1);
    const AyahBlock &block = blocks_[at];
    const float body_height = layout_.body_bottom - layout_.body_top;
    // The selected verse anchors at the TOP of the text area: stepping to a
    // verse, audio-follow, a jump or a typography change all put the new
    // selection at the top of the screen (owner request 2026-12-14). The
    // old "scroll just enough" scrolled down for the next verse, which
    // parked the selection at the bottom edge — the complaint. The 56 px
    // margin keeps a sliver of the previous verse in view as context.
    scroll_target_ = block.top - 56.0f;
    scroll_target_ = std::clamp(scroll_target_, 0.0f, std::max(0.0f, total_height_ - body_height));
}

float ReadingView::arabic_line_height() const
{
    return fonts_ != nullptr ? fonts_->regular.font->line_height(settings_.arabic_size) * 1.28f
                             : settings_.arabic_size * 1.6f;
}

float ReadingView::translation_line_height() const
{
    return fonts_ != nullptr ? fonts_->regular.font->line_height(settings_.translation_size) * 1.42f
                             : settings_.translation_size * 1.5f;
}

float ReadingView::bismillah_height() const
{
    if (db_ == nullptr)
        return 0.0f;
    const SurahInfo *info = db_->surah(sura_);
    // Surah 1's bismillah is its first verse; surah 9 opens without one.
    if (info == nullptr || sura_ == 1 || sura_ == 9 || info->bismillah.empty())
        return 0.0f;
    const float size = settings_.arabic_size * 0.82f;
    return fonts_ != nullptr
               ? fonts_->regular.font->line_height(size) * 1.5f + layout_.bismillah_extra
               : size * 2.0f;
}

void ReadingView::rebuild_blocks()
{
    if (db_ == nullptr || fonts_ == nullptr)
    {
        blocks_.clear();
        total_height_ = 0.0f;
        bismillah_height_ = 0.0f;
        return;
    }

    // The active translation pack is part of the signature: load_translation_pack
    // mutates the ayahs in place, so a pack swap (select, download-apply, or
    // back to the bundled English) must re-wrap the verses — without it the
    // cached lines keep showing the previous language (observed 2026-12-14).
    const std::string signature = std::to_string(sura_) + "|" + to_text(settings_.arabic_size) +
                                  "|" + to_text(settings_.translation_size) + "|" +
                                  (settings_.show_translation ? "t" : "-") + "|" +
                                  db_->active_lang();
    // The layout is cached: while the surah and typography are unchanged the
    // blocks from the last build are still valid, so scrolling only draws them
    // instead of re-wrapping every verse of the surah on every frame. (Clearing
    // blocks_ before this check made it dead and re-wrapped the whole surah each
    // frame — the jerk long chapters showed.)
    if (signature == cache_signature_ && !blocks_.empty())
        return;
    cache_signature_ = signature;

    blocks_.clear();
    total_height_ = 0.0f;
    bismillah_height_ = 0.0f;

    const float column_width = layout_.column_right - layout_.column_left;
    const float arabic_width = column_width - layout_.marker_space;
    const float arabic_lh = arabic_line_height();
    const float translation_lh = translation_line_height();
    bismillah_height_ = bismillah_height();

    float y = bismillah_height_;
    for (const AyahInfo &ayah : db_->surah_ayahs(sura_))
    {
        AyahBlock block;
        block.ayah = &ayah;
        block.arabic_lines =
            fonts_->regular.font->wrap(ayah.arabic, settings_.arabic_size, arabic_width);
        if (block.arabic_lines.empty())
            block.arabic_lines.push_back(ayah.arabic);
        if (settings_.show_translation && !ayah.translation.empty())
            block.translation_lines = wrap_translation(fonts_->regular.font, ayah.translation,
                                                       settings_.translation_size, column_width);
        block.height = static_cast<float>(block.arabic_lines.size()) * arabic_lh;
        if (!block.translation_lines.empty())
            block.height += layout_.translation_gap +
                            static_cast<float>(block.translation_lines.size()) * translation_lh;
        block.top = y;
        blocks_.push_back(std::move(block));
        y += blocks_.back().height + layout_.ayah_gap;
    }
    total_height_ = y;
}

void ReadingView::draw(hui::ui::Canvas &canvas)
{
    if (db_ == nullptr || fonts_ == nullptr)
        return;
    rebuild_blocks();
    if (reanchor_current_)
    {
        reanchor_current_ = false;
        if (!blocks_.empty())
            ensure_current_visible();
    }

    hui::gfx::DrawList &list = canvas.list;
    const SurahInfo *info = db_->surah(sura_);
    const AyahInfo *current = db_->ayah(sura_, aya_);

    // ---- the surah heading ----
    if (info != nullptr)
    {
        // Both numeral systems side by side (owner 2026-12-16): the Western
        // number and the Arabic-Indic one, then the name. The Arabic-Indic
        // number draws larger at the owner's request (2026-12-16: "increase
        // the arabic number font ... next to verse & chapter"), sharing the
        // Western number's baseline.
        const std::string heading_west = to_text(info->index);
        const std::string heading_arab = arabic_num(info->index);
        const float west_width = hui::ui::text(list, fonts_->semibold, heading_west, kSafeMargin,
                                               126.0f, 34.0f, palette_.text);
        const float arab_x = kSafeMargin + west_width + 8.0f;
        const float arab_width = hui::ui::text(list, fonts_->semibold, heading_arab, arab_x, 126.0f,
                                               44.0f, palette_.text);
        hui::ui::text(list, fonts_->semibold, ".  " + info->name_en, arab_x + arab_width + 8.0f,
                      126.0f, 34.0f, palette_.text);
        std::string meta = info->type + "  ·  " + to_text(info->ayah_count) + " ayat";
        if (current != nullptr)
            meta += "  ·  Page " + to_text(current->page) + "  ·  Juz " + to_text(current->juz);
        hui::ui::text(list, fonts_->regular, meta, kSafeMargin, 162.0f, 21.0f, palette_.text_muted);
        if (!reciter_label_.empty())
        {
            // The selected reciter sits right-aligned on the meta line: the
            // left holds the surah's facts, the right whose voice plays it.
            hui::ui::text(list, fonts_->regular, "Reciter  ·  " + reciter_label_,
                          1920.0f - kSafeMargin, 162.0f, 21.0f, palette_.text_muted,
                          hui::gfx::Align::right);
        }
        hui::ui::text(list, fonts_->regular, info->name_ar, 1920.0f - kSafeMargin, 130.0f, 38.0f,
                      palette_.arabic, hui::gfx::Align::right);
        if (bookmarked_)
        {
            const float width = fonts_->regular.measure(info->name_ar, 38.0f);
            list.star(1920.0f - kSafeMargin - width - 30.0f, 116.0f, 13.0f, palette_.accent);
        }
        list.line(kSafeMargin, 184.0f, 1920.0f - kSafeMargin, 184.0f, 1.4f, palette_.rule);
    }

    // ---- the verses ----
    list.push_clip({layout_.column_left - layout_.marker_space - 8.0f, layout_.body_top,
                    layout_.column_right - layout_.column_left + layout_.marker_space + 56.0f,
                    layout_.body_bottom - layout_.body_top});

    // The bismillah opens every surah but the first (and the ninth), and
    // scrolls away with the text, as it does in the printed Mushaf.
    if (bismillah_height_ > 0.0f && db_ != nullptr)
    {
        const SurahInfo *bis = db_->surah(sura_);
        const float y = layout_.body_top - scroll_;
        if (bis != nullptr && y > -80.0f && y < layout_.body_bottom)
        {
            const float size = settings_.arabic_size * 0.82f;
            const float baseline = y + fonts_->regular.font->line_height(size) * kBaselineShare;
            hui::ui::text(list, fonts_->regular, bis->bismillah, 960.0f, baseline, size,
                          palette_.arabic, hui::gfx::Align::center);
        }
    }

    for (const AyahBlock &block : blocks_)
    {
        // Content space starts at the body's top edge (the bismillah owns
        // content [0, bismillah_height_)), so a block's screen y is its
        // content y under body_top — without it the first verse of every
        // surah drew 216 px high, clipped and under the bismillah.
        const float y = layout_.body_top + block.top - scroll_;
        if (y > layout_.body_bottom || y + block.height < layout_.body_top - 60.0f)
            continue;
        const bool is_current = current != nullptr && block.ayah != nullptr &&
                                block.ayah->sura == sura_ && block.ayah->aya == aya_;
        draw_block(canvas, block, is_current);
    }
    list.pop_clip();

    // ---- progress ----
    const float bar_left = kSafeMargin;
    const float bar_width = 1920.0f - 2.0f * kSafeMargin;
    list.rounded_rect({bar_left, 1032.0f, bar_width, 4.0f}, 2.0f, palette_.rule);
    const float filled = bar_width * std::clamp(progress(), 0.0f, 1.0f);
    if (filled > 4.0f)
        list.rounded_rect({bar_left, 1032.0f, filled, 4.0f}, 2.0f, palette_.accent);
    if (current != nullptr && info != nullptr)
    {
        hui::ui::text(
            list, fonts_->regular, "Ayah " + to_text(aya_) + " of " + to_text(info->ayah_count),
            1920.0f - kSafeMargin, 1064.0f, 19.0f, palette_.text_muted, hui::gfx::Align::right);
    }

    draw_legend(canvas);
}

void ReadingView::draw_legend(const hui::ui::Canvas &canvas) const
{
    hui::gfx::DrawList &list = canvas.list;
    const float x = 1664.0f;         // glyph left edge
    const float label_x = x + 52.0f; // one aligned column for every label
    const float glyph_size = 27.0f;
    // The panel sits high and tight: at the old 318/54 geometry the bottom
    // rows landed past y 990, where a TV's overscan cut them off — and the
    // Options and Back rows are the two readers reach for most.
    const float row_gap = 48.0f;
    const float first_row = 288.0f;

    hui::ui::text(list, fonts_->semibold, "CONTROLS", x, 236.0f, 19.0f, palette_.text_muted);
    list.line(x, 254.0f, x + 200.0f, 254.0f, 1.2f, palette_.rule);

    // Coloured DualSense faces on a theme-matched cap, so the legend reads as
    // the controller it describes. Ordered the way a reader reaches for them:
    // playback, then surah, then ayah, then scroll, then the screen controls.
    const hui::ui::GlyphStyle style =
        palette_.dark ? hui::ui::GlyphStyle::dark() : hui::ui::GlyphStyle::light();
    struct Row
    {
        hui::ui::Button button;
        const char *label;
        const char *sub = nullptr; // a quieter gesture hint under the label
    };
    static const Row kRows[] = {
        {hui::ui::Button::triangle, "Play / Pause", "Hold to restart"},
        {hui::ui::Button::cross, "Repeat mode"},
        {hui::ui::Button::square, "Bookmark"},
        {hui::ui::Button::l1, "Prev. surah"},
        {hui::ui::Button::r1, "Next surah"},
        {hui::ui::Button::l2, "Prev. ayah"},
        {hui::ui::Button::r2, "Next ayah"},
        {hui::ui::Button::left_stick, "Scroll"},
        {hui::ui::Button::dpad, "Fine scroll"},
        {hui::ui::Button::right_stick, "Verse glide", "Up / Down"},
        {hui::ui::Button::right_stick, "Reciters", "Click"},
        {hui::ui::Button::touchpad, "Search"},
        {hui::ui::Button::options, "Quick settings"},
        {hui::ui::Button::circle, "Back"},
    };
    float cy = first_row;
    for (const Row &row : kRows)
    {
        hui::ui::draw_button(list, *fonts_, style, row.button, x, cy, glyph_size);
        hui::ui::text(list, fonts_->regular, row.label, label_x, cy + 6.0f, 19.0f,
                      palette_.text_muted);
        if (row.sub != nullptr)
        {
            // The gesture hint sits under its label, smaller and quieter, so
            // the row reads as one button with a second gesture.
            hui::ui::text(list, fonts_->regular, row.sub, label_x, cy + 27.0f, 14.0f,
                          palette_.text_muted.with_alpha(0.65f));
            cy += row_gap + 15.0f;
        }
        else
        {
            cy += row_gap;
        }
    }
}

float ReadingView::draw_block(const hui::ui::Canvas &canvas, const AyahBlock &block,
                              bool is_current) const
{
    hui::gfx::DrawList &list = canvas.list;
    // Screen y follows the same body_top + content mapping as the cull in
    // draw(), so verses and the bismillah scroll as one page.
    const float y = layout_.body_top + block.top - scroll_;
    const float arabic_lh = arabic_line_height();
    const float translation_lh = translation_line_height();
    const float column_width = layout_.column_right - layout_.column_left;

    if (is_current)
    {
        // A soft gold wash behind the verse and a gold edge on the reading
        // side: the highlight reads from a sofa without shouting.
        list.rounded_rect({layout_.column_left - layout_.marker_space + 10.0f, y - 12.0f,
                           column_width + layout_.marker_space + 40.0f, block.height + 24.0f},
                          14.0f, palette_.accent_soft);
        list.rounded_rect(
            {layout_.column_right + 22.0f, y - 4.0f, 5.0f, std::max(24.0f, block.height + 8.0f)},
            2.5f, palette_.accent);
    }

    float baseline = y + arabic_lh * kBaselineShare;
    // Centre the verses on the column's mid-line (the screen centre): the
    // Arabic and the English share one centred axis instead of hugging
    // opposite edges of the column.
    const float centre_x = layout_.column_left + column_width * 0.5f;
    // Word-level highlight: while this verse's audio plays, the word under
    // the playhead draws in the accent colour. The lines are wrapped at word
    // boundaries, so each line's words are a contiguous slice of the verse and
    // a running counter recovers the verse-global word index. Without a
    // playing verse the line draws as one run, exactly as before.
    const bool highlight_on = highlight_.surah != 0 && block.ayah != nullptr &&
                              block.ayah->sura == highlight_.surah &&
                              block.ayah->aya == highlight_.ayah;
    const SyncVerse *verse_timing =
        highlight_on && highlight_.pack != nullptr
            ? highlight_.pack->find(verse_key(highlight_.surah, highlight_.ayah))
            : nullptr;
    // The pack covers most verses but not every reciter or verse: when it has
    // no entry the estimate still needs a duration, and the player's demuxer
    // supplied one. Without this fallback the words stayed dark for a reciter
    // without a pack (owner-reported 2026-12-16: Muhammad AbdulKareem never
    // lit a word) and for verses a pack lacks (a partial pack's tail, an
    // upstream-missing verse). A zero-score verse takes the estimate branch
    // in recited_word(), which divides the duration across the words.
    SyncVerse duration_only;
    if (highlight_on && verse_timing == nullptr && highlight_.duration_s > 0.0f)
    {
        duration_only.dur_ms = static_cast<std::int32_t>(highlight_.duration_s * 1000.0f);
        verse_timing = &duration_only;
    }
    const int current_word = highlight_on
                                 ? recited_word(verse_timing, block.ayah->arabic,
                                                highlight_.position_s, highlight_.cached_bytes)
                                 : -1;
    int verse_word = 0;
    for (const std::string &line : block.arabic_lines)
    {
        if (current_word < 0)
        {
            hui::ui::text(list, fonts_->regular, line, centre_x, baseline, settings_.arabic_size,
                          palette_.arabic, hui::gfx::Align::center);
            verse_word += word_count(line);
            baseline += arabic_lh;
            continue;
        }
        const std::vector<std::string> words = split_line_words(line);
        if (words.empty())
        {
            verse_word += word_count(line);
            baseline += arabic_lh;
            continue;
        }
        // Right-to-left: the first word sits at the line's right edge and the
        // pen walks left, which is what Align::center would have done for the
        // whole line. Widths come from the same font and size the draw uses,
        // so the highlighted word lands exactly where the run had it.
        const hui::gfx::Font *font = fonts_->regular.font;
        const float space_width = font->measure(" ", settings_.arabic_size);
        float total = 0.0f;
        for (const std::string &word : words)
            total += font->measure(word, settings_.arabic_size) + space_width;
        total -= space_width;
        // pen is the RIGHT edge of the word being drawn: Arabic reads
        // right-to-left, so each word's right edge sits one (width + space)
        // left of the previous one. Align::left would put the word's LEFT
        // edge at pen and let a wider following word slide back over the
        // previous one (seen on hardware, 2026-12-14: رَبِّ and الْعَالَمِينَ
        // piled on each other because the latter is far wider).
        float pen = centre_x + total * 0.5f;
        for (const std::string &word : words)
        {
            const float width = font->measure(word, settings_.arabic_size);
            hui::ui::text(list, fonts_->regular, word, pen, baseline, settings_.arabic_size,
                          verse_word == current_word ? palette_.accent : palette_.arabic,
                          hui::gfx::Align::right);
            pen -= width + space_width;
            ++verse_word;
        }
        baseline += arabic_lh;
    }

    // The verse marker: a roundel with the ayah's number at the end of the
    // verse's last line — the left-hand edge in a right-to-left text. The
    // Western number sits centred above the Arabic-Indic one, both on the
    // disc in the marker ink: the owner's third pass (2026-12-17) had the
    // side-by-side pair spilling off the 48 px disc — "40 ... touching the
    // outside" of the circle, and the Arabic-Indic numeral landing on the
    // dark page, unreadable. Stacked on a bigger disc both read clearly.
    if (block.ayah != nullptr)
    {
        const float last_baseline = baseline - arabic_lh;
        const float marker_x = layout_.column_left - 40.0f;
        const float marker_y = last_baseline - settings_.arabic_size * 0.30f;
        list.circle(marker_x, marker_y, 36.0f, palette_.accent);
        list.ring(marker_x, marker_y, 37.6f, 1.4f, palette_.accent_soft);
        const std::string marker_west = to_text(block.ayah->aya);
        const std::string marker_arab = arabic_num(block.ayah->aya);
        const float west_w = fonts_->semibold.measure(marker_west, 26.0f);
        const float arab_w = fonts_->semibold.measure(marker_arab, 38.0f);
        hui::ui::text(list, fonts_->semibold, marker_west, marker_x - west_w * 0.5f,
                      marker_y - 8.0f, 26.0f, palette_.marker_text);
        hui::ui::text(list, fonts_->semibold, marker_arab, marker_x - arab_w * 0.5f,
                      marker_y + 26.0f, 38.0f, palette_.marker_text);
    }

    if (!block.translation_lines.empty())
    {
        float translation_baseline = y + static_cast<float>(block.arabic_lines.size()) * arabic_lh +
                                     layout_.translation_gap + translation_lh * kBaselineShare;
        for (const std::string &line : block.translation_lines)
        {
            hui::ui::text(list, fonts_->regular, line, centre_x, translation_baseline,
                          settings_.translation_size, palette_.translation,
                          hui::gfx::Align::center);
            translation_baseline += translation_lh;
        }
    }
    return y + block.height;
}

} // namespace alquran