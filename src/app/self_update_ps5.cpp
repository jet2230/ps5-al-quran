// Al-Quran - the update kit's console platform: the payload-loader helper
// handshake, the release download and the monotonic clock.
// Derived from ps5-native-app-boilerplate's self-update kit, as used by
// Prospero Store - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// self_update_start() spawns its own worker thread and calls exactly three of
// these hooks: open_helper() (send /app0/self-updater.elf to the console's
// payload loader on loopback port 9021 and keep the connection as the
// channel), download() (stream the release zip through the sink, refusing
// more than the offer's size and only from the kit's allowlist) and now_ms().
// The catalog-check hooks (fetch/verify/sequences) belong to Prospero's
// signed-catalog flow, which this app does not use — its update check is the
// GitHub release check in updater.cpp — so they fail closed.

#include "app/self_update_ps5.hpp"

#include "app/console_tls.hpp"
#include "platform/ps5/system.hpp"

#include <curl/curl.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <fcntl.h>
#include <unistd.h>

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

extern "C"
{
    int sceKernelOpen(const char *path, int flags, mode_t mode);
    int sceKernelClose(int descriptor);
    std::int64_t sceKernelRead(int descriptor, void *buffer, std::size_t length);
    int sceNetConnect(int socket, const void *address, std::uint32_t address_length);
    int sceNetSend(int socket, const void *data, std::size_t length, int flags);
    int sceNetRecv(int socket, void *data, std::size_t length, int flags);
    int sceNetSetsockopt(int socket, int level, int option, const void *value, std::uint32_t size);
    int sceNetSocket(const char *name, int domain, int type, int protocol);
    int sceNetSocketClose(int socket);
}

