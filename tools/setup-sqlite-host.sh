#!/usr/bin/env bash
# ps5-native-app-boilerplate - Host SQLite amalgamation bootstrapper.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Fetches the pinned SQLite amalgamation (3.51.1) that the host test binary
# compiles against. The zip hash was computed from the official sqlite.org
# download; the extracted sqlite3.c matches the amalgamation the app ships
# against on the pacbrew side.

set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
directory="$root/.deps/sqlite-host"
source="$directory/sqlite-amalgamation-3510100"
archive="$directory/sqlite-amalgamation-3510100.zip"
stamp="$directory/.source-sha256"
url="https://sqlite.org/2025/sqlite-amalgamation-3510100.zip"
hash="84a85d6a1b920234349f01720912c12391a4f0cb5cb998087e641dee3ef8ef2e"

for command in wget sha256sum python3; do
    command -v "$command" >/dev/null || {
        echo "missing required command: $command" >&2
        exit 2
    }
done

mkdir -p "$directory"
if [[ -f $archive ]] &&
    ! printf '%s  %s\n' "$hash" "$archive" | sha256sum --check --strict >/dev/null 2>&1; then
    rm -f -- "$archive"
fi
if [[ ! -f $archive ]]; then
    temporary="$archive.download"
    rm -f -- "$temporary"
    wget -q "$url" -O "$temporary"
    printf '%s  %s\n' "$hash" "$temporary" | sha256sum --check --strict >/dev/null
    mv "$temporary" "$archive"
fi

if [[ ! -f $source/sqlite3.c || ! -f $source/sqlite3.h ||
    ! -f $stamp || $(<"$stamp") != "$hash" ]]; then
    echo "==> [test-deps] Extracting SQLite amalgamation 3.51.1" >&2
    rm -rf -- "$source"
    python3 -m zipfile -e "$archive" "$directory"
    printf '%s\n' "$hash" >"$stamp"
fi

[[ -f $source/sqlite3.c && -f $source/sqlite3.h ]] || {
    echo "the pinned SQLite amalgamation is incomplete" >&2
    exit 2
}
printf '%s\n' "$source"