// Al-Quran - The pack fetcher's curl side: one TLS policy for every handle
// (the console's, via console_tls.hpp), the same SO_LINGER teardown the
// update manager uses so cleanup never blocks on a peer's idle timer, and
// the OpenSSL sha256 the registry's digests are checked with.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/pack_fetch.hpp"

#include "app/console_tls.hpp"
#include "platform/ps5/system.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

namespace alquran::fetch
{

namespace
{

constexpr const char *kCaBundle = "/app0/assets/certs/cacert.pem";
// A registry response is a few tens of KB; anything beyond this is an error
// page or an attack, not a registry.
constexpr std::size_t kMaxBody = 8u << 20;

// The bundled CA bundle when the install shipped it, "" otherwise (the
// console's TLS callback still installs the policy; curl just has no root
// store of its own in the sandbox).
const std::string &ca_bundle_path()
{
    static const std::string path = []
    {
        struct stat info
        {
        };
        if (stat(kCaBundle, &info) == 0 && info.st_size > 0)
            return std::string(kCaBundle);
        hui::sys::log("[packs] no CA bundle at %s; TLS may fail", kCaBundle);
        return std::string();
    }();
    return path;
}

// SO_LINGER {1, 0} makes close() send RST and return at once; every byte of
// a completed transfer is already on disk before cleanup runs. (Same finding
// as the update manager: curl_easy_cleanup can otherwise block on the peer's
// idle timer for its full keep-alive.)
int an_sockopt(void * /*clientp*/, curl_socket_t fd, curlsocktype purpose)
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
    return CURL_SOCKOPT_OK;
}

// One handle plus its header list, both freed together. The slist is NOT
// owned by the handle: curl_easy_cleanup leaves it to the caller.
struct handle_guard
{
    CURL *handle = nullptr;
    curl_slist *headers = nullptr;

    ~handle_guard()
    {
        if (headers != nullptr)
            curl_slist_free_all(headers);
        if (handle != nullptr)
            curl_easy_cleanup(handle);
    }

