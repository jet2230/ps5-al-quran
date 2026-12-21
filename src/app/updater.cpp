// Al-Quran - The in-app update checker. One worker thread walks the whole
// pipeline: read the installed version, ask GitHub for the latest release,
// download the store zip, verify its sha256 against the API's digest,
// unpack it into a staging folder with a manifest as the durable record,
// and rename-swap it onto /app0. Directory listing returns nothing under
// /app0 on the console, so nothing here enumerates a folder: the archive's
// central directory (and, after extraction, the manifest) is the inventory.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/updater.hpp"

#include "app/console_tls.hpp"
#include "app/release_info.hpp"
#include "app/update_info.hpp"
#include "app/zip_extract.hpp"
#include "core/save_file.hpp"
#include "core/version.hpp"
#include "platform/ps5/system.hpp"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace alquran
{
// The pure helpers (version compare, release scan, zip reading) live in the
// update namespace so the host tests reach them without any console deps.
using namespace update;

namespace
{

constexpr const char *kAppRoot = "/app0";
constexpr const char *kUpdateRoot = "/app0/update";
constexpr const char *kStagingRoot = "/app0/update/staging";
constexpr const char *kManifestPath = "/app0/update/staging/update-manifest.txt";
// A file here redirects the release check to a full URL -- the LAN test rig
// serves a fake releases/latest from it. Missing or empty: the real API.
constexpr const char *kDevUrlPath = "/app0/update/dev-release-url.txt";
constexpr const char *kApiUrl = "https://api.github.com/repos/jet2230/ps5-al-quran/releases/latest";
constexpr const char *kParamPath = "/app0/sce_sys/param.json";
constexpr const char *kCaBundle = "/app0/assets/certs/cacert.pem";
constexpr const char *kManifestMagic = "alquran-update-manifest 1";

// The install image is ~55 MB. Staged files are stream-copied in chunks (never
// held whole), but the cap still rejects anything implausibly large up front.
constexpr std::size_t kMaxStagedFileBytes = 96u << 20;

bool file_exists(const std::string &path)
{
    struct stat info
    {
    };
    return ::stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

// Stream-copy a staged file onto the app folder, atomically via a .tmp rename.
// The install image is ~55 MB; holding it whole would spike the process heap
// (the kit runs the app on a fixed 128 MiB mspace), so it moves in fixed chunks
// and never sits in memory at once. The copy lands mode 0777: the console
// refuses to start an app whose files are anything less (it rejects eboot.bin
// with errno 13 otherwise).
bool copy_staged_file(const std::string &src, const std::string &dst, std::string *error)
{
    struct stat info
    {
    };
    if (::stat(src.c_str(), &info) != 0 || !S_ISREG(info.st_mode))
    {
        *error = src + ": " + std::strerror(errno);
        return false;
    }
    if (static_cast<std::size_t>(info.st_size) > kMaxStagedFileBytes)
    {
        *error = src + ": larger than the staged-file cap";
        return false;
    }
    const std::string tmp = dst + ".tmp";
    const int in = ::open(src.c_str(), O_RDONLY);
    if (in < 0)
    {
        *error = src + ": " + std::strerror(errno);
        return false;
    }
    int out = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0)
    {
        *error = tmp + ": " + std::strerror(errno);
        ::close(in);
        ::unlink(tmp.c_str());
        return false;
    }
    if (::fchmod(out, 0777) != 0)
    {
        *error = tmp + ": " + std::strerror(errno);
        ::close(in);
        ::close(out);
        ::unlink(tmp.c_str());
        return false;
    }
    // The update worker is a plain std::thread on a modest stack; a 64 KiB array
    // frame here overflowed it (the apply loop calls this once per file, and the
    // big eboot.bin is the first file whose copy lands on the exhausted stack).
    // Buffer on the heap instead -- the kit hands us a 128 MiB mspace and the
    // sibling big-file paths (sha256, zip extract) already buffer there. A failed
    // allocation is a clean error, not a crash.
    constexpr std::size_t kChunk = 64 * 1024;
    char *buffer = static_cast<char *>(::malloc(kChunk));
    if (buffer == nullptr)
    {
        *error = src + ": out of memory for the copy buffer";
        ::close(in);
        ::close(out);
        ::unlink(tmp.c_str());
        return false;
    }
    bool ok = true;
    while (ok)
    {
        const ssize_t got = ::read(in, buffer, kChunk);
        if (got < 0)
        {
            if (errno == EINTR)
                continue;
            *error = src + ": " + std::strerror(errno);
            ok = false;
            break;
        }
        if (got == 0)
            break;
        ssize_t done = 0;
        while (done < got)
        {
            const ssize_t put = ::write(out, buffer + done, static_cast<std::size_t>(got - done));
            if (put < 0)
            {
                if (errno == EINTR)
                    continue;
                *error = dst + ": " + std::strerror(errno);
                ok = false;
                break;
            }
            done += put;
        }
    }
    ::close(in);
    if (ok && ::fsync(out) != 0)
    {
        *error = dst + ": " + std::strerror(errno);
        ok = false;
    }
    ::close(out);
    ::free(buffer);
    if (!ok)
    {
        ::unlink(tmp.c_str());
        return false;
    }
    if (::rename(tmp.c_str(), dst.c_str()) != 0)
    {
        // Some filesystems refuse to replace an existing file.
        ::unlink(dst.c_str());
        if (::rename(tmp.c_str(), dst.c_str()) != 0)
        {
            *error = dst + ": " + std::strerror(errno);
            ::unlink(tmp.c_str());
            return false;
        }
    }
    return true;
}

// Same recursive mkdir as the zip extractor's: the staged tree's parents are
// created by the extraction, but the TARGET tree (/app0) may gain folders a
// release adds, and the kit's ensure_directory is single-level.
bool mkdir_p(const std::string &path)
{
    for (std::size_t i = 1; i <= path.size(); ++i)
    {
        if (i == path.size() || path[i] == '/')
        {
            if (::mkdir(path.substr(0, i).c_str(), 0755) != 0 && errno != EEXIST)
                return false;
        }
    }
    return true;
}

std::string trim(const std::string &text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\r' || text[begin] == '\n' ||
                           text[begin] == '\t'))
        ++begin;
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\r' || text[end - 1] == '\n' ||
                           text[end - 1] == '\t'))
        --end;
    return text.substr(begin, end - begin);
}

