// Al-Quran - recitation sync packs: measured word timings for the highlight.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/sync_pack.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace alquran
{

namespace
{

// UTF-8 code points in a word: every byte that is not a continuation byte
// starts one. Character weight is what the Tier 1 estimate divides the verse
// duration by, and continuation bytes must not count as letters.
std::int32_t code_points(std::string_view word)
{
    std::int32_t count = 0;
    for (const char byte : word)
        if ((static_cast<unsigned char>(byte) & 0xC0) != 0x80)
            ++count;
    return count;
}

std::vector<std::string_view> split_words(std::string_view text)
{
    std::vector<std::string_view> words;
    std::size_t start = 0;
    while (start <= text.size())
    {
        const std::size_t space = text.find(' ', start);
        const std::size_t end = space == std::string_view::npos ? text.size() : space;
        if (end > start)
            words.emplace_back(text.substr(start, end - start));
        if (space == std::string_view::npos)
            break;
        start = space + 1;
    }
    return words;
}

bool spans_contain(const std::vector<SyncWord> &spans, std::int32_t ms, std::size_t *index)
{
    for (std::size_t i = 0; i < spans.size(); ++i)
    {
        if (ms < spans[i].start_ms)
            return false;
        if (ms < spans[i].end_ms)
        {
            *index = i;
            return true;
        }
    }
    return false; // past the last word: silence, nothing highlights
}

} // namespace

bool SyncPack::load(std::string_view text, std::string *error)
{
    verses.clear();
    std::size_t pos = 0;
    while (pos < text.size())
    {
        const std::size_t newline = text.find('\n', pos);
        std::string_view line =
            text.substr(pos, newline == std::string_view::npos ? text.size() - pos : newline - pos);
        pos = newline == std::string_view::npos ? text.size() : newline + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.empty() || line.front() == '#')
        {
            // The header carries the reciter and revision as comments.
            const std::size_t rec = line.find("reciter=");
            if (rec != std::string_view::npos)
                reciter.assign(line.substr(rec + 8, line.find(' ', rec) - (rec + 8)));
            const std::size_t rev = line.find("rev=");
            if (rev != std::string_view::npos)
                revision = std::atoi(line.data() + rev + 4);
            continue;
        }

        SyncVerse verse;
        // Tokenise by hand: the line is five header fields then a flat list
        // of start/end pairs in ms, and every field is NUL-terminated only
        // at the line end, so the numbers go through std::string copies.
        std::size_t cursor = 0;
        auto next_token = [&line, &cursor](std::string_view *token) -> bool
        {
            while (cursor < line.size() && line[cursor] == ' ')
                ++cursor;
            const std::size_t begin = cursor;
            while (cursor < line.size() && line[cursor] != ' ')
                ++cursor;
            if (cursor == begin)
                return false;
            *token = line.substr(begin, cursor - begin);
            return true;
        };
        auto next_long = [&next_token](long *value) -> bool
        {
            std::string_view token;
            if (!next_token(&token))
                return false;
            *value = std::strtol(std::string(token).c_str(), nullptr, 10);
            return true;
        };
        std::string_view key, score_text, dur_text, bytes_text, sha8;
        if (!next_token(&key) || !next_token(&score_text) || !next_token(&dur_text) ||
            !next_token(&bytes_text) || !next_token(&sha8))
        {
            if (error != nullptr)
                *error = "malformed verse line: " + std::string(line.substr(0, 40));
            return false;
        }
        verse.score = std::strtof(std::string(score_text).c_str(), nullptr);
        long dur = 0;
        long long bytes = 0;
        dur = std::strtol(std::string(dur_text).c_str(), nullptr, 10);
        bytes = std::strtoll(std::string(bytes_text).c_str(), nullptr, 10);
        verse.dur_ms = static_cast<std::int32_t>(dur);
        verse.bytes = bytes;
        verse.sha8 = std::string(sha8);
        long start = 0;
        long end = 0;
        while (next_long(&start))
        {
            if (!next_long(&end))
                break;
            verse.words.push_back(
                SyncWord{static_cast<std::int32_t>(start), static_cast<std::int32_t>(end)});
        }
        verses.emplace(std::string(key), std::move(verse));
    }
    if (verses.empty())
    {
        if (error != nullptr)
            *error = "pack holds no verses";
        return false;
    }
    return true;
}

const SyncVerse *SyncPack::find(std::string_view key) const
{
    const auto hit = verses.find(std::string(key));
    return hit == verses.end() ? nullptr : &hit->second;
}

std::string verse_key(int surah, int ayah)
{
    char name[8];
    std::snprintf(name, sizeof(name), "%03d%03d", surah, ayah);
    return name;
}

void estimate_word_spans(const std::string &arabic, float duration_s, std::vector<SyncWord> *out)
{
    out->clear();
    if (duration_s <= 0.0f)
        return;
    const std::vector<std::string_view> words = split_words(arabic);
    if (words.empty())
        return;
    long long total = 0;
    for (const std::string_view &word : words)
        total += code_points(word);
    if (total <= 0)
        return;
    long long seen = 0;
    for (const std::string_view &word : words)
    {
        const long long before = seen;
        seen += code_points(word);
        out->push_back(SyncWord{
            static_cast<std::int32_t>(duration_s * 1000.0f * static_cast<float>(before) /
                                      static_cast<float>(total)),
            static_cast<std::int32_t>(duration_s * 1000.0f * static_cast<float>(seen) /
                                      static_cast<float>(total)),
        });
    }
}

int recited_word(const SyncVerse *verse, const std::string &arabic, float pos_s,
                 std::int64_t cached_bytes)
{
    if (verse == nullptr || pos_s < 0.0f)
        return -1;
    const std::int32_t pos_ms = static_cast<std::int32_t>(pos_s * 1000.0f);
    const bool measured = verse->score >= 0.8f && !verse->words.empty() &&
                          (cached_bytes < 0 || cached_bytes == verse->bytes);
    if (measured)
    {
        std::size_t index = 0;
        if (spans_contain(verse->words, pos_ms, &index))
            return static_cast<int>(index);
        // Trailing silence keeps the last word lit until the player moves on
        // to the next verse (owner's ask, 2026-12-14): a dark gap after the
        // final word read as "the highlight stopped".
        return pos_ms >= verse->words.back().end_ms ? static_cast<int>(verse->words.size() - 1)
                                                    : -1;
    }
    std::vector<SyncWord> spans;
    estimate_word_spans(arabic, verse->dur_ms / 1000.0f, &spans);
    std::size_t index = 0;
    if (spans_contain(spans, pos_ms, &index))
        return static_cast<int>(index);
    return !spans.empty() && pos_ms >= spans.back().end_ms ? static_cast<int>(spans.size() - 1)
                                                           : -1;
}

} // namespace alquran