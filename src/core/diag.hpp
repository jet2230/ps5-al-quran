// ps5-al-quran - Unbuffered diagnostic trail.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdarg>
#include <cstdio>

namespace alquran
{

// Appends one line to dev/vid_diag.txt on the console, closing it per write.
// app.log is buffered stdio that dies with the buffer on short sessions, so
// pipeline milestones and stall evidence go here instead: on disk immediately,
// pullable any time. Format-printf; silently does nothing if the file cannot
// be opened (never a failure path for the caller).
inline void write_diag(const char *format, ...)
{
    char line[256];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (std::FILE *file =
            std::fopen("/data/homebrew/PPSA99040_noblequranps5/dev/vid_diag.txt", "a"))
    {
        std::fputs(line, file);
        std::fputc('\n', file);
        std::fclose(file);
    }
}

} // namespace alquran