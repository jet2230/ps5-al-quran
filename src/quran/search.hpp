// Al-Quran - In-memory search over the whole Mushaf: chapters, juz, pages,
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// verses and their text, in the reader's priority order.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "quran/db.hpp"

#include <string>
#include <vector>

namespace alquran
{

// What a hit points at. The declaration order is the priority order for a
// numeric query — chapter, then juz, then page, then verse — because that
// is how the reader asked for "18" to be listed.
enum class SearchKind
{
    VerseRef, // a direct "sura:ayah" reference
    Chapter,
    Juz,
    Page,
    Ayah, // a global verse number
    Name, // a surah name match (Arabic, transliteration or English)
    Text, // a verse text match (Arabic or the translation)
};

struct SearchHit
{
    SearchKind kind = SearchKind::Chapter;
    int sura = 1; // where Cross jumps to
    int aya = 1;
    int number = 0;       // the number that matched (chapter/juz/page/global ayah)
    std::string title;    // the row's main line
    std::string subtitle; // the row's second line
};

// A read-only query engine over an open QuranDb. Everything it needs is
// already in memory, so a query is a handful of substring scans — cheap
// enough to rerun on every keystroke of the on-screen keyboard.
class QuranSearch
{
  public:
    explicit QuranSearch(const QuranDb *db) : db_(db)
    {
    }

    // The hits in priority order, truncated to `limit` entries. An empty
    // (or blank) query matches nothing.
    std::vector<SearchHit> run(const std::string &query, int limit = 200) const;

  private:
    const QuranDb *db_ = nullptr;
};

} // namespace alquran