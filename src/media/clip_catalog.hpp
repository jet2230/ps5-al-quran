// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// The Showcase clip catalog: a hand-rolled reader for the screensaver-style
// clip list the title ships as assets/showcase_clips.json (owner 2026-12-17:
// "yes of course, thats the whole of this feature"). The file is a flat array
// of objects — id, name, source, category, duration in seconds and a "urls"
// object mapping a variant key to the clip's URL. Same house style as the
// language registry parser: no JSON library in the tree, so the schema is
// small enough to walk directly, and pure enough for the host tests.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace alquran::media
{

struct ClipEntry
{
    std::string id;
    std::string name;
    std::string source;
    std::string category;
    std::int64_t duration_seconds = 0;
    // Variant key -> URL, in file order. Keys seen in the wild:
    // url-4K-SDR, url-4K-HDR, url-4K-SDR-240FPS, url-1080-SDR, url-1080-HDR,
    // url-1080-H264.
    std::vector<std::pair<std::string, std::string>> urls;

    const std::string *url(const std::string &key) const
    {
        for (const auto &kv : urls)
            if (kv.first == key)
                return &kv.second;
        return nullptr;
    }
};

// Parses the whole catalog. False on malformed JSON; a catalog that parses
// always yields at least the entries it contains (possibly zero).
bool parse_clip_catalog(const std::string &json, std::vector<ClipEntry> *out);

// The variant keys in the order the backdrop player should try them: the
// 8-bit SDR renditions the hardware path converts (NV12), smallest bandwidth
// first. HDR (Main10/P010) and 240FPS renditions are skipped on purpose —
// M1 decodes 8-bit only, and a 240 fps backdrop buys nothing behind text.
// Keys the clip does not carry are simply absent from the result.
std::vector<std::string> select_clip_variants(const ClipEntry &clip);

} // namespace alquran::media