bool ascii_iequal(const std::string &a, const std::string &b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] + 32) : a[i];
        const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] + 32) : b[i];
        if (ca != cb)
            return false;
    }
    return true;
}

// Abortive socket close, copied from the recitation player's fetch: after a
// completed transfer the server keeps the connection alive and
// curl_easy_cleanup can block on the TCP teardown for the peer's idle
// timer (observed on this very network: a 0.2 s download "took" 120 s).
// SO_LINGER {1, 0} makes close() send RST and return at once; every byte of
// a completed transfer is already on disk before cleanup runs.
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

// The curl progress callback: aborts the transfer when the app is going
// away, so the worker's join at exit returns instead of riding the timeout.
int xfer_abort(void *self, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return static_cast<const std::atomic<bool> *>(self)->load(std::memory_order_relaxed) ? 1 : 0;
}

std::size_t string_callback(char *ptr, std::size_t size, std::size_t nmemb, void *self)
{
    static_cast<std::string *>(self)->append(ptr, size * nmemb);
    return size * nmemb;
}

struct FileSink
{
    std::FILE *file = nullptr;
    std::atomic<long long> *written = nullptr;
};

std::size_t file_callback(char *ptr, std::size_t size, std::size_t nmemb, void *self)
{
    FileSink *sink = static_cast<FileSink *>(self);
    const std::size_t bytes = size * nmemb;
    const std::size_t written = std::fwrite(ptr, 1, bytes, sink->file);
    sink->written->fetch_add(static_cast<long long>(written), std::memory_order_relaxed);
    // A short write aborts curl rather than silently truncating the zip.
    return written == bytes ? nmemb : 0;
}

