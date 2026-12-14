// Al-Quran - recitation sync packs: measured word timings for the highlight.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace alquran
{

// One measured word span, milliseconds into the verse's audio.
struct SyncWord
{
    std::int32_t start_ms = 0;
    std::int32_t end_ms = 0;
};

// A verse's timings plus the drift guard: the byte size and hash prefix of
// the exact audio the alignment ran over. `score` is the share of the Uthmani
// words that got a confident measured timing (0..1).
struct SyncVerse
{
    float score = 0.0f;
    std::int32_t dur_ms = 0;
    std::int64_t bytes = 0;
    std::string sha8;
    std::vector<SyncWord> words;
};

// A reciter's pack: the flat file tools/audio_pack.py writes, parsed once at
// startup and held for the session. Missing or unparseable packs leave the
// reader on its estimate; nothing here is load-bearing.
struct SyncPack
{
    std::string reciter;
    int revision = 0;
    std::unordered_map<std::string, SyncVerse> verses;

    bool load(std::string_view text, std::string *error);
    const SyncVerse *find(std::string_view key) const;
};

// The pack's verse key for a surah/ayah pair: SSSAAA, everyayah's own name.
std::string verse_key(int surah, int ayah);

// The Tier 1 estimate: word spans weighted by code-point count across the
// verse's duration. Exact at the verse boundaries, so drift can never carry
// past a verse; inside one it lands within a few tenths of a second.
void estimate_word_spans(const std::string &arabic, float duration_s, std::vector<SyncWord> *out);

// The word being recited at `pos_s`, or -1 when nothing should highlight.
// Measured spans win when the verse carries them confidently (score >= 0.8)
// and the audio on the console is the aligned audio (cached_bytes matching
// the pack, or -1 when the caller cannot tell); otherwise the estimate takes
// over from the same duration. Past the last word's end the last word stays
// lit until the verse changes, so the trailing silence never reads as a dead
// highlight.
int recited_word(const SyncVerse *verse, const std::string &arabic, float pos_s,
                 std::int64_t cached_bytes);

} // namespace alquran