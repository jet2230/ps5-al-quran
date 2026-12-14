// Al-Quran - Host tests for the data layer: the bundled database and the
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// reader's store. These run on the host against the very files the console
// ships, so a broken Tanzil build or a lost bookmark fails here first.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "quran/db.hpp"
#include "quran/search.hpp"
#include "quran/user_store.hpp"
#include "app/recitation.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace
{

constexpr const char *kDbPath = "assets/quran.db";
constexpr const char *kStorePath = "build/test_user_store.db";

alquran::QuranDb g_db;
bool g_db_open = false;

class QuranDbTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        ASSERT_TRUE(g_db_open) << "assets/quran.db did not open — run tools/build_db.py";
    }
};

bool open_db_once()
{
    static bool tried = false;
    if (tried)
        return g_db_open;
    tried = true;
    std::string error;
    g_db_open = g_db.open(kDbPath, &error);
    return g_db_open;
}

const bool kDbReady = open_db_once();

} // namespace

// ---- the Quran database ----

TEST_F(QuranDbTest, Counts)
{
    EXPECT_EQ(g_db.surahs().size(), 114u);
    EXPECT_EQ(g_db.ayahs().size(), 6236u);
    EXPECT_EQ(g_db.juz_starts().size(), 30u);
}

TEST_F(QuranDbTest, EveryAyahIsWhole)
{
    int expected_global = 1;
    int max_page = 0;
    for (const alquran::AyahInfo &ayah : g_db.ayahs())
    {
        EXPECT_GE(ayah.sura, 1);
        EXPECT_LE(ayah.sura, 114);
        EXPECT_GE(ayah.aya, 1);
        EXPECT_EQ(ayah.global, expected_global++) << "global index must run 1..6236 in order";
        EXPECT_GE(ayah.page, 1);
        EXPECT_LE(ayah.page, 604);
        max_page = std::max(max_page, ayah.page);
        EXPECT_GE(ayah.juz, 1);
        EXPECT_LE(ayah.juz, 30);
        EXPECT_FALSE(ayah.arabic.empty()) << "sura " << ayah.sura << " aya " << ayah.aya;
        EXPECT_FALSE(ayah.translation.empty()) << "sura " << ayah.sura << " aya " << ayah.aya;
    }
    EXPECT_EQ(expected_global - 1, 6236);
    EXPECT_EQ(max_page, 604) << "the Madina Mushaf pagination must reach page 604";
}

TEST_F(QuranDbTest, SurahBoundaries)
{
    EXPECT_EQ(g_db.surah(1)->ayah_count, 7);
    EXPECT_EQ(g_db.surah(2)->ayah_count, 286);
    EXPECT_EQ(g_db.surah(112)->ayah_count, 4);
    EXPECT_EQ(g_db.surah(114)->ayah_count, 6);

    const alquran::AyahInfo *first = g_db.ayah(1, 1);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->global, 1);
    EXPECT_EQ(first->page, 1);

    const alquran::AyahInfo *last = g_db.ayah(114, 6);
    ASSERT_NE(last, nullptr);
    EXPECT_EQ(last->global, 6236);

    EXPECT_EQ(g_db.surah(g_db.ayahs().front().sura)->start_global, 1);
    for (const alquran::SurahInfo &surah : g_db.surahs())
    {
        EXPECT_EQ(surah.start_global, g_db.ayah(surah.index, 1)->global) << "surah " << surah.index;
        EXPECT_EQ(g_db.surah_ayahs(surah.index).size(), static_cast<unsigned>(surah.ayah_count));
    }
}

TEST_F(QuranDbTest, Bismillahs)
{
    // Surah 1's bismillah is its first ayah; surah 9 has none; the other
    // 112 carry one as a surah attribute.
    EXPECT_TRUE(g_db.surah(1)->bismillah.empty());
    EXPECT_TRUE(g_db.surah(9)->bismillah.empty());
    int with_bismillah = 0;
    for (const alquran::SurahInfo &surah : g_db.surahs())
        if (!surah.bismillah.empty())
            ++with_bismillah;
    EXPECT_EQ(with_bismillah, 112);
    EXPECT_FALSE(g_db.surah(2)->bismillah.empty());
}

