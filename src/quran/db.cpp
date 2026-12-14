// Al-Quran - Read-only access to the bundled Quran database.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "quran/db.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <utility>

namespace alquran
{

namespace
{

// A prepared statement that finalises itself. The build has no exceptions,
// so every failure is a return value the caller turns into a message.
struct Stmt
{
    sqlite3_stmt *stmt = nullptr;

    ~Stmt()
    {
        if (stmt != nullptr)
            sqlite3_finalize(stmt);
    }

    bool prepare(sqlite3 *db, const char *sql)
    {
        return sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK;
    }

    int step()
    {
        return sqlite3_step(stmt);
    }
};

std::string text(sqlite3_stmt *stmt, int column)
{
    const auto *value = sqlite3_column_text(stmt, column);
    return value != nullptr ? reinterpret_cast<const char *>(value) : std::string();
}

int number(sqlite3_stmt *stmt, int column)
{
    return sqlite3_column_int(stmt, column);
}

} // namespace

bool QuranDb::open(const std::string &path, std::string *error)
{
    const int opened = sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr);
    if (opened != SQLITE_OK)
    {
        if (error != nullptr)
            *error = db_ != nullptr ? sqlite3_errmsg(db_) : "cannot open the database";
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }

    Stmt surahs;
    if (!surahs.prepare(db_, "SELECT idx, ayas, start_aya, name_ar, name_translit, name_en, type, "
                             "revelation_order, bismillah FROM surahs ORDER BY idx"))
    {
        if (error != nullptr)
            *error = sqlite3_errmsg(db_);
        close();
        return false;
    }
    while (surahs.step() == SQLITE_ROW)
    {
        SurahInfo info;
        info.index = number(surahs.stmt, 0);
        info.ayah_count = number(surahs.stmt, 1);
        // start_aya counts the ayahs before this surah, so the surah's
        // first ayah is start_aya + 1 in the 1-based global numbering.
        info.start_global = number(surahs.stmt, 2) + 1;
        info.name_ar = text(surahs.stmt, 3);
        info.name_translit = text(surahs.stmt, 4);
        info.name_en = text(surahs.stmt, 5);
        info.type = text(surahs.stmt, 6);
        info.revelation_order = number(surahs.stmt, 7);
        info.bismillah = text(surahs.stmt, 8);
        surahs_.push_back(std::move(info));
    }

    Stmt ayahs;
    if (!ayahs.prepare(db_, "SELECT sura, aya, global_index, page, juz, arabic_text, translation "
                            "FROM ayahs ORDER BY global_index"))
    {
        if (error != nullptr)
            *error = sqlite3_errmsg(db_);
        close();
        return false;
    }
    while (ayahs.step() == SQLITE_ROW)
    {
        AyahInfo info;
        info.sura = number(ayahs.stmt, 0);
        info.aya = number(ayahs.stmt, 1);
        info.global = number(ayahs.stmt, 2);
        info.page = number(ayahs.stmt, 3);
        info.juz = number(ayahs.stmt, 4);
        info.arabic = text(ayahs.stmt, 5);
        info.translation = text(ayahs.stmt, 6);
        ayahs_.push_back(std::move(info));
    }
    // Keep the bundled translation verbatim: a language pack swaps the
    // strings in memory, and clearing the pack puts them back.
    bundled_translation_.reserve(ayahs_.size());
    for (const AyahInfo &info : ayahs_)
        bundled_translation_.push_back(info.translation);

    Stmt juz;
    if (!juz.prepare(db_, "SELECT idx, sura, aya FROM juz_starts ORDER BY idx"))
    {
        if (error != nullptr)
            *error = sqlite3_errmsg(db_);
        close();
        return false;
    }
    while (juz.step() == SQLITE_ROW)
    {
        JuzStart start;
        start.juz = number(juz.stmt, 0);
        start.sura = number(juz.stmt, 1);
        start.aya = number(juz.stmt, 2);
        if (const SurahInfo *info = surah(start.sura))
            start.global = info->start_global + start.aya - 1;
        juz_starts_.push_back(start);
    }

    // Page ranges: the ayahs table is ordered by global index and every page
    // holds a contiguous run of ayahs, so one scan records each page's bounds.
    pages_.assign(static_cast<std::size_t>(604) + 2, PageRange{});
    int current_page = -1;
    for (std::size_t i = 0; i < ayahs_.size(); ++i)
    {
        const int page = ayahs_[i].page;
        if (page != current_page)
        {
            pages_[static_cast<std::size_t>(page)].begin = static_cast<int>(i);
            current_page = page;
        }
        pages_[static_cast<std::size_t>(page)].end = static_cast<int>(i) + 1;
    }

    if (surahs_.size() != 114 || ayahs_.size() != 6236)
    {
        if (error != nullptr)
        {
            *error = "database holds " + std::to_string(surahs_.size()) + " surahs and " +
                     std::to_string(ayahs_.size()) + " ayahs; expected 114 and 6236";
        }
        close();
        return false;
    }
    return true;
}

