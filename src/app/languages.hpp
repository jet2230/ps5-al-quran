// Al-Quran - The language registry: the downloadable Tanzil translations the
// picker offers. Pure data and parsing — no network, no UI, no console deps —
// so the registry shape stays covered by the host tests.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace alquran
{

// One translation the picker can offer. `id` is the Tanzil identifier
// ("ur.jalandhry"); `file` is the pack file name inside the registry's
// folder; `url` is where the pack downloads from; `size` and `sha256`
// describe and verify it. `bundled` marks the one translation that already
// ships inside quran.db (English, Saheeh International) — selecting it
// never downloads anything.
struct LangEntry
{
    std::string id;
    std::string lang;
    std::string name;
    std::string file;
    std::string url;
    long long size = 0;
    std::string sha256;
    int lines = 0;
    bool bundled = false;
};

// Parses the languages.json registry the app downloads at run time:
// {"version":1,"entries":[{id,lang,name,file,url,size,sha256,lines,bundled},
// ...]}. Entries keep the registry's order (grouped by language). Returns
// false with *error set when the JSON is malformed or an entry lacks a
// required field; a registry with no entries at all is an error.
bool parse_language_registry(std::string_view json, std::vector<LangEntry> *out,
                             std::string *error);

} // namespace alquran