TEST_F(QuranDbTest, JuzAndPagesLineUp)
{
    EXPECT_EQ(g_db.juz(1)->sura, 1);
    EXPECT_EQ(g_db.juz(1)->aya, 1);
    EXPECT_EQ(g_db.juz(1)->global, 1);
    for (std::size_t i = 1; i < g_db.juz_starts().size(); ++i)
        EXPECT_GT(g_db.juz_starts()[i].global, g_db.juz_starts()[i - 1].global)
            << "juz " << g_db.juz_starts()[i].juz;

    // Pages tile the whole Quran: every page has ayahs and together they are
    // all 6,236, each verse on exactly one page.
    std::size_t covered = 0;
    for (int page = 1; page <= 604; ++page)
    {
        const std::span<const alquran::AyahInfo> page_ayahs = g_db.page_ayahs(page);
        EXPECT_FALSE(page_ayahs.empty()) << "page " << page;
        for (const alquran::AyahInfo &ayah : page_ayahs)
            EXPECT_EQ(ayah.page, page);
        covered += page_ayahs.size();
    }
    EXPECT_EQ(covered, 6236u);
}

TEST_F(QuranDbTest, LookupFailuresAreNull)
{
    EXPECT_EQ(g_db.surah(0), nullptr);
    EXPECT_EQ(g_db.surah(115), nullptr);
    EXPECT_EQ(g_db.ayah(0, 0), nullptr);
    EXPECT_EQ(g_db.ayah(1, 8), nullptr);
    EXPECT_EQ(g_db.ayah_at_global(0), nullptr);
    EXPECT_EQ(g_db.ayah_at_global(6237), nullptr);
    EXPECT_TRUE(g_db.page_ayahs(0).empty());
    EXPECT_TRUE(g_db.page_ayahs(605).empty());
}

TEST_F(QuranDbTest, TranslationAlignment)
{
    // Every translation belongs to its own verse: spot-check the famous ones
    // by length and content, and check none is empty anywhere (above).
    const alquran::AyahInfo *fatiha = g_db.ayah(1, 1);
    ASSERT_NE(fatiha, nullptr);
    EXPECT_NE(fatiha->arabic.find('\xD8'), std::string::npos) << "Arabic must be UTF-8";
    EXPECT_NE(fatiha->translation.find("Entirely Merciful"), std::string::npos)
        << "Sahih International of Al-Fatiha 1:1";
    const alquran::AyahInfo *ikhlas = g_db.ayah(112, 1);
    ASSERT_NE(ikhlas, nullptr);
    EXPECT_NE(ikhlas->translation.find("Say"), std::string::npos);
    // Al-Fatiha 1:1 is page 1 juz 1; Al-Ikhlas 112:1 sits in page 604's juz.
    EXPECT_EQ(fatiha->page, 1);
    EXPECT_EQ(fatiha->juz, 1);
}

// ---- the reader's store ----

class UserStoreTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        std::remove(kStorePath);
        std::remove("build/test_user_store.db-wal");
        std::remove("build/test_user_store.db-shm");
        std::string error;
        ASSERT_TRUE(store_.open(kStorePath, &error)) << error;
    }

    void TearDown() override
    {
        store_.close();
    }

    alquran::UserStore store_;
};

TEST_F(UserStoreTest, DefaultsAndSettings)
{
    EXPECT_EQ(store_.last_sura(), 1);
    EXPECT_EQ(store_.last_aya(), 1);
    EXPECT_EQ(store_.get_setting("missing", "fallback"), "fallback");
    store_.set_setting("theme_dark", "0");
    EXPECT_EQ(store_.get_setting("theme_dark", "1"), "0");
    store_.set_setting("theme_dark", "1");
    EXPECT_EQ(store_.get_setting("theme_dark", "0"), "1");
}