void QuranDb::close()
{
    if (db_ != nullptr)
    {
        sqlite3_close(db_);
        db_ = nullptr;
    }
    surahs_.clear();
    ayahs_.clear();
    juz_starts_.clear();
    pages_.clear();
}

const SurahInfo *QuranDb::surah(int index) const
{
    if (index < 1 || static_cast<std::size_t>(index) > surahs_.size())
        return nullptr;
    const SurahInfo &info = surahs_[static_cast<std::size_t>(index) - 1];
    return info.index == index ? &info : nullptr;
}

const AyahInfo *QuranDb::ayah(int sura, int aya) const
{
    const SurahInfo *info = surah(sura);
    if (info == nullptr || aya < 1 || aya > info->ayah_count)
        return nullptr;
    const std::size_t at = static_cast<std::size_t>(info->start_global + aya - 2);
    return at < ayahs_.size() && ayahs_[at].sura == sura && ayahs_[at].aya == aya ? &ayahs_[at]
                                                                                  : nullptr;
}

const AyahInfo *QuranDb::ayah_at_global(int global) const
{
    if (global < 1 || static_cast<std::size_t>(global) > ayahs_.size())
        return nullptr;
    return &ayahs_[static_cast<std::size_t>(global) - 1];
}

const JuzStart *QuranDb::juz(int number_value) const
{
    if (number_value < 1 || static_cast<std::size_t>(number_value) > juz_starts_.size())
        return nullptr;
    const JuzStart &start = juz_starts_[static_cast<std::size_t>(number_value) - 1];
    return start.juz == number_value ? &start : nullptr;
}

std::span<const AyahInfo> QuranDb::surah_ayahs(int sura) const
{
    const SurahInfo *info = surah(sura);
    if (info == nullptr)
        return {};
    const std::size_t begin = static_cast<std::size_t>(info->start_global) - 1;
    const std::size_t end = begin + static_cast<std::size_t>(info->ayah_count);
    if (end > ayahs_.size())
        return {};
    return std::span<const AyahInfo>(ayahs_.data() + begin, info->ayah_count);
}

std::span<const AyahInfo> QuranDb::page_ayahs(int page) const
{
    if (page < 1 || static_cast<std::size_t>(page) >= pages_.size())
        return {};
    const PageRange &range = pages_[static_cast<std::size_t>(page)];
    if (range.begin >= range.end)
        return {};
    return std::span<const AyahInfo>(ayahs_.data() + range.begin,
                                     static_cast<std::size_t>(range.end - range.begin));
}

void QuranDb::clear_translation_pack()
{
    const std::size_t count = std::min(ayahs_.size(), bundled_translation_.size());
    for (std::size_t i = 0; i < count; ++i)
        ayahs_[i].translation = bundled_translation_[i];
    active_lang_.clear();
    pack_coverage_ = 0;
}

bool QuranDb::load_translation_pack(const std::string &path, const std::string &lang_id,
                                    std::string *error)
{
    // Start from the bundled English so re-loading a pack replaces rather
    // than stacks on the previous one.
    clear_translation_pack();
    // C stdio, not <fstream>: the console's clean-room runtime carries no
    // locale support, and iostream drags locale.cpp.o (whose strtoll_l the
    // SDK stubs do not export) into the link.
    std::FILE *input = std::fopen(path.c_str(), "rb");
    if (input == nullptr)
    {
        if (error != nullptr)
            *error = "pack: cannot open " + path;
        return false;
    }
    // Tanzil text: "sura|aya|translation" per line. The map makes the load
    // order-independent; a malformed or out-of-range line is skipped.
    std::unordered_map<long long, std::string> by_verse;
    std::string line;
    char buffer[1024];
    bool eof = false;
    while (!eof)
    {
        line.clear();
        bool newline = false;
        while (!newline && !eof)
        {
            if (std::fgets(buffer, sizeof(buffer), input) == nullptr)
            {
                eof = true;
                break;
            }
            line.append(buffer);
            newline = line.find('\n') != std::string::npos;
        }
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
            line.pop_back();
        if (line.empty())
            continue;
        const std::size_t first = line.find('|');
        if (first == std::string::npos)
            continue;
        const std::size_t second = line.find('|', first + 1);
        if (second == std::string::npos)
            continue;
        const std::string text_value = line.substr(second + 1);
        if (text_value.empty())
            continue;
        const int sura = std::atoi(line.substr(0, first).c_str());
        const int aya = std::atoi(line.substr(first + 1, second - first - 1).c_str());
        if (sura < 1 || sura > 114 || aya < 1 || aya > 286)
            continue;
        by_verse[static_cast<long long>(sura) * 1000 + aya] = text_value;
    }
    std::fclose(input);
    int applied = 0;
    for (AyahInfo &info : ayahs_)
    {
        const auto found = by_verse.find(static_cast<long long>(info.sura) * 1000 + info.aya);
        if (found != by_verse.end())
        {
            info.translation = found->second;
            ++applied;
        }
    }
    if (applied == 0)
    {
        if (error != nullptr)
            *error = "pack covers no verse of the Quran";
        return false;
    }
    active_lang_ = lang_id;
    pack_coverage_ = applied;
    return true;
}

} // namespace alquran