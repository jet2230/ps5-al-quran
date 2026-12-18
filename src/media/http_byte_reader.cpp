// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/http_byte_reader.hpp"

#include "app/console_tls.hpp"

#include <cstdio>
#include <cstring>

namespace alquran::media
{

// The recitation fetcher's socket policy, verbatim: abortive close so a
// completed transfer never waits on the peer's TCP teardown, and a bounded
// receive timeout so a stalled TLS shutdown cannot ride the keep-alive timer
// (observed 2026-12-13: a 0.2 s download "took" 120 s).
int hbr_sockopt(void * /*clientp*/, curl_socket_t fd, curlsocktype purpose)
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

// Appends the transfer body into the reader's member vector. The user pointer
// is `this`, which outlives every perform by construction. During the probe a
// range-ignoring server answers 200 with the WHOLE file — the cap refuses it
// and curl aborts the transfer; the headers (the only thing the probe needs)
// have already been captured.
std::size_t hbr_write_cb(char *data, std::size_t size, std::size_t count, void *user)
{
    auto *self = static_cast<HttpByteReader *>(user);
    const std::size_t n = size * count;
    if (self->probing() && self->body().size() >= 4096)
        return 0; // abort: probe bodies are capped, never accumulated
    self->body().insert(self->body().end(), reinterpret_cast<std::uint8_t *>(data),
                        reinterpret_cast<std::uint8_t *>(data) + n);
    return n;
}

// Captures Content-Range / Content-Length during the probe.
std::size_t hbr_header_cb(char *data, std::size_t size, std::size_t count, void *user)
{
    auto *self = static_cast<HttpByteReader *>(user);
    self->note_header(data, size * count);
    return size * count;
}

void HttpByteReader::note_header(const char *line, std::size_t n)
{
    // Canonical server casing, matched case-insensitively on the prefix.
    static const char kRange[] = "content-range:";
    static const char kLength[] = "content-length:";
    auto starts_with_ci = [](const char *s, std::size_t len, const char *prefix)
    {
        for (std::size_t i = 0; prefix[i] != '\0'; ++i)
        {
            if (i >= len)
                return false;
            char a = s[i];
            char b = prefix[i];
            if (a >= 'A' && a <= 'Z')
                a = static_cast<char>(a - 'A' + 'a');
            if (a != b)
                return false;
        }
        return true;
    };
    if (starts_with_ci(line, n, kRange))
    {
        const char *v = line + sizeof(kRange) - 1;
        std::size_t vl = n - (sizeof(kRange) - 1);
        while (vl > 0 && (*v == ' ' || *v == '\t'))
        {
            ++v;
            --vl;
        }
        // Trim at CRLF.
        std::size_t end = vl;
        while (end > 0 && (v[end - 1] == '\r' || v[end - 1] == '\n'))
            --end;
        probe_range_.assign(v, end);
    }
    else if (starts_with_ci(line, n, kLength))
    {
        const char *v = line + sizeof(kLength) - 1;
        const std::size_t vl = n - (sizeof(kLength) - 1);
        long val = 0;
        bool digits = false;
        for (std::size_t i = 0; i < vl; ++i)
        {
            if (v[i] >= '0' && v[i] <= '9')
            {
                val = val * 10 + (v[i] - '0');
                digits = true;
            }
            else if (v[i] == ' ' || v[i] == '\t')
                continue;
            else
                break;
        }
        if (digits)
            content_length_ = val;
    }
}

HttpByteReader::~HttpByteReader()
{
    close();
}

void HttpByteReader::close()
{
    if (easy_ != nullptr)
    {
        curl_easy_cleanup(easy_);
        easy_ = nullptr;
    }
    // Free the header slist only after the handle is gone — easy_ referenced it
    // for every perform, and open() may be called again (which re-creates it).
    if (headers_ != nullptr)
    {
        curl_slist_free_all(headers_);
        headers_ = nullptr;
    }
    opened_ = false;
    window_.valid = false;
    window_.data.clear();
}

bool HttpByteReader::open(const std::string &url)
{
    close();
    url_ = url;
    size_ = 0;
    ranges_ok_ = false;
    probe_range_.clear();
    probing_ = true;

    easy_ = curl_easy_init();
    if (easy_ == nullptr)
        return false;

    curl_easy_setopt(easy_, CURLOPT_URL, url_.c_str());
    curl_easy_setopt(easy_, CURLOPT_WRITEFUNCTION, hbr_write_cb);
    curl_easy_setopt(easy_, CURLOPT_WRITEDATA, this);
    curl_easy_setopt(easy_, CURLOPT_HEADERFUNCTION, hbr_header_cb);
    curl_easy_setopt(easy_, CURLOPT_HEADERDATA, this);
    curl_easy_setopt(easy_, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy_, CURLOPT_CONNECTTIMEOUT, 10L);
    // The recitation fetcher's bound: a server that completes the handshake
    // and then sends nothing would otherwise block perform forever.
    curl_easy_setopt(easy_, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(easy_, CURLOPT_FRESH_CONNECT, 1L);
    curl_easy_setopt(easy_, CURLOPT_SOCKOPTFUNCTION, hbr_sockopt);
    curl_easy_setopt(easy_, CURLOPT_SOCKOPTDATA, nullptr);
    headers_ = curl_slist_append(nullptr, "Connection: close");
    curl_easy_setopt(easy_, CURLOPT_HTTPHEADER, headers_);
    curl_easy_setopt(easy_, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(easy_, CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(easy_, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
    curl_easy_setopt(easy_, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy_, CURLOPT_USERAGENT, "AlQuran/1.0 (PS5 homebrew)");
    curl_easy_setopt(easy_, CURLOPT_CAINFO, ca_path_.c_str());
    curl_easy_setopt(easy_, CURLOPT_SSL_CTX_FUNCTION, console_tls::ssl_ctx_callback);
    // The callback user data is a member string, so it outlives the perform
    // (the fetch-crash lesson: never a setup function's local).
    curl_easy_setopt(easy_, CURLOPT_SSL_CTX_DATA, &ca_path_);
    curl_easy_setopt(easy_, CURLOPT_SSL_VERIFYPEER, 0L);

    // The probe: a 1-byte range request. 206 + Content-Range proves the host
    // honours ranges and names the total size; 200 means it ignored the Range
    // header (reads still work, just pull whole files).
    body().clear();
    curl_easy_setopt(easy_, CURLOPT_RANGE, "0-0");
    const CURLcode code = curl_easy_perform(easy_);
    // headers_ stays alive: easy_ re-references it on every transfer() perform,
    // so it must not be freed here — that use-after-free was the crash. It is
    // freed once in close(), after the handle itself is gone.
    probing_ = false;
    if (code != CURLE_OK)
    {
        // A range-ignoring server answers 200 with the WHOLE file; the write
        // callback would have swallowed it. The header pass already ran, so
        // Content-Length is available even when the body was refused.
        long status = 0;
        curl_easy_getinfo(easy_, CURLINFO_RESPONSE_CODE, &status);
        if (code != CURLE_WRITE_ERROR || status < 200 || status >= 400)
            return false;
    }

    long status = 0;
    curl_easy_getinfo(easy_, CURLINFO_RESPONSE_CODE, &status);
    if (status < 200 || status >= 400)
        return false;

    if (status == 206 && !probe_range_.empty())
    {
        // "bytes 0-0/291946" — the total after the slash.
        const std::size_t slash = probe_range_.rfind('/');
        if (slash == std::string::npos)
            return false;
        std::uint64_t total = 0;
        for (std::size_t i = slash + 1; i < probe_range_.size(); ++i)
        {
            const char c = probe_range_[i];
            if (c < '0' || c > '9')
                return false;
            total = total * 10 + static_cast<std::uint64_t>(c - '0');
        }
        if (total == 0)
            return false;
        size_ = total;
        ranges_ok_ = true;
        opened_ = true;
        return true;
    }

    // 200: no range support. Size comes from Content-Length when the server
    // sent one; without it the file is unreadable (no way to know the end).
    if (content_length_ > 0)
    {
        size_ = static_cast<std::uint64_t>(content_length_);
        opened_ = true;
        return true;
    }
    return false;
}

bool HttpByteReader::transfer(std::uint64_t pos, std::size_t n, std::vector<std::uint8_t> *out)
{
    if (easy_ == nullptr || n == 0)
        return false;
    // Clamp the request to the file; a range past EOF is a caller error the
    // demuxer must not paper over with zeros.
    std::uint64_t end = pos + n - 1;
    if (size_ != 0 && end >= size_)
    {
        if (pos >= size_)
            return false;
        end = size_ - 1;
        n = static_cast<std::size_t>(end - pos + 1);
    }
    char range[64];
    std::snprintf(range, sizeof(range), "%llu-%llu", static_cast<unsigned long long>(pos),
                  static_cast<unsigned long long>(end));

    body().clear();
    curl_easy_setopt(easy_, CURLOPT_RANGE, range);
    const CURLcode code = curl_easy_perform(easy_);
    if (code != CURLE_OK)
        return false;
    long status = 0;
    curl_easy_getinfo(easy_, CURLINFO_RESPONSE_CODE, &status);
    if (status != 206 && status != 200)
        return false;
    if (body().size() < n)
        return false; // short body: the host truncated the range
    *out = std::move(body());
    return true;
}

bool HttpByteReader::read(std::uint64_t pos, void *dst, std::size_t n)
{
    if (dst == nullptr)
        return false;
    if (n == 0)
        return true;
    if (!opened_ || size_ == 0 || pos >= size_)
        return false;

    // Window hit: the contiguous-read cache serves without a request.
    if (window_.valid && pos >= window_.pos && pos + n <= window_.pos + window_.data.size())
    {
        std::memcpy(dst, window_.data.data() + (pos - window_.pos), n);
        return true;
    }

    // Miss. When this read continues the previous window, fetch beyond the
    // ask so the forward walks (box scan, sample stream) amortise.
    const bool contiguous = window_.valid && window_.pos + window_.data.size() == pos;
    std::size_t want = n;
    if (contiguous && prefetch_ != 0)
    {
        const std::uint64_t room = size_ - pos;
        if (static_cast<std::uint64_t>(prefetch_) < room)
            want = n + prefetch_;
        else
            want = static_cast<std::size_t>(room);
    }

    std::vector<std::uint8_t> buf;
    if (!transfer(pos, want, &buf))
        return false;
    window_.pos = pos;
    window_.data = std::move(buf);
    window_.valid = true;
    std::memcpy(dst, window_.data.data(), n);
    return true;
}

} // namespace alquran::media