namespace alquran::self_update_console
{
namespace
{

constexpr const char *kHelperPath = "/app0/self-updater.elf";
constexpr const char *kCaBundle = "/app0/assets/certs/cacert.pem";
// The helper ELF is streamed to the loader in chunks of this size. The chunk
// buffer must live on the heap, not the stack — see submit() below.
constexpr std::size_t kHelperChunkBytes = 65536;

// The loader's address block, as the console's net stack expects it: the port
// in both byte orders, loopback as 0x0100007f (little-endian 127.0.0.1).
struct NetSockaddrIn
{
    std::uint8_t length;
    std::uint8_t family;
    std::uint16_t port;
    std::uint32_t address;
    std::uint16_t virtual_port;
    std::uint8_t zero[6];
};

bool send_all(int socket, const std::uint8_t *data, std::size_t size)
{
    while (size)
    {
        const int count = sceNetSend(socket, data, size, 0);
        if (count <= 0)
            return false;
        data += count;
        size -= static_cast<std::size_t>(count);
    }
    return true;
}

// The loader reads the program up to the end of its section table and gives
// the rest of the connection to the program as its standard input and output.
bool submit(int socket, int program)
{
    constexpr int socket_level = 0xffff;
    // The helper reports five times a second; half a minute of silence means
    // it is gone.
    constexpr int timeout_us = 30000000;
    constexpr int connect_us = 5000000;
    if (sceNetSetsockopt(socket, socket_level, 0x1105, &timeout_us, sizeof(timeout_us)) < 0 ||
        sceNetSetsockopt(socket, socket_level, 0x1106, &timeout_us, sizeof(timeout_us)) < 0 ||
        sceNetSetsockopt(socket, socket_level, 0x1109, &connect_us, sizeof(connect_us)) < 0)
    {
        hui::sys::log("[self-update] loader: the socket options were refused");
        return false;
    }
    constexpr std::uint16_t port = 9021;
    const NetSockaddrIn address{sizeof(NetSockaddrIn),
                                2,
                                static_cast<std::uint16_t>((port << 8) | (port >> 8)),
                                0x0100007f,
                                0,
                                {0}};
    if (const int result = sceNetConnect(socket, &address, sizeof(address)); result < 0)
    {
        hui::sys::log("[self-update] loader: no answer (0x%08x) — is the payload loader running?",
                      static_cast<unsigned>(result));
        return false;
    }
    // Heap, never stack: submit() runs on the kit's worker thread, which
    // pthread_create gives the small default stack, and a 64 KiB frame
    // buffer there overflows the guard page — that SIGSEGV killed the first
    // hardware run of the update flow (fault write below the frame base).
    std::uint8_t *const buffer = static_cast<std::uint8_t *>(::malloc(kHelperChunkBytes));
    if (buffer == nullptr)
    {
        hui::sys::log("[self-update] loader: no memory for the helper chunk buffer");
        return false;
    }
    bool done = false;
    for (;;)
    {
        const auto count = sceKernelRead(program, buffer, kHelperChunkBytes);
        if (count == 0)
        {
            done = true;
            break;
        }
        if (count < 0 || !send_all(socket, buffer, static_cast<std::size_t>(count)))
        {
            hui::sys::log("[self-update] loader: the helper could not be sent");
            break;
        }
    }
    ::free(buffer);
    return done;
}

struct Channel
{
    int socket = -1;
};

long channel_send(void *user, const void *data, std::size_t size)
{
    return sceNetSend(static_cast<Channel *>(user)->socket, data, size, 0);
}

long channel_receive(void *user, void *data, std::size_t size)
{
    return sceNetRecv(static_cast<Channel *>(user)->socket, data, size, 0);
}

void channel_close(void *user)
{
    auto *channel = static_cast<Channel *>(user);
    if (channel->socket >= 0)
        sceNetSocketClose(channel->socket);
    delete channel;
}

int open_helper(void *, self_update_channel *out)
{
    const int program = sceKernelOpen(kHelperPath, O_RDONLY, 0);
    if (program < 0)
    {
        hui::sys::log("[self-update] the helper is missing at %s (0x%08x)", kHelperPath,
                      static_cast<unsigned>(program));
        return 0;
    }
    const int socket = sceNetSocket("alquran_update", 2, 1, 6);
    if (socket < 0)
    {
        hui::sys::log("[self-update] no socket for the helper (0x%08x)",
                      static_cast<unsigned>(socket));
        sceKernelClose(program);
        return 0;
    }
    const bool sent = submit(socket, program);
    sceKernelClose(program);
    if (!sent)
    {
        sceNetSocketClose(socket);
        return 0;
    }
    auto *channel = new Channel{socket};
    out->send = channel_send;
    out->receive = channel_receive;
    out->close = channel_close;
    out->user = channel;
    return 1;
}

// ---- the download ----

struct DownloadState
{
    self_update_sink sink = nullptr;
    void *sink_user = nullptr;
    std::uint64_t received = 0;
    std::uint64_t limit = 0;
};

std::size_t download_write(char *data, std::size_t size, std::size_t nmemb, void *user)
{
    auto *state = static_cast<DownloadState *>(user);
    const std::size_t total = size * nmemb;
    if (state->received + total > state->limit)
        return 0; // more than the offer's size; the kit re-checks, fail here first
    if (state->sink == nullptr || state->sink(state->sink_user, data, total) != 1)
        return 0; // cancelled, or the helper stopped: abort the transfer
    state->received += total;
    return total;
}

// The redirect target, captured case-insensitively; redirects are walked by
// hand so every hop passes the kit's allowlist.
std::size_t capture_location(char *buffer, std::size_t size, std::size_t nmemb, void *user)
{
    auto *location = static_cast<std::string *>(user);
    const std::size_t total = size * nmemb;
    std::string line(buffer, total);
    std::string lower = line;
    for (char &c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.compare(0, 9, "location:") == 0 && line.size() > 9)
    {
        std::string value = line.substr(9);
        const std::size_t begin = value.find_first_not_of(" \t\r\n");
        const std::size_t end = value.find_last_not_of(" \t\r\n");
        *location =
            begin == std::string::npos ? std::string{} : value.substr(begin, end - begin + 1);
    }
    return total;
}

// SO_LINGER {1, 0}: close() sends RST and returns at once — the pack fetcher's
// finding, that cleanup can otherwise block on the peer's keep-alive timer.
int update_sockopt(void *, curl_socket_t fd, curlsocktype purpose)
{
    if (purpose == CURLSOCKTYPE_IPCXN)
    {
        struct linger lng
        {
        };
        lng.l_onoff = 1;
        lng.l_linger = 0;
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lng, sizeof(lng));
        struct timeval tv
        {
        };
        tv.tv_sec = 2;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    return 0;
}

// The console's CA bundle, when it is on disk (the same rule as the pack
// fetcher's).
std::string ca_path()
{
    struct stat info
    {
    };
    if (stat(kCaBundle, &info) == 0 && info.st_size > 0)
        return kCaBundle;
    hui::sys::log("[self-update] no CA bundle at %s; TLS may fail", kCaBundle);
    return {};
}

int download(void *, const char *url, std::uint64_t limit, self_update_sink sink, void *sink_user)
{
    if (!self_update_url_allowed(url, 0))
    {
        hui::sys::log("[self-update] refused: %s is not an allowed release address", url);
        return -1;
    }
    DownloadState state{sink, sink_user, 0, limit};
    const std::string ca = ca_path();
    std::string current = url;
    for (int hop = 0; hop < 4; ++hop)
    {
        std::string location;
        char error[CURL_ERROR_SIZE] = {0};
        CURL *easy = curl_easy_init();
        if (easy == nullptr)
            return -1;
        // The same console transport as the pack fetcher: the console's TLS
        // policy through the callback, the app's CA bundle, the stall guards.
        curl_easy_setopt(easy, CURLOPT_URL, current.c_str());
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(easy, CURLOPT_FRESH_CONNECT, 1L);
        curl_easy_setopt(easy, CURLOPT_SOCKOPTFUNCTION, update_sockopt);
        curl_easy_setopt(easy, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_USERAGENT, "AlQuran/1.0 (PS5 homebrew)");
        curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, error);
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 512L);
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 30L);
        if (!ca.empty())
            curl_easy_setopt(easy, CURLOPT_CAINFO, ca.c_str());
        curl_easy_setopt(easy, CURLOPT_SSL_CTX_FUNCTION, console_tls::ssl_ctx_callback);
        curl_easy_setopt(easy, CURLOPT_SSL_CTX_DATA, &ca);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, download_write);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, &state);
        curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, capture_location);
        curl_easy_setopt(easy, CURLOPT_HEADERDATA, &location);
        const CURLcode result = curl_easy_perform(easy);
        long status = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(easy);
        if (result != CURLE_OK)
        {
            hui::sys::log("[self-update] download failed: %s",
                          error[0] != '\0' ? error : curl_easy_strerror(result));
            return -1;
        }
        if (status >= 300 && status < 400 && !location.empty())
        {
            if (!self_update_url_allowed(location.c_str(), 1))
            {
                hui::sys::log("[self-update] refused the redirect to %s", location.c_str());
                return -1;
            }
            current = location;
            continue;
        }
        if (status != 200)
        {
            hui::sys::log("[self-update] the download answered %ld", status);
            return -1;
        }
        return 0; // the kit re-checks the size and the digest
    }
    hui::sys::log("[self-update] too many redirects for %s", url);
    return -1;
}

// ---- the catalog-check hooks: this app checks against GitHub releases ----

int no_fetch(void *, const char *, char *, std::size_t, std::size_t *, int *)
{
    return -1;
}
int no_verify(void *, const unsigned char *, const unsigned char *, const void *, std::size_t)
{
    return 0;
}
int no_sequence(void *, std::uint64_t *)
{
    return 0;
}
int no_save(void *, std::uint64_t)
{
    return 0;
}
std::uint64_t now_ms(void *)
{
    return static_cast<std::uint64_t>(hui::sys::monotonic_us() / 1000);
}

const self_update_platform k_platform = {no_fetch,    download, no_verify, open_helper,
                                         no_sequence, no_save,  now_ms,    nullptr};

} // namespace

const self_update_platform *platform()
{
    return &k_platform;
}

} // namespace alquran::self_update_console