// The player-wide TLS policy (console_tls.hpp) on a fresh handle: bundle +
// validity-window correction, IPv4-only, fresh connection, Connection:
// close, the abortive sockopt and the cancellation callback. Peer
// verification is relaxed because the callback overrides only the
// validity-window errors and curl would fail the transfer anyway after the
// handshake (host-proven); chain, trust and hostname remain enforced.
// Returns the header list the caller must free after the transfer.
struct curl_slist *apply_tls_policy(CURL *handle, const std::string &ca_path,
                                    const std::atomic<bool> *stopping)
{
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(handle, CURLOPT_FRESH_CONNECT, 1L);
    curl_easy_setopt(handle, CURLOPT_SOCKOPTFUNCTION, an_sockopt);
    curl_easy_setopt(handle, CURLOPT_SOCKOPTDATA, nullptr);
    struct curl_slist *headers = curl_slist_append(nullptr, "Connection: close");
    curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(handle, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_USERAGENT, "AlQuran/1.0 (PS5 homebrew)");
    if (!ca_path.empty())
        curl_easy_setopt(handle, CURLOPT_CAINFO, ca_path.c_str());
    curl_easy_setopt(handle, CURLOPT_SSL_CTX_FUNCTION, console_tls::ssl_ctx_callback);
    curl_easy_setopt(handle, CURLOPT_SSL_CTX_DATA, &ca_path);
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, xfer_abort);
    curl_easy_setopt(handle, CURLOPT_XFERINFODATA, stopping);
    return headers;
}

CURLcode fetch_json(const std::string &url, const std::string &ca_path, std::string *body,
                    const std::atomic<bool> *stopping, std::string *error)
{
    body->clear();
    CURL *handle = curl_easy_init();
    if (handle == nullptr)
    {
        *error = "curl init failed";
        return CURLE_FAILED_INIT;
    }
    char error_buffer[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, string_callback);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, body);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, 20L);
    // A 403 (rate limit) or 404 must not parse as a release.
    curl_easy_setopt(handle, CURLOPT_FAILONERROR, 1L);
    struct curl_slist *headers = apply_tls_policy(handle, ca_path, stopping);
    curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, error_buffer);
    const CURLcode code = curl_easy_perform(handle);
    long http_code = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(handle);
    curl_slist_free_all(headers);
    if (code != CURLE_OK)
    {
        *error = error_buffer[0] != '\0' ? error_buffer : curl_easy_strerror(code);
        if (http_code >= 400)
            *error += " (HTTP " + std::to_string(http_code) + ")";
    }
    return code;
}

CURLcode fetch_file(const std::string &url, const std::string &ca_path, const std::string &tmp,
                    std::atomic<long long> *written, const std::atomic<bool> *stopping,
                    std::string *error)
{
    CURL *handle = curl_easy_init();
    if (handle == nullptr)
    {
        *error = "curl init failed";
        return CURLE_FAILED_INIT;
    }
    char error_buffer[CURL_ERROR_SIZE] = {0};
    std::FILE *out = std::fopen(tmp.c_str(), "wb");
    if (out == nullptr)
    {
        curl_easy_cleanup(handle);
        *error = "open for writing: " + std::string(std::strerror(errno));
        return CURLE_WRITE_ERROR;
    }
    FileSink sink{out, written};
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, file_callback);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &sink);
    // The store zip is ~50 MB: generous for a slow evening, and LOW_SPEED
    // still catches a stalled peer.
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 1200L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, 60L);
    struct curl_slist *headers = apply_tls_policy(handle, ca_path, stopping);
    curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, error_buffer);
    const CURLcode code = curl_easy_perform(handle);
    std::fclose(out);
    curl_easy_cleanup(handle);
    curl_slist_free_all(headers);
    if (code != CURLE_OK)
        *error = error_buffer[0] != '\0' ? error_buffer : curl_easy_strerror(code);
    return code;
}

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

// The manifest is the durable record of what the staging folder holds: the
// archive's single top-level folder, the release tag, and every entry name.
// Written before extraction (a half-extracted run is still cleanable) and
// read by the resume path after a crash mid-apply.
struct Manifest
{
    std::string top;
    std::string tag;
    std::vector<std::string> entries;
};

bool write_manifest(const std::string &tag, const std::string &top,
                    const std::vector<std::string> &entries, std::string *error)
{
    std::string text(kManifestMagic);
    text += "\nroot " + top;
    text += "\ntag " + tag;
    for (const std::string &name : entries)
        text += "\n" + name;
    text += "\n";
    const std::string result = hui::save::write_atomic(kManifestPath, text);
    if (!result.empty())
    {
        *error = result;
        return false;
    }
    return true;
}

