// Al-Quran - console libc compatibility boundary.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The pacbrew SQLite archive, libcurl and the ffmpeg decoders reference a
// handful of libc entry points the PS5 sysroot does not export from any stub
// library (or does so only through libc.a, which is not part of the module
// link). These shims keep the data layer, the network and the decoders
// linkable; they follow the same boundary ProsperoRadio established.

#include <pwd.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <setjmp.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>

// The sandbox carries no passwd database; libcurl and ffmpeg only probe it
// once at init. ENOENT keeps them on their default-user path.
extern "C" int getpwuid_r(uid_t /*uid*/, struct passwd * /*result*/, char * /*buffer*/,
                          size_t /*buffer_size*/, struct passwd ** /*found*/)
{
    return ENOENT;
}

// libcurl's socket layer wants pipe2(); the sandbox's libc has plain pipe().
// Only the O_NONBLOCK flag is ever passed here, so pipe() plus fcntl covers it.
extern "C" int pipe2(int file_descriptors[2], int flags)
{
    if (pipe(file_descriptors) != 0)
        return -1;
    if ((flags & O_NONBLOCK) != 0)
    {
        fcntl(file_descriptors[0], F_SETFL, O_NONBLOCK);
        fcntl(file_descriptors[1], F_SETFL, O_NONBLOCK);
    }
    return 0;
}

// libcurl enumerates interfaces with if_nametoindex(); the sandbox exports no
// interface names to look up, so every probe misses and curl binds through
// the default route instead.
extern "C" unsigned int if_nametoindex(const char * /*name*/)
{
    return 0;
}

// libcurl and the ffmpeg decoders recover through setjmp; the sandbox libc
// exports setjmp() but not the underscore-prefixed entry points they call.
extern "C" int _setjmp(jmp_buf environment)
{
    return setjmp(environment);
}

extern "C" void _longjmp(jmp_buf environment, int value)
{
    longjmp(environment, value);
}

// libcurl batches socket writes with sendmmsg(); the sandbox libc only has
// sendmsg(), so the batch becomes a loop that stops at the first error.
extern "C" ssize_t sendmmsg(int socket, struct mmsghdr *messages, size_t count, int flags)
{
    for (size_t i = 0; i < count; ++i)
    {
        const ssize_t code = sendmsg(socket, &messages[i].msg_hdr, flags);
        if (code < 0)
            return i == 0 ? -1 : static_cast<ssize_t>(i);
        messages[i].msg_len = static_cast<unsigned int>(code);
    }
    return static_cast<ssize_t>(count);
}

// The matching read batch: recvmsg() in a loop, stopping at the first error.
// The sandbox libc declares recvmmsg() with a timeout argument it never
// exports, so the shim ignores it; curl only ever passes NULL.
extern "C" ssize_t recvmmsg(int socket, struct mmsghdr *messages, size_t count, int flags,
                            const struct timespec * /*timeout*/)
{
    for (size_t i = 0; i < count; ++i)
    {
        const ssize_t code = recvmsg(socket, &messages[i].msg_hdr, flags);
        if (code < 0)
            return i == 0 ? -1 : static_cast<ssize_t>(i);
        messages[i].msg_len = static_cast<unsigned int>(code);
    }
    return static_cast<ssize_t>(count);
}

// libcurl and ffmpeg walk the link map with dladdr() for diagnostics; the
// sandbox exports no symbol table, so every lookup reports "nothing here".
extern "C" int dladdr(const void * /*address*/, Dl_info *info)
{
    info->dli_fname = nullptr;
    info->dli_fbase = nullptr;
    info->dli_sname = nullptr;
    info->dli_saddr = nullptr;
    return 0;
}

// zstd keeps its tracing hooks as weak references inside libzstd.a; nothing
// calls them on this path, but the weak undefined survives the link and the
// stub check counts them as required.
extern "C" void ZSTD_trace_decompress_begin()
{
}
extern "C" void ZSTD_trace_decompress_end()
{
}
extern "C" void ZSTD_trace_compress_begin()
{
}
extern "C" void ZSTD_trace_compress_end()
{
}
extern "C" void ZSTD_trace_flush_begin()
{
}
extern "C" void ZSTD_trace_flush_end()
{
}
extern "C" void ZSTD_trace_begin()
{
}
extern "C" void ZSTD_trace_end()
{
}

extern "C" int fchown(int descriptor, uid_t owner, gid_t group)
{
    (void)descriptor;
    (void)owner;
    (void)group;
    return 0;
}

extern "C" struct tm *localtime_r(const time_t *timer, struct tm *result)
{
    (void)timer;
    (void)result;
    return nullptr;
}

// ffmpeg and libcurl format timestamps through gmtime_r; the sandbox's libc
// exports neither gmtime() nor the reentrant variant, so the civil calendar
// conversion lives here (days-from-epoch arithmetic, no libc entry points).
extern "C" struct tm *gmtime_r(const time_t *timer, struct tm *result)
{
    long long days = *timer / 86400;
    long long rem = *timer % 86400;
    if (rem < 0)
    {
        rem += 86400;
        --days;
    }
    result->tm_hour = static_cast<int>(rem / 3600);
    result->tm_min = static_cast<int>((rem / 60) % 60);
    result->tm_sec = static_cast<int>(rem % 60);
    result->tm_wday = static_cast<int>(((days % 7) + 4 + 7) % 7); // 1970-01-01 was a Thursday
    result->tm_yday = 0;
    result->tm_isdst = 0;

    long long shifted = days + 719468;
    const long long era = (shifted >= 0 ? shifted : shifted - 146096) / 146097;
    const long long doe = shifted - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long year = yoe + era * 400;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    const long long day = doy - (153 * mp + 2) / 5 + 1;
    const long long month = mp + (mp < 10 ? 3 : -9);
    result->tm_year = static_cast<int>(year + (month <= 2 ? 1 : 0) - 1900);
    result->tm_mon = static_cast<int>(month <= 2 ? month + 9 : month - 3);
    result->tm_mday = static_cast<int>(day);
    return result;
}

extern "C" int lstat(const char *path, struct stat *status)
{
    // The title sandbox rejects lstat() on /download0 with EPERM even though
    // stat() is supported. SQLite uses lstat() only to reject symlinked path
    // components here, and the app always supplies its fixed sandbox paths.
    return stat(path, status);
}