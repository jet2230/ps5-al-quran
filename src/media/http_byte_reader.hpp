// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Showcase clip byte source: HTTP range requests over the app's proven
// curl stack. The screensaver catalogs stream (owner 2026-12-17: stream-only,
// no download queue), so the MP4 walker in mp4_stream.hpp reads through this
// instead of a file — one range GET per miss, a warm window for contiguous
// reads, and the recitation fetcher's handle policy (TLS callback + CA
// bundle, timeouts, FRESH_CONNECT, abortive close) so a flaky host cannot
// starve the decode worker.
//
// Single-threaded use: the decode thread owns one reader per clip. The
// curl easy handle and every callback user pointer are members, so nothing
// a callback touches can die mid-transfer (the fetch-crash lesson).
//
// Local file mode (owner 2026-12-20): open() also accepts "file://<path>"
// for clips cached to /app0 — the home backdrop clip downloads once at
// launch and then plays from disk, instant and network-free. Reads go
// straight to the FILE (no window, no fetch thread); a missing or empty
// file fails open(), and the caller's variant ladder falls through to
// HTTP untouched.

#include "media/mp4_stream.hpp"

#include <curl/curl.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace alquran::media
{

// The curl callbacks (defined in the .cpp). Friends of HttpByteReader so
// they can reach the body accumulator and probe flag without the class
// exposing them; each receives the reader as its user pointer.
std::size_t hbr_write_cb(char *data, std::size_t size, std::size_t count, void *user);
std::size_t hbr_header_cb(char *data, std::size_t size, std::size_t count, void *user);
int hbr_sockopt(void *clientp, curl_socket_t fd, curlsocktype purpose);
std::size_t hbr_fetch_write_cb(char *data, std::size_t size, std::size_t count, void *user);

class HttpByteReader : public ByteReader
{
  public:
    HttpByteReader() = default;
    ~HttpByteReader() override;

    HttpByteReader(const HttpByteReader &) = delete;
    HttpByteReader &operator=(const HttpByteReader &) = delete;

    // Probes `url` with a 1-byte range request: learns the total size and
    // whether the host actually honours ranges. False when the URL is
    // unreachable, the status is not 2xx/206, or no size can be determined.
    bool open(const std::string &url);

    bool read(std::uint64_t pos, void *dst, std::size_t n) override;
    std::uint64_t size() const override
    {
        return size_;
    }

    // Contiguous-read window: when the next read starts exactly where the
    // last one ended, fetch `extra` bytes beyond what was asked so the
    // demuxer's forward walks (box scan, sample stream) cost one request per
    // window instead of one per read. 0 disables (every miss is its own GET).
    // The default is sized for the clip streams: a 4K HEVC frame is ~50 KB,
    // so 512 KB covers ~10 frames — one request per ~0.4 s of video.
    void set_prefetch(std::size_t extra)
    {
        prefetch_ = extra;
    }

    // True when the host answered the probe with 206 — when false the server
    // ignored the Range header and every read pulls the whole file (still
    // functional, just wasteful; the caller logs and may prefer another
    // variant URL).
    bool ranges_honoured() const
    {
        return ranges_ok_;
    }

    void close();

    friend std::size_t alquran::media::hbr_write_cb(char *, std::size_t, std::size_t, void *);
    friend std::size_t alquran::media::hbr_header_cb(char *, std::size_t, std::size_t, void *);
    friend std::size_t alquran::media::hbr_fetch_write_cb(char *, std::size_t, std::size_t, void *);

  private:
    struct Transfer
    {
        std::uint64_t pos = 0;
        std::vector<std::uint8_t> data;
        bool valid = false;
    };

    // One range GET into `out`. The write callback appends through `this`,
    // which outlives every perform.
    bool transfer(std::uint64_t pos, std::size_t n, std::vector<std::uint8_t> *out);

    // The same GET on an arbitrary handle into an arbitrary sink: the
    // read-ahead thread owns its own easy handle and body vector so the two
    // performs never share a curl handle or an accumulator.
    bool transfer_with(CURL *easy, std::vector<std::uint8_t> &body, std::uint64_t pos,
                       std::size_t n, std::vector<std::uint8_t> *out);

    // Read-ahead helper: waits to be armed, fetches the window past the one
    // being consumed, parks it in next_ for read() to swap in.
    void fetch_loop();
    bool start_fetch_thread();

    // Curl-callback plumbing: the body accumulator and the probe's captured
    // headers. All members, so nothing a callback touches can die mid-flight.
    std::vector<std::uint8_t> &body()
    {
        return body_;
    }
    bool probing() const
    {
        return probing_;
    }
    void note_header(const char *line, std::size_t n);

    std::string url_;
    std::string ca_path_ = "/app0/assets/certs/cacert.pem";
    std::uint64_t size_ = 0;
    bool ranges_ok_ = false;
    bool opened_ = false;
    bool probing_ = false;
    std::string probe_range_;
    long content_length_ = 0;
    std::vector<std::uint8_t> body_;
    CURL *easy_ = nullptr;
    // Read-ahead (owner 2026-12-18: a ~1-2 Mbps clip exhausts the 2 MiB
    // window every ~10-15 s of playback and the blocking refill froze the
    // ambient backdrop on every miss). The helper thread fetches the window
    // past the one being consumed; read() swaps it in without touching the
    // network while the helper keeps pace. All guarded by fetch_mtx_ except
    // the two atomics.
    std::thread fetch_thread_;
    std::atomic<bool> fetch_stop_{false};
    std::atomic<bool> fetch_armed_{false};
    std::mutex fetch_mtx_;
    std::uint64_t next_pos_ = 0;
    std::vector<std::uint8_t> next_data_;
    bool next_valid_ = false;
    CURL *fetch_easy_ = nullptr;
    std::vector<std::uint8_t> fetch_body_;
    // CURLOPT_HTTPHEADER slist. A member, not an open()-local: the handle
    // re-references it on every transfer() perform, so freeing it after the
    // probe (the old code) left curl walking freed memory on the first real
    // range GET — the 2026-12-17 Showcase crash (Curl_checkheaders reading a
    // garbage header pointer). Freed once in close().
    struct curl_slist *headers_ = nullptr;
    Transfer window_;
    std::size_t prefetch_ = 512 * 1024;
    // Local file mode (open() with a "file://" URL): the descriptor read()
    // serves from directly; close() frees it. Never set on the HTTP path.
    std::FILE *file_ = nullptr;
    bool file_mode_ = false;
};

} // namespace alquran::media