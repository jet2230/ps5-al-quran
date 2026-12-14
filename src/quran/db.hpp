// Al-Quran - Read-only access to the bundled Quran database.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <span>
#include <string>
#include <vector>

struct sqlite3;

namespace alquran
{

// One surah as the Mushaf knows it.
struct SurahInfo
{
    int index = 0; // 1..114
    int ayah_count = 0;
    int start_global = 0; // its first ayah, numbered 1..6236
    std::string name_ar;
    std::string name_translit;
    std::string name_en;
    std::string type; // "Meccan" or "Medinan"
    int revelation_order = 0;
    std::string bismillah; // empty for surah 1 (whose ayah 1 is it) and surah 9
};

// One verse. The Arabic is the immutable Tanzil Uthmani text; the
// translation is the localisation bundled at build time.
struct AyahInfo
{
    int sura = 0;
    int aya = 0;
    int global = 0; // 1..6236
    int page = 0;   // 1..604, the Madina Mushaf pagination
    int juz = 0;    // 1..30
    std::string arabic;
    std::string translation;
};

// Where a juz begins: its first verse.
struct JuzStart
{
    int juz = 0;
    int sura = 0;
    int aya = 0;
    int global = 0;
};

// The whole Quran, read once at start-up. 114 surahs and 6,236 ayahs are a
// few megabytes of text; keeping them in memory makes navigation instant and
// keeps database work off the frame. The database itself is immutable and
// ships inside the application folder, so reading needs no network.
class QuranDb
{
  public:
    bool open(const std::string &path, std::string *error);
    void close();
    bool is_open() const
    {
        return db_ != nullptr;
    }

    const std::vector<SurahInfo> &surahs() const
    {
        return surahs_;
    }
    const std::vector<AyahInfo> &ayahs() const
    {
        return ayahs_;
    }
    const std::vector<JuzStart> &juz_starts() const
    {
        return juz_starts_;
    }

    // Coordinates are 1-based everywhere; a null return means "not found".
    const SurahInfo *surah(int index) const;
    const AyahInfo *ayah(int sura, int aya) const;
    const AyahInfo *ayah_at_global(int global) const;
    const JuzStart *juz(int number) const;

    // The ayahs of one surah, in order. Empty when the surah is unknown.
    std::span<const AyahInfo> surah_ayahs(int sura) const;
    // The ayahs that fall on one Mushaf page, in order.
    std::span<const AyahInfo> page_ayahs(int page) const;

    // ---- language packs ----

    // A pack replaces the bundled English translation in memory. The file
    // is Tanzil text: "sura|aya|translation" lines (the same shape the
    // build pipeline reads). Verses the pack does not cover keep their
    // bundled English. Returns false only when the file cannot be read or
    // covers no verse at all; a partial pack loads and reports coverage.
    // The database on disk is never written to — the swap lives and dies
    // with the process.
    bool load_translation_pack(const std::string &path, const std::string &lang_id,
                               std::string *error);
    // Puts the bundled English back.
    void clear_translation_pack();
    // The lang_id of the loaded pack; "" when the bundled English shows.
    const std::string &active_lang() const
    {
        return active_lang_;
    }
    // Verses the loaded pack covers (0 when none).
    int pack_coverage() const
    {
        return pack_coverage_;
    }

  private:
    // The ayahs of one page, as a half-open range into ayahs_.
    struct PageRange
    {
        int begin = 0;
        int end = 0;
    };

    sqlite3 *db_ = nullptr;
    std::vector<SurahInfo> surahs_;
    std::vector<AyahInfo> ayahs_; // ordered by global index
    std::vector<JuzStart> juz_starts_;
    std::vector<PageRange> pages_;
    // The translation column exactly as quran.db ships it, kept so a loaded
    // language pack can be undone verse by verse.
    std::vector<std::string> bundled_translation_;
    std::string active_lang_;
    int pack_coverage_ = 0;
};

} // namespace alquran