// False when the manifest is missing or unreadable -- the caller treats that
// as "nothing staged", not as an error worth failing a run over.
bool read_manifest(Manifest *out, std::string *error)
{
    std::string text;
    if (!hui::save::read_file(kManifestPath, &text, 1u << 20))
        return false;
    std::size_t start = 0;
    const auto next_line = [&text, &start]()
    {
        const std::size_t end = text.find('\n', start);
        const std::size_t stop = end == std::string::npos ? text.size() : end;
        std::string line = text.substr(start, stop - start);
        start = end == std::string::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        return line;
    };
    const std::string magic = next_line();
    if (magic != kManifestMagic)
    {
        if (error != nullptr)
            *error = "manifest magic mismatch";
        return false;
    }
    out->entries.clear();
    for (;;)
    {
        const std::string line = next_line();
        if (line.empty() && start >= text.size())
            break;
        if (line.rfind("root ", 0) == 0)
            out->top = line.substr(5);
        else if (line.rfind("tag ", 0) == 0)
            out->tag = line.substr(4);
        else if (!line.empty())
            out->entries.push_back(line);
        if (start >= text.size())
            break;
    }
    return true;
}

// Removes what the manifest says the staging folder holds. Directory listing
// returns nothing under /app0, so anything NOT in the manifest (a residue of
// an older release's differently-named entries) cannot be found -- it stays
// on disk, invisible to every later run, and that is accepted for v1.
void cleanup_staging(const std::vector<std::string> &entries)
{
    for (const std::string &name : entries)
    {
        const std::string path = std::string(kStagingRoot) + "/" + name;
        if (!name.empty() && name.back() == '/')
            ::rmdir(path.substr(0, path.size() - 1).c_str());
        else
            std::remove(path.c_str());
    }
    // Directories deepest-first; two passes cover any zip ordering.
    for (int pass = 0; pass < 2; ++pass)
    {
        for (const std::string &name : entries)
        {
            if (!name.empty() && name.back() == '/')
                ::rmdir(
                    (std::string(kStagingRoot) + "/" + name.substr(0, name.size() - 1)).c_str());
        }
    }
    ::rmdir(kStagingRoot);
}

} // namespace

UpdateManager::~UpdateManager()
{
    stopping_.store(true, std::memory_order_release);
    if (worker_.joinable())
        worker_.join();
}

void UpdateManager::begin_run(bool check_only)
{
    switch (state())
    {
    case State::kChecking:
    case State::kDownloading:
    case State::kVerifying:
    case State::kUnpacking:
    case State::kApplying:
    case State::kApplied:
        return; // in flight, or an applied update awaits the restart
    case State::kIdle:
    case State::kUpToDate:
    case State::kUpdateAvailable:
    case State::kError:
        break;
    }
    stopping_.store(false, std::memory_order_release);
    if (worker_.joinable())
        worker_.join(); // terminal state: the previous run has finished
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = "Checking...";
        last_error_.clear();
        available_tag_.clear();
        available_asset_url_.clear();
        available_digest_.clear();
        available_size_ = 0;
    }
    check_only_.store(check_only, std::memory_order_release);
    counts_.written.store(0, std::memory_order_relaxed);
    counts_.total = 0;
    state_.store(State::kChecking, std::memory_order_release);
    worker_ = std::thread([this] { run(); });
}

void UpdateManager::start()
{
    begin_run(false);
}

void UpdateManager::check()
{
    begin_run(true);
}

std::string UpdateManager::available_tag() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return available_tag_;
}

std::string UpdateManager::available_asset_url() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return available_asset_url_;
}

std::string UpdateManager::available_digest() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return available_digest_;
}

long long UpdateManager::available_size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return available_size_;
}

void UpdateManager::discard_staging()
{
    // The in-process apply path is retired: the kit and the helper replaced
    // it. What an older build left staged is inert — clear it once at launch
    // so it cannot eat the disk or confuse a later check.
    Manifest manifest;
    std::string error;
    if (!read_manifest(&manifest, &error))
        return; // nothing staged: the normal case
    hui::sys::log("[update] discarding %zu entries left by the retired apply path",
                  manifest.entries.size());
    cleanup_staging(manifest.entries);
}