    handle_guard() = default;
    handle_guard(const handle_guard &) = delete;
    handle_guard &operator=(const handle_guard &) = delete;
};

// Every handle this module opens gets the console's TLS policy and the same
// timeout shape the update manager uses, plus a low-speed abort so a stalled
// pack fails the picker's worker instead of hanging it forever.
bool open_handle(const std::string &url, char *error_buffer, handle_guard *guard)
{
    guard->handle = curl_easy_init();
    if (guard->handle == nullptr)
        return false;
    // A reference to the process-lifetime static, never a local copy: the
    // TLS callback reads this string inside curl_easy_perform, long after
    // open_handle has returned. A copy dangled there — the first on-console
    // registry fetch crashed in the SSL callback (use-after-free).
    const std::string &ca = ca_bundle_path();
    guard->headers = curl_slist_append(nullptr, "Connection: close");
    curl_easy_setopt(guard->handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(guard->handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(guard->handle, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(guard->handle, CURLOPT_FRESH_CONNECT, 1L);
    curl_easy_setopt(guard->handle, CURLOPT_SOCKOPTFUNCTION, an_sockopt);
    curl_easy_setopt(guard->handle, CURLOPT_SOCKOPTDATA, nullptr);
    if (guard->headers != nullptr)
        curl_easy_setopt(guard->handle, CURLOPT_HTTPHEADER, guard->headers);
    curl_easy_setopt(guard->handle, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
    curl_easy_setopt(guard->handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(guard->handle, CURLOPT_USERAGENT, "AlQuran/1.0 (PS5 homebrew)");
    curl_easy_setopt(guard->handle, CURLOPT_ERRORBUFFER, error_buffer);
    curl_easy_setopt(guard->handle, CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(guard->handle, CURLOPT_LOW_SPEED_TIME, 30L);
    if (!ca.empty())
        curl_easy_setopt(guard->handle, CURLOPT_CAINFO, ca.c_str());
    curl_easy_setopt(guard->handle, CURLOPT_SSL_CTX_FUNCTION, console_tls::ssl_ctx_callback);
    curl_easy_setopt(guard->handle, CURLOPT_SSL_CTX_DATA, &ca);
    curl_easy_setopt(guard->handle, CURLOPT_SSL_VERIFYPEER, 0L);
    return true;
}

std::string transfer_error(const char *error_buffer, CURLcode code)
{
    return error_buffer[0] != '\0' ? std::string(error_buffer)
                                   : std::string(curl_easy_strerror(code));
}

std::size_t append_to_string(char *data, std::size_t size, std::size_t nmemb, void *user)
{
    std::string *out = static_cast<std::string *>(user);
    if (out->size() + size * nmemb > kMaxBody)
        return 0; // a short write aborts curl
    out->append(data, size * nmemb);
    return size * nmemb;
}

struct file_sink
{
    std::FILE *file = nullptr;
    std::atomic<long long> *got = nullptr;
    // The callback thread's running total; the atomic mirrors it for the
    // frame thread's progress row.
    long long written = 0;
};

std::size_t write_to_file(char *data, std::size_t size, std::size_t nmemb, void *user)
{
    file_sink *sink = static_cast<file_sink *>(user);
    const std::size_t chunk = size * nmemb;
    const std::size_t written = std::fwrite(data, size, nmemb, sink->file);
    if (written == chunk && sink->got != nullptr)
    {
        sink->written += static_cast<long long>(written);
        sink->got->store(sink->written, std::memory_order_relaxed);
    }
    return written;
}

} // namespace

bool sha256_file(const std::string &path, std::string *hex, std::string *error)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx == nullptr)
    {
        *error = "digest context allocation failed";
        return false;
    }
    bool ok = false;
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        *error = std::string("open: ") + std::strerror(errno);
    else if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1)
        *error = "digest init failed";
    else
    {
        std::vector<unsigned char> buffer(1u << 20);
        bool read_failed = false;
        for (;;)
        {
            const std::size_t got = std::fread(buffer.data(), 1, buffer.size(), file);
            if (got > 0 && EVP_DigestUpdate(ctx, buffer.data(), got) != 1)
            {
                *error = "digest update failed";
                break;
            }
            if (got < buffer.size())
            {
                if (std::ferror(file) != 0)
                {
                    *error = "read failed mid-file";
                    read_failed = true;
                }
                else
                    ok = true;
                break;
            }
        }
        if (ok)
        {
            unsigned char digest[EVP_MAX_MD_SIZE];
            unsigned int length = 0;
            if (EVP_DigestFinal_ex(ctx, digest, &length) == 1 && length == 32)
            {
                static constexpr char kDigits[] = "0123456789abcdef";
                hex->assign(64, '0');
                for (unsigned int i = 0; i < 32; ++i)
                {
                    (*hex)[2 * i] = kDigits[digest[i] >> 4];
                    (*hex)[2 * i + 1] = kDigits[digest[i] & 0x0F];
                }
            }
            else
                *error = "digest final failed";
        }
        else if (!read_failed && error->empty())
            *error = "read failed";
    }
    if (file != nullptr)
        std::fclose(file);
    EVP_MD_CTX_free(ctx);
    return ok;
}

bool fetch_string(const std::string &url, std::string *body, std::string *error)
{
    char error_buffer[CURL_ERROR_SIZE] = {0};
    handle_guard guard;
    if (!open_handle(url, error_buffer, &guard))
    {
        *error = "curl init failed";
        return false;
    }
    body->clear();
    curl_easy_setopt(guard.handle, CURLOPT_WRITEFUNCTION, append_to_string);
    curl_easy_setopt(guard.handle, CURLOPT_WRITEDATA, body);
    const CURLcode code = curl_easy_perform(guard.handle);
    if (code != CURLE_OK)
    {
        *error = transfer_error(error_buffer, code);
        return false;
    }
    if (body->empty())
    {
        *error = "empty response";
        return false;
    }
    return true;
}

bool fetch_file(const std::string &url, const std::string &dest_path, std::atomic<long long> *got,
                std::string *error)
{
    char error_buffer[CURL_ERROR_SIZE] = {0};
    handle_guard guard;
    if (!open_handle(url, error_buffer, &guard))
    {
        *error = "curl init failed";
        return false;
    }
    std::FILE *file = std::fopen(dest_path.c_str(), "wb");
    if (file == nullptr)
    {
        *error = std::string("open: ") + std::strerror(errno);
        return false;
    }
    file_sink sink;
    sink.file = file;
    sink.got = got;
    curl_easy_setopt(guard.handle, CURLOPT_WRITEFUNCTION, write_to_file);
    curl_easy_setopt(guard.handle, CURLOPT_WRITEDATA, &sink);
    const CURLcode code = curl_easy_perform(guard.handle);
    std::fclose(file);
    if (code != CURLE_OK)
    {
        *error = transfer_error(error_buffer, code);
        return false;
    }
    return true;
}

} // namespace alquran::fetch