TEST_F(UserStoreTest, BookmarksToggleAndOrder)
{
    EXPECT_FALSE(store_.is_bookmarked(2, 255));
    EXPECT_TRUE(store_.toggle_bookmark(2, 255));
    EXPECT_TRUE(store_.toggle_bookmark(36, 1));
    EXPECT_TRUE(store_.toggle_bookmark(112, 1));
    EXPECT_FALSE(store_.toggle_bookmark(2, 255)); // off again
    EXPECT_EQ(store_.bookmarks().size(), 2u);
    EXPECT_EQ(store_.bookmarks()[0].sura, 36);
    EXPECT_EQ(store_.bookmarks()[1].sura, 112);
    EXPECT_FALSE(store_.is_bookmarked(2, 255));
}

TEST_F(UserStoreTest, KeysStayMonotonicAfterDeletion)
{
    // A size-derived order key collides once a bookmark is removed; the
    // saved order must survive it.
    store_.toggle_bookmark(1, 1);
    store_.toggle_bookmark(2, 1);
    store_.toggle_bookmark(3, 1);
    store_.toggle_bookmark(2, 1); // remove the middle one
    store_.toggle_bookmark(4, 1);
    ASSERT_EQ(store_.bookmarks().size(), 3u);
    EXPECT_EQ(store_.bookmarks()[0].sura, 1);
    EXPECT_EQ(store_.bookmarks()[1].sura, 3);
    EXPECT_EQ(store_.bookmarks()[2].sura, 4);
}

TEST_F(UserStoreTest, HistoryAndPositionSurviveRestart)
{
    store_.record_history(18, 1);
    store_.record_history(36, 1);
    // The in-memory list holds unique positions, newest last; the database
    // keeps the raw visit log (set_last_position is itself a visit).
    store_.set_last_position(36, 1);
    store_.toggle_bookmark(36, 1);
    ASSERT_EQ(store_.history().size(), 2u);
    EXPECT_EQ(store_.history().back().sura, 36);

    store_.close();
    alquran::UserStore reopened;
    std::string error;
    ASSERT_TRUE(reopened.open(kStorePath, &error)) << error;
    EXPECT_EQ(reopened.last_sura(), 36);
    EXPECT_EQ(reopened.last_aya(), 1);
    EXPECT_EQ(reopened.history().size(), 3u);
    EXPECT_EQ(reopened.history().back().sura, 36);
    EXPECT_TRUE(reopened.is_bookmarked(36, 1));
}

TEST(RecitationUrl, NamesFilesTheWayEveryayahDoes)
{
    // The folder comes from the reciter registry; the default reciter is the
    // first entry.
    const std::string &folder = alquran::default_reciter().folder;
    EXPECT_EQ(folder, "Yasser_Ad-Dussary_128kbps");
    EXPECT_EQ(alquran::recitation_url(2, 1, folder),
              "https://everyayah.com/data/Yasser_Ad-Dussary_128kbps/002001.mp3");
    EXPECT_EQ(alquran::recitation_url(114, 6, folder),
              "https://everyayah.com/data/Yasser_Ad-Dussary_128kbps/114006.mp3");
    EXPECT_EQ(alquran::recitation_file_name(9, 4), "009004.mp3");
}

TEST(ReciterRegistry, EveryEntryIsUsableAndUnique)
{
    const std::vector<alquran::Reciter> &list = alquran::reciters();
    ASSERT_GE(list.size(), 2u); // the picker is pointless with one voice
    std::set<std::string> ids;
    std::set<std::string> folders;
    for (const alquran::Reciter &rec : list)
    {
        const std::string id(rec.id);
        const std::string label(rec.label);
        const std::string folder(rec.folder);
        EXPECT_FALSE(id.empty());
        EXPECT_FALSE(label.empty());
        EXPECT_FALSE(folder.empty());
        EXPECT_TRUE(ids.insert(id).second) << "duplicate id " << id;
        EXPECT_TRUE(folders.insert(folder).second) << "duplicate folder " << folder;
        EXPECT_EQ(alquran::find_reciter(id), &rec);
    }
    EXPECT_EQ(alquran::find_reciter("no-such-reciter"), nullptr);
    EXPECT_EQ(&alquran::default_reciter(), &list.front());
}

