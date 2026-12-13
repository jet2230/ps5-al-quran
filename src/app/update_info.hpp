// Al-Quran - Version parsing and the small param.json/release scanners the
// update checker needs. Pure strings only: host-testable, no console deps.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <string_view>

namespace alquran::update
{

// Parses a release version: an optional leading "v", then three dot-separated
// decimal components of one to three digits ("01.000.001", "1.0.0",
// "v1.0.0"). Nothing else is accepted -- "1.0", "01.000.001-beta" and empty
// all fail, so a malformed tag can never masquerade as newer than the
// installed version.
bool parse_version(std::string_view text, int *major, int *minor, int *patch);

// Component-wise comparison; negative when a < b, 0 when equal, positive when
// a > b. False when either side fails to parse (callers treat that as "no
// update": fail closed).
bool is_newer_release(std::string_view candidate, std::string_view installed);

// The value of a top-level "key": "string" field in JSON text, with \" and
// \\ escapes resolved. Enough for the two fields this app reads from
// param.json ("titleId") and for the fixtures; it is deliberately not a
// general JSON parser. Returns false when the key is absent.
bool find_json_string(std::string_view json, std::string_view key, std::string *out);

} // namespace alquran::update