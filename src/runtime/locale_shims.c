// Al-Quran - locale shims for the PacBrew ffmpeg ports.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The system libc has no locale database: libSceLibcInternal exports no
// nl_langinfo, and the SDK keeps the ___mb_cur_max thunk in a libc.a member
// (no-locale.o) that a plain archive scan never reaches. The ffmpeg ports
// reference the multibyte and collation string functions, whose libc members
// pull both symbols in. Provide them here - the same runtime-shim spirit as
// netdb_shims.c - so they resolve inside the title. The recitation decoder
// never runs these paths; they only have to exist and stay sane.

extern int __mb_cur_max;

// Mirrors the SDK's own no-locale.o thunk: the maximum number of bytes per
// multibyte character, read from the system C library's variable.
int ___mb_cur_max(void)
{
    return __mb_cur_max;
}

// There is no locale database to consult. The callers here are cold collation
// paths inside the ffmpeg ports that the recitation decoder never runs; an
// empty string keeps any dereference safe.
char *nl_langinfo(int item)
{
    (void)item;
    return "";
}