// ---- search ----

TEST_F(QuranDbTest, NumericQueryListsChapterJuzPageVerseInOrder)
{
    alquran::QuranSearch search(&g_db);
    const auto hits = search.run("18", 50);
    ASSERT_GE(hits.size(), 4u);
    EXPECT_EQ(hits[0].kind, alquran::SearchKind::Chapter);
    EXPECT_EQ(hits[0].sura, 18);
    EXPECT_EQ(hits[0].aya, 1);
    EXPECT_EQ(hits[1].kind, alquran::SearchKind::Juz);
    const alquran::JuzStart *juz18 = g_db.juz(18);
    ASSERT_NE(juz18, nullptr);
    EXPECT_EQ(hits[1].sura, juz18->sura);
    EXPECT_EQ(hits[1].aya, juz18->aya);
    EXPECT_EQ(hits[2].kind, alquran::SearchKind::Page);
    const auto page18 = g_db.page_ayahs(18);
    ASSERT_FALSE(page18.empty());
    EXPECT_EQ(hits[2].sura, page18.front().sura);
    EXPECT_EQ(hits[2].aya, page18.front().aya);
    EXPECT_EQ(hits[3].kind, alquran::SearchKind::Ayah);
    const alquran::AyahInfo *ayah18 = g_db.ayah_at_global(18);
    ASSERT_NE(ayah18, nullptr);
    EXPECT_EQ(hits[3].sura, ayah18->sura);
    EXPECT_EQ(hits[3].aya, ayah18->aya);
}

TEST_F(QuranDbTest, DirectVerseReferenceIsExact)
{
    alquran::QuranSearch search(&g_db);
    const auto hits = search.run("2:172", 10);
    ASSERT_EQ(hits.size(), 1u);
    EXPECT_EQ(hits[0].kind, alquran::SearchKind::VerseRef);
    EXPECT_EQ(hits[0].sura, 2);
    EXPECT_EQ(hits[0].aya, 172);
}

TEST_F(QuranDbTest, BlankAndOutOfRangeQueriesFindNothing)
{
    alquran::QuranSearch search(&g_db);
    EXPECT_TRUE(search.run("", 50).empty());
    EXPECT_TRUE(search.run("   ", 50).empty());
    EXPECT_TRUE(search.run("999999", 50).empty());
}

TEST_F(QuranDbTest, NameAndTextQueries)
{
    alquran::QuranSearch search(&g_db);
    // A fragment of the first verse's own Arabic must find at least itself.
    const std::string fragment = g_db.ayahs().front().arabic.substr(0, 6);
    EXPECT_FALSE(search.run(fragment, 50).empty());
    // An English chapter-name fragment finds its chapter by name.
    const std::string name_fragment = g_db.surahs()[1].name_en.substr(0, 5);
    const auto name_hits = search.run(name_fragment, 50);
    EXPECT_TRUE(std::any_of(name_hits.begin(), name_hits.end(), [](const alquran::SearchHit &hit)
                            { return hit.kind == alquran::SearchKind::Name && hit.sura == 2; }));
    // The Arabic chapter name finds the chapter by name too.
    const auto ar_hits = search.run(g_db.surahs().front().name_ar, 20);
    EXPECT_TRUE(std::any_of(ar_hits.begin(), ar_hits.end(), [](const alquran::SearchHit &hit)
                            { return hit.kind == alquran::SearchKind::Name && hit.sura == 1; }));
}

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}