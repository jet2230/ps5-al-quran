// Al-Quran - Reads the two things the update checker needs out of a GitHub
// "releases/latest" response: the tag and the store zip's download URL,
// size and sha256 digest. A scoped scanner, not a JSON library: the repo has
// none, the response shape is fixed, and every field it reads is verified
// against the live API before the parser was written (2026-12-13).
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <string_view>

namespace alquran::update
{

struct ReleaseInfo
{
    bool found = false;       // the requested asset is in the release
    std::string tag_name;     // e.g. "01.000.002" (release tags carry no "v")
    std::string asset_url;    // browser_download_url of the asset
    long long asset_size = 0; // bytes, as the API reports them
    std::string asset_digest; // sha256 hex, lowercase, prefix stripped; "" when the API sent none
};

// Parses the response text. True when the response looks like a release
// (a tag_name was read); `found` says whether `asset_name` is among its
// assets. A false return means the response is not a release at all (an
// error page, a rate-limit body) -- callers fail closed on both.
bool parse_latest_release(std::string_view json, std::string_view asset_name, ReleaseInfo *out);

} // namespace alquran::update