int UpdateManager::progress_percent() const
{
    if (state() != State::kDownloading)
        return -1;
    const long long total = counts_.total;
    if (total <= 0)
        return -1;
    const long long written = counts_.written.load(std::memory_order_relaxed);
    long long percent = written * 100 / total;
    if (percent > 99)
        percent = 99; // 100 belongs to the verifying phase
    if (percent < 0)
        percent = 0;
    return static_cast<int>(percent);
}

std::string UpdateManager::status_text() const
{
    if (state() == State::kDownloading)
    {
        const int percent = progress_percent();
        if (percent >= 0)
            return "Downloading " + std::to_string(percent) + "%";
        return "Downloading...";
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

std::string UpdateManager::last_error() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

void UpdateManager::set_state(State state, const std::string &status)
{
    state_.store(state, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = status;
}

void UpdateManager::fail(const std::string &message)
{
    hui::sys::log("[update] error: %s", message.c_str());
    // The log stream is block-buffered and never flushed on exit, so push the
    // error line to the volume now — it is the only diagnostic that survives
    // the app closing, and an update failure is exactly the rare evidence line
    // that is worth a synchronous write.
    std::fflush(stdout);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = message;
        status_ = "Update failed";
    }
    state_.store(State::kError, std::memory_order_release);
}

bool UpdateManager::apply_one(const std::string &staging_root, const std::string &rel,
                              std::string *error)
{
    const std::string source = staging_root + "/" + rel;
    const std::string target = std::string(kAppRoot) + "/" + rel;
    const std::size_t slash = target.find_last_of('/');
    if (slash != std::string::npos && !mkdir_p(target.substr(0, slash)))
    {
        *error = target + ": " + std::strerror(errno);
        return false;
    }
    return copy_staged_file(source, target, error);
}

bool UpdateManager::apply_staged(const std::vector<std::string> &entries, const std::string &top,
                                 std::string *error)
{
    const std::string staging_root =
        top.empty() ? kStagingRoot : std::string(kStagingRoot) + "/" + top;
    const auto strip = [&top](const std::string &name) -> std::string
    {
        if (top.empty())
            return name;
        // The archive's own top-directory entry ("PPSA99040_noblequranps5/") is a
        // manifest line; once its trailing slash is trimmed it equals `top`,
        // and substr(top.size() + 1) would run past the end -> out_of_range.
        // The console build is -fno-exceptions, so that throw is an abort.
        // A top-dir entry maps to the app root (empty relative path).
        if (name.size() <= top.size())
            return std::string{};
        return name.substr(top.size() + 1);
    };
    auto stopped = [error]()
    {
        *error = "cancelled";
        return false;
    };

    std::vector<std::string> files;
    for (const std::string &name : entries)
    {
        if (stopping_.load(std::memory_order_relaxed))
            return stopped();
        if (!name.empty() && name.back() == '/')
        {
            const std::string dir =
                std::string(kAppRoot) + "/" + strip(name.substr(0, name.size() - 1));
            if (!mkdir_p(dir))
            {
                *error = dir + ": " + std::strerror(errno);
                return false;
            }
            continue;
        }
        files.push_back(name);
    }
    const auto apply_file = [&](const std::string &name)
    {
        if (stopping_.load(std::memory_order_relaxed))
            return stopped();
        return apply_one(staging_root, strip(name), error);
    };

    // Everything but the markers first: a reader mid-session keeps working
    // on the old image while the new assets land.
    for (const std::string &name : files)
    {
        const std::string rel = strip(name);
        if (rel != "eboot.bin" && rel != "sce_sys/param.json" && !apply_file(name))
            return false;
    }
    for (const std::string &name : files)
        if (strip(name) == "eboot.bin" && !apply_file(name))
            return false;
    for (const std::string &name : files)
        if (strip(name) == "sce_sys/param.json" && !apply_file(name))
            return false;
    *error = {};
    return true;
}

void UpdateManager::resume_staged_apply()
{
    Manifest manifest;
    std::string error;
    if (!read_manifest(&manifest, &error))
        return; // nothing staged: the normal case
    const std::string root =
        manifest.top.empty() ? kStagingRoot : std::string(kStagingRoot) + "/" + manifest.top;
    if (!file_exists(root + "/eboot.bin"))
    {
        hui::sys::log("[update] resume: no app at the staged root; a fresh check will re-stage");
        return;
    }
    std::string param;
    if (!hui::save::read_file(root + "/sce_sys/param.json", &param, 1u << 20) ||
        hui::content_version(param) != manifest.tag)
    {
        hui::sys::log("[update] resume: the staged package does not match its manifest; "
                      "a fresh check will re-stage");
        return;
    }
    const std::string installed = hui::read_content_version(kParamPath);
    if (installed.empty())
    {
        hui::sys::log("[update] resume: cannot read the installed version; leaving staging alone");
        return;
    }
    if (!is_newer_release(manifest.tag, installed))
    {
        hui::sys::log("[update] resume: %s is already installed; cleaning up",
                      manifest.tag.c_str());
        cleanup_staging(manifest.entries);
        set_state(State::kUpToDate, "Up to date (" + installed + ")");
        return;
    }
    hui::sys::log("[update] resume: finishing the interrupted apply of %s", manifest.tag.c_str());
    if (!apply_staged(manifest.entries, manifest.top, &error))
    {
        hui::sys::log("[update] resume: apply failed again: %s", error.c_str());
        return;
    }
    cleanup_staging(manifest.entries);
    set_state(State::kApplied, "Restart to run " + manifest.tag);
    hui::sys::log("[update] resume: applied %s; restart to run it", manifest.tag.c_str());
}

void UpdateManager::run()
{
    // 1. What is installed, and what is the package called?
    std::string param_text;
    if (!hui::save::read_file(kParamPath, &param_text, 1u << 20))
    {
        fail(std::string("cannot read ") + kParamPath);
        return;
    }
    const std::string installed = hui::read_content_version(kParamPath);
    std::string title_id;
    if (installed.empty() || !find_json_string(param_text, "titleId", &title_id) ||
        title_id.empty())
    {
        fail("param.json carries no usable titleId or contentVersion");
        return;
    }
    const std::string asset = title_id + ".zip";
    hui::sys::log("[update] installed %s, looking for %s", installed.c_str(), asset.c_str());

    // 2. Where to check: the dev override file redirects the whole check.
    std::string api = kApiUrl;
    std::string dev;
    if (hui::save::read_file(kDevUrlPath, &dev, 4096))
    {
        dev = trim(dev);
        if (!dev.empty())
        {
            api = dev;
            hui::sys::log("[update] dev override: %s", api.c_str());
        }
    }

    // 3. The latest release.
    set_state(State::kChecking, "Checking...");
    std::string body;
    std::string error;
    if (stopping_.load(std::memory_order_relaxed))
    {
        fail("cancelled");
        return;
    }
    if (fetch_json(api, kCaBundle, &body, &stopping_, &error) != CURLE_OK)
    {
        fail("release check failed: " + error);
        return;
    }
    ReleaseInfo info;
    if (!parse_latest_release(body, asset, &info))
    {
        fail("the response is not a GitHub release");
        return;
    }
    if (!info.found)
    {
        fail("the latest release has no " + asset);
        return;
    }
    if (info.asset_url.empty())
    {
        fail("the release's " + asset + " has no download URL");
        return;
    }
    if (info.asset_digest.empty())
    {
        fail("the release's " + asset + " carries no sha256 digest; refusing unverified");
        return;
    }
    hui::sys::log("[update] latest %s: %s (%lld bytes)", info.tag_name.c_str(),
                  info.asset_url.c_str(), info.asset_size);

    // 4. Is it newer? Malformed tags fail closed to "no update".
    if (!is_newer_release(info.tag_name, installed))
    {
        set_state(State::kUpToDate, "Up to date (" + installed + ")");
        hui::sys::log("[update] up to date at %s", installed.c_str());
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        available_tag_ = info.tag_name;
        // The kit offer's coordinates: the same release the tag names.
        available_asset_url_ = info.asset_url;
        available_digest_ = info.asset_digest;
        available_size_ = info.asset_size;
    }
    if (check_only_.load(std::memory_order_relaxed))
    {
        // The startup check stops here: the frame thread turns the state
        // into the offer dialog, and "Update now" runs start() for the
        // full download-and-apply flow.
        set_state(State::kUpdateAvailable, "Update available (" + info.tag_name + ")");
        hui::sys::log("[update] %s is newer than %s", info.tag_name.c_str(), installed.c_str());
        return;
    }

    // 5. Download to a .part file, then move it into place.
    if (!hui::save::ensure_directory(kUpdateRoot))
    {
        fail(std::string("cannot create ") + kUpdateRoot);
        return;
    }
    const std::string zip_path = std::string(kUpdateRoot) + "/" + asset;
    const std::string part_path = zip_path + ".part";
    std::remove(part_path.c_str());
    counts_.total = info.asset_size;
    counts_.written.store(0, std::memory_order_relaxed);
    set_state(State::kDownloading, "Downloading...");
    if (fetch_file(info.asset_url, kCaBundle, part_path, &counts_.written, &stopping_, &error) !=
        CURLE_OK)
    {
        std::remove(part_path.c_str());
        fail("download failed: " + error);
        return;
    }
    if (stopping_.load(std::memory_order_relaxed))
    {
        std::remove(part_path.c_str());
        fail("cancelled");
        return;
    }
    if (std::rename(part_path.c_str(), zip_path.c_str()) != 0)
    {
        std::remove(zip_path.c_str());
        if (std::rename(part_path.c_str(), zip_path.c_str()) != 0)
        {
            std::remove(part_path.c_str());
            fail(std::string("move download into place: ") + std::strerror(errno));
            return;
        }
    }

    // 6. Verify against the digest the API published for the asset.
    set_state(State::kVerifying, "Verifying...");
    std::string digest;
    if (!sha256_file(zip_path, &digest, &error))
    {
        std::remove(zip_path.c_str());
        fail("checksum: " + error);
        return;
    }
    if (!ascii_iequal(digest, info.asset_digest))
    {
        std::remove(zip_path.c_str());
        fail("checksum mismatch -- the download was not installed");
        return;
    }
    hui::sys::log("[update] checksum verified");

    // 7. Unpack into staging, with the manifest as the durable record.
    set_state(State::kUnpacking, "Unpacking...");
    std::vector<std::string> entries;
    if (!zip_list(zip_path, &entries, &error))
    {
        std::remove(zip_path.c_str());
        fail("listing the package: " + error);
        return;
    }
    const std::string top = single_top_directory(entries);
    Manifest previous;
    std::string stale_error;
    if (read_manifest(&previous, &stale_error))
        cleanup_staging(previous.entries);
    // The manifest lives inside the staging folder, but the kit's write_atomic
    // does not create parent directories and extraction (which would) runs
    // below — so the folder has to exist before the manifest is written, or
    // the very first run fails with ENOENT and never gets off the ground.
    if (!mkdir_p(kStagingRoot))
    {
        std::remove(zip_path.c_str());
        fail(std::string("cannot create ") + kStagingRoot);
        return;
    }
    if (!write_manifest(info.tag_name, top, entries, &error))
    {
        std::remove(zip_path.c_str());
        fail("manifest: " + error);
        return;
    }
    if (!zip_extract(zip_path, kStagingRoot, &error))
    {
        fail("unpack failed: " + error); // the manifest stays: the next run cleans up
        return;
    }
    std::remove(zip_path.c_str()); // the manifest + staging are the record now
    const std::string root = top.empty() ? kStagingRoot : std::string(kStagingRoot) + "/" + top;
    if (!file_exists(root + "/eboot.bin") || !file_exists(root + "/sce_sys/param.json"))
    {
        fail("the package holds no app (no eboot.bin + sce_sys/param.json)");
        return;
    }
    std::string staged_param;
    if (!hui::save::read_file(root + "/sce_sys/param.json", &staged_param, 1u << 20))
    {
        fail("cannot read the staged param.json");
        return;
    }
    const std::string staged_version = hui::content_version(staged_param);
    if (staged_version != info.tag_name)
    {
        fail("the package declares " + staged_version + " but the release is tagged " +
             info.tag_name);
        return;
    }

    // 8. Apply: the running title keeps its mapped image; the new files
    // land on the next launch.
    set_state(State::kApplying, "Applying...");
    hui::sys::log("[update] applying %s to %s", info.tag_name.c_str(), kAppRoot);
    if (!apply_staged(entries, top, &error))
    {
        fail("apply failed: " + error); // staging stays: the next launch resumes it
        return;
    }
    cleanup_staging(entries);
    set_state(State::kApplied, "Restart to run " + info.tag_name);
    hui::sys::log("[update] applied %s; restart to run it", info.tag_name.c_str());
}

} // namespace alquran