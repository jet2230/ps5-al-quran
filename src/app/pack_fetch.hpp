// Al-Quran - On-demand fetching for the language picker: the registry JSON
// and the pack files, over the console's TLS policy, plus the sha256 that
// verifies them. The update manager keeps its own downloader (store zips,
// staged apply); this is the small sibling for the single-file downloads
// the picker drives. Pure helpers — the threading and retry policy live in
// the app.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <string>

namespace alquran::fetch
{

// The sha256 hex digest of a file on disk, lowercase. False with *error set.
bool sha256_file(const std::string &path, std::string *hex, std::string *error);

// GETs url into body (the registry JSON; a few tens of KB at most). An
// oversized response aborts the transfer rather than growing without bound.
bool fetch_string(const std::string &url, std::string *body, std::string *error);

// GETs url into dest_path, creating or truncating it. `got` (when not null)
// tracks the bytes as they land, for a progress row. On failure dest_path
// may hold a partial file — callers download to a ".part" name and rename
// only after verifying the digest.
bool fetch_file(const std::string &url, const std::string &dest_path, std::atomic<long long> *got,
                std::string *error);

} // namespace alquran::fetch