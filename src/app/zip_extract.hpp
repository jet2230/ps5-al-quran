// Al-Quran - Minimal ZIP reader for the update packages. The store zips are
// ordinary deflate/stored archives well under the zip32 limits; this reader
// covers exactly that shape (no zip64, no encryption, no data descriptors)
// and refuses anything else, so a corrupt or hostile package fails loudly
// instead of writing something wrong into the app folder.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <vector>

namespace alquran::update
{

// Extracts every entry of `zip_path` below `dest_dir` (creating folders as
// needed). Directory entries recreate their folders. Entry names are
// rejected when absolute, escaped with a ".." component, carrying a
// backslash or a NUL, or marked as symlinks; a CRC mismatch, an unsupported
// method, a truncated archive or an entry over 256 MB fails the whole
// extraction with a message in *error. Files already extracted stay on disk:
// the caller treats the staging folder as disposable.
bool zip_extract(const std::string &zip_path, const std::string &dest_dir, std::string *error);

// The entry names of `zip_path` in central-directory order (directory
// entries keep their trailing "/"). No extraction, no writes: the caller
// plans the apply from the list, because directory listing returns nothing
// under /app0 on the console -- the archive is the only reliable inventory.
// Same refusals as zip_extract: a name the extractor would reject fails the
// listing too, so a list is always an extractable set.
bool zip_list(const std::string &zip_path, std::vector<std::string> *entries, std::string *error);

// The one top-level folder every entry shares ("PPSA99040_noblequranps5"), or ""
// when the entries sit at the archive root or no single folder covers them
// all. The store zips carry one top-level folder; a mixed archive yields ""
// and the caller fails closed.
std::string single_top_directory(const std::vector<std::string> &entries);

} // namespace alquran::update