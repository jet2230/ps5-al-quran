// Al-Quran - The search engine: numbers first (chapter, juz, page, verse),
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// then names, then the verses' own text. Pure queries over the in-memory
// database, so the on-screen keyboard can rerun it on every keystroke.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "quran/search.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string_view>

namespace alquran
{
namespace
{

std::string to_text(int value)
{
    return std::to_string(value);
}

// ASCII-only lowercasing: the Arabic scripts carry no case, and folding
// every byte would corrupt UTF-8 continuation bytes. Folding preserves the
// byte count, so an index found in a folded string maps back onto the
// original one.
std::string fold(const std::string &text)
{
    std::string out = text;
    for (char &c : out)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x80)
            c = static_cast<char>(std::tolower(u));
    }
    return out;
}

bool has(const std::string &haystack, std::string_view needle)
{
    return !needle.empty() && haystack.find(needle) != std::string::npos;
}

bool has_fold(const std::string &haystack, const std::string &needle_folded)
{
    return !needle_folded.empty() && fold(haystack).find(needle_folded) != std::string::npos;
}

bool all_digits(std::string_view text)
{
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

// "2:172" — a direct sura:ayah reference. The ranges are checked by the
// caller against the database.
bool parse_ref(std::string_view query, int &sura, int &aya)
{
    const std::size_t colon = query.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= query.size())
        return false;
    const std::string_view left = query.substr(0, colon);
    const std::string_view right = query.substr(colon + 1);
    if (!all_digits(left) || !all_digits(right))
        return false;
    sura = std::atoi(left.data());
    aya = std::atoi(right.data());
    return sura >= 1 && aya >= 1;
}

// A window of `text` around the first match, cut on UTF-8 boundaries so a
// snippet never starts or ends mid-code-point. `folded` says the needle was
// matched against the folded text; the window is still taken from the
// original (folding preserves the byte count).
std::string snippet(const std::string &text, const std::string &needle, bool folded,
                    std::size_t span = 72)
{
    const std::string hay = folded ? fold(text) : text;
    std::size_t pos = hay.find(needle);
    if (pos == std::string::npos)
        pos = 0;
    std::size_t begin = pos > span / 2 ? pos - span / 2 : 0;
    std::size_t end = std::min(text.size(), begin + span);
    while (begin < text.size() && (static_cast<unsigned char>(text[begin]) & 0xC0) == 0x80)
        ++begin;
    while (end < text.size() && end > begin &&
           (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        ++end;
    std::string out;
    if (begin > 0)
        out += "\xe2\x80\xa6"; // …
    out += text.substr(begin, end - begin);
    if (end < text.size())
        out += "\xe2\x80\xa6";
    return out;
}

SearchHit make_hit(SearchKind kind, int sura, int aya, int number, std::string title,
                   std::string subtitle)
{
    SearchHit hit;
    hit.kind = kind;
    hit.sura = sura;
    hit.aya = aya;
    hit.number = number;
    hit.title = std::move(title);
    hit.subtitle = std::move(subtitle);
    return hit;
}

} // namespace

std::vector<SearchHit> QuranSearch::run(const std::string &query, int limit) const
{
    std::vector<SearchHit> hits;
    if (db_ == nullptr)
        return hits;
    const std::size_t begin = query.find_first_not_of(" \t");
    if (begin == std::string::npos)
        return hits;
    const std::string q = query.substr(begin, query.find_last_not_of(" \t") - begin + 1);

    // A direct "sura:ayah" reference is exact: it is the whole answer.
    int ref_sura = 0;
    int ref_aya = 0;
    if (parse_ref(q, ref_sura, ref_aya))
    {
        const SurahInfo *info = db_->surah(ref_sura);
        if (info != nullptr && ref_aya <= info->ayah_count)
        {
            hits.push_back(make_hit(SearchKind::VerseRef, ref_sura, ref_aya, ref_aya, q,
                                    info->name_en + "  ·  Chapter " + to_text(ref_sura)));
            return hits;
        }
    }

    // A bare number lists the chapter, the juz, the page and the verse that
    // carry it, in that order — chapter first, with its title text.
    if (all_digits(q))
    {
        const int n = std::atoi(q.c_str());
        if (n >= 1 && n <= 114)
        {
            if (const SurahInfo *info = db_->surah(n); info != nullptr)
                hits.push_back(make_hit(SearchKind::Chapter, n, 1, n, "Chapter " + to_text(n),
                                        info->name_en + "  ·  " + info->name_ar));
        }
        if (n >= 1 && n <= 30)
        {
            if (const JuzStart *start = db_->juz(n); start != nullptr)
            {
                const SurahInfo *info = db_->surah(start->sura);
                hits.push_back(
                    make_hit(SearchKind::Juz, start->sura, start->aya, n, "Juz " + to_text(n),
                             "Starts at " + to_text(start->sura) + ":" + to_text(start->aya) +
                                 (info != nullptr ? "  ·  " + info->name_en : "")));
            }
        }
        if (n >= 1 && n <= 604)
        {
            const auto page = db_->page_ayahs(n);
            if (!page.empty())
                hits.push_back(make_hit(
                    SearchKind::Page, page.front().sura, page.front().aya, n, "Page " + to_text(n),
                    "Starts at " + to_text(page.front().sura) + ":" + to_text(page.front().aya) +
                        "  ·  " + to_text(static_cast<int>(page.size())) + " ayat"));
        }
        if (n >= 1 && n <= static_cast<int>(db_->ayahs().size()))
        {
            if (const AyahInfo *ayah = db_->ayah_at_global(n); ayah != nullptr)
            {
                const SurahInfo *info = db_->surah(ayah->sura);
                hits.push_back(make_hit(SearchKind::Ayah, ayah->sura, ayah->aya, n,
                                        "Ayah " + to_text(n),
                                        (info != nullptr ? info->name_en + "  ·  " : "") +
                                            to_text(ayah->sura) + ":" + to_text(ayah->aya)));
            }
        }
        if (limit > 0 && static_cast<int>(hits.size()) > limit)
            hits.resize(static_cast<std::size_t>(limit));
        return hits;
    }

    // A text query: surah names first (Arabic, transliteration or English),
    // then the verses whose Arabic or translation carries the phrase.
    const std::string qf = fold(q);
    for (const SurahInfo &info : db_->surahs())
    {
        if (limit > 0 && static_cast<int>(hits.size()) >= limit)
            break;
        if (!has(info.name_ar, q) && !has_fold(info.name_translit, qf) &&
            !has_fold(info.name_en, qf))
            continue;
        hits.push_back(make_hit(SearchKind::Name, info.index, 1, info.index,
                                info.name_en.empty() ? info.name_ar : info.name_en,
                                "Chapter " + to_text(info.index) + "  ·  " + info.type +
                                    (info.name_ar.empty() ? "" : "  ·  " + info.name_ar)));
    }
    for (const AyahInfo &ayah : db_->ayahs())
    {
        if (limit > 0 && static_cast<int>(hits.size()) >= limit)
            break;
        const bool arabic_match = has(ayah.arabic, q);
        const bool translation_match = has_fold(ayah.translation, qf);
        if (!arabic_match && !translation_match)
            continue;
        const SurahInfo *info = db_->surah(ayah.sura);
        const bool prefer_arabic = arabic_match && !translation_match;
        hits.push_back(make_hit(SearchKind::Text, ayah.sura, ayah.aya, ayah.global,
                                to_text(ayah.sura) + ":" + to_text(ayah.aya) +
                                    (info != nullptr ? "  ·  " + info->name_en : ""),
                                snippet(prefer_arabic ? ayah.arabic : ayah.translation,
                                        prefer_arabic ? q : qf, !prefer_arabic)));
    }
    return hits;
}

} // namespace alquran