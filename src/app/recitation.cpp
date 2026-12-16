// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors.

#include "app/recitation.hpp"

#include "app/console_tls.hpp"
#include "core/save_file.hpp"
#include "platform/ps5/system.hpp"

#include <curl/curl.h>

// The TLS policy (bundled CA store + the console's validity-window
// correction) lives in app/console_tls.hpp; fetch_to_tmp below installs it
// through CURLOPT_SSL_CTX_FUNCTION.

// ffmpeg is C; these headers ship without extern "C" guards.
extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace alquran
{
namespace
{

// The mixer and the hardware both run at 48 kHz (audio::kSampleRate). The
// recitation used to resample to 44.1 kHz, which the mixer then played at
// 48 kHz: ~9% fast, a semitone and a half sharp, and the ring drained
// faster than the decoder filled it (underrun stutter). Match the sink.
constexpr int kSampleRate = 48000;

constexpr std::chrono::milliseconds kPoll(40);

// A failed prefetch hint is retried at most this often while the reader
// stays put; moving to another verse replaces the hint and retries at once.
constexpr auto kPrefetchRetryCooldown = std::chrono::seconds(120);
// A terminal error is not terminal forever: after this cooldown the download
// thread grants the same verse one more attempt, so a transient host failure
// self-heals without the reader having to toggle the player off and on.
constexpr auto kErrorRetryCooldown = std::chrono::seconds(60);

// Detached fetch cleanups in flight (see fetch_to_tmp): the destructor
// waits briefly for these before curl_global_cleanup, so a straggler
// teardown can never race the global shutdown at app exit.
std::atomic<int> g_pending_cleanups{0};

bool file_size(const std::string &path, long long *size)
{
    struct stat info
    {
    };
    if (stat(path.c_str(), &info) != 0)
        return false;
    *size = static_cast<long long>(info.st_size);
    return true;
}

std::size_t write_callback(char *data, std::size_t size, std::size_t count, void *self)
{
    return std::fwrite(data, size, count, static_cast<std::FILE *>(self));
}

} // namespace

bool RecitationPlayer::init(const std::string &cache_dir, const Reciter &reciter,
                            std::function<void(int, int)> on_advance, std::string *error)
{
    // The data volume lives behind fakelib's nullfs layer and degrades to
    // "Device busy" while another title (EVO Player) holds it: writes then
    // crawl at ~1.5 KB/s and block curl inside its write callback, where
    // CURLOPT_TIMEOUT is not checked (observed 2026-12-13: a 178 KB verse
    // took 120 s, and with EVO closed in an earlier session the same fetch
    // hung forever). The install volume (/app0) is real disk — fast, and
    // the cache then persists across sessions — so prefer it when writable.
    // Each reciter's verses live in their own subdirectory of the base, so
    // switching reciters never mixes two sources' caches.
    cache_root_ = cache_dir;
    constexpr const char *kPreferred = "/app0/audio";
    if (hui::save::ensure_directory(kPreferred))
    {
        const std::string probe = std::string(kPreferred) + "/.probe";
        bool writable = false;
        if (std::FILE *f = std::fopen(probe.c_str(), "wb"))
        {
            writable = std::fwrite("probe", 1, 5, f) == 5;
            std::fclose(f);
            std::remove(probe.c_str());
        }
        if (writable)
        {
            cache_root_ = kPreferred;
            hui::sys::log("[recitation] cache dir: %s (install volume)", cache_root_.c_str());
        }
        else
            hui::sys::log("[recitation] cache: %s not writable; using %s", kPreferred,
                          cache_root_.c_str());
    }
    else
        hui::sys::log("[recitation] cache: %s not creatable; using %s", kPreferred,
                      cache_root_.c_str());
    reciter_id_ = reciter.id;
    reciter_folder_ = reciter.folder;
    reciter_mirror_ = reciter.mirror;
    cache_dir_ = cache_root_ + "/" + reciter_id_;
    on_advance_ = std::move(on_advance);
    if (!hui::save::ensure_directory(cache_dir_) && error != nullptr)
    {
        *error = "recitation: cannot create " + cache_dir_;
        return false;
    }
    // The sandbox's static curl carries no CA store of its own, and the
    // everyayah.com certificate chain only verifies against a real bundle:
    // point it at the one shipped with the app when that file is there.
    struct stat ca_info
    {
    };
    constexpr const char *kBundle = "/app0/assets/certs/cacert.pem";
    if (stat(kBundle, &ca_info) == 0 && ca_info.st_size > 0)
        ca_path_ = kBundle;
    else
        hui::sys::log("[recitation] no CA bundle at %s; TLS may fail", kBundle);
    CURLcode code = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (code != CURLE_OK && error != nullptr)
    {
        *error = "recitation: curl_global_init failed";
        return false;
    }
    // Session 5 capture: the sandbox's time source is the one input the
    // verify re-check cannot be cross-checked from the PC.
    hui::sys::log("[recitation] init: app epoch=%lld", static_cast<long long>(::time(nullptr)));
    download_thread_ = std::thread([this] { download_loop(); });
    decode_thread_ = std::thread([this] { decode_loop(); });
    return true;
}

RecitationPlayer::~RecitationPlayer()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    if (download_thread_.joinable())
        download_thread_.join();
    if (decode_thread_.joinable())
        decode_thread_.join();
    if (mixer_ != nullptr)
        mixer_->swap_stream(0, nullptr);
    // Detached fetch cleanups must not still be inside curl when
    // curl_global_cleanup runs; wait briefly (a server ignoring
    // Connection: close can hold one for its keep-alive timer).
    for (int i = 0; i < 30 && g_pending_cleanups.load() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (g_pending_cleanups.load() > 0)
        hui::sys::log("[recitation] warning: %d fetch cleanup(s) pending at shutdown",
                      g_pending_cleanups.load());
    curl_global_cleanup();
}

void RecitationPlayer::attach(hui::audio::Mixer &mixer)
{
    mixer_ = &mixer;
    mixer.attach_stream(0, &ring_);
    mixer.set_stream_gain(0, 1.0f, 0.0f);
}

std::string RecitationPlayer::cached_path(int surah, int ayah) const
{
    // The download thread swaps the cache directory under mutex_ when the
    // reciter changes; this const read takes the same lock.
    std::lock_guard<std::mutex> lock(mutex_);
    return cache_dir_ + "/" + recitation_file_name(surah, ayah);
}

// Switches the streaming source: playback stops, the cache moves to the new
// reciter's subdirectory, and both worker threads pick the new folders up on
// their next pass (they read them under mutex_). Verses already cached under
// another reciter stay where they are — the cache is disposable either way.
bool RecitationPlayer::set_reciter(const Reciter &reciter, std::string *error)
{
    const std::string new_dir = cache_root_ + "/" + reciter.id;
    if (!hui::save::ensure_directory(new_dir))
    {
        if (error != nullptr)
            *error = "recitation: cannot create " + new_dir;
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_locked();
        cache_dir_ = new_dir;
        reciter_id_ = reciter.id;
        reciter_folder_ = reciter.folder;
        reciter_mirror_ = reciter.mirror;
    }
    frames_discarded_.fetch_add(ring_.available(), std::memory_order_relaxed);
    ring_.drain();
    frames_written_.store(0, std::memory_order_relaxed);
    frames_discarded_.store(0, std::memory_order_relaxed);
    hui::sys::log("[recitation] reciter -> %s (%s)", reciter.id, reciter.folder);
    return true;
}

bool RecitationPlayer::cached(int surah, int ayah) const
{
    long long size = 0;
    return file_size(cached_path(surah, ayah), &size) && size > 0;
}

std::int64_t RecitationPlayer::cached_bytes(int surah, int ayah) const
{
    long long size = 0;
    return file_size(cached_path(surah, ayah), &size) && size > 0 ? static_cast<std::int64_t>(size)
                                                                  : -1;
}

float RecitationPlayer::position() const
{
    // Played frames are what the mixer consumed: everything written this
    // session minus what is still buffered minus what a pause clear threw
    // away. Saturating, so a straggler write racing a drain cannot go below
    // zero and hand the highlight a negative position.
    const std::uint64_t written = frames_written_.load(std::memory_order_relaxed);
    const std::uint64_t discarded = frames_discarded_.load(std::memory_order_relaxed);
    const std::uint64_t buffered = ring_.available();
    const std::uint64_t played =
        written > discarded + buffered ? written - discarded - buffered : 0;
    return static_cast<float>(played) / static_cast<float>(hui::audio::kSampleRate);
}

void RecitationPlayer::play(int surah, int ayah)
{
    bool reattach_mixer = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        target_ = Target{surah, ayah, ++generation_};
        next_ = Target{};
        eof_pending_ = false;
        fetch_failures_ = 0;
        state_ = State::kLoading;
        // A new verse is a new audio clock. Without this the position keeps
        // counting the previous verse's frames, lands past the new verse's last
        // measured word and the word highlight silently dies on every auto
        // advance (seen on hardware, 2026-12-14).
        frames_written_.store(0, std::memory_order_relaxed);
        frames_discarded_.store(0, std::memory_order_relaxed);
        eof_decode_done_ = false;
        // Bleed guard: a pause keeps the ring's unheard frames, so a verse
        // chosen from the paused state must not carry them into the new
        // verse's audio clock.
        ring_.drain();
        if (!mixer_attached_)
        {
            mixer_attached_ = true;
            reattach_mixer = true;
        }
        hui::sys::log("[recitation] play %d:%d (generation %llu)", surah, ayah,
                      static_cast<unsigned long long>(generation_));
    }
    if (reattach_mixer && mixer_ != nullptr)
        mixer_->swap_stream(0, &ring_);
}

void RecitationPlayer::prefetch(int surah, int ayah)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (surah != target_.surah || ayah != target_.ayah)
        next_ = Target{surah, ayah, 0};
}

void RecitationPlayer::toggle(int surah, int ayah)
{
    bool clear_ring = false;
    bool detach_mixer = false;
    bool reattach_mixer = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        switch (state_)
        {
        case State::kIdle:
        case State::kError: // a fresh attempt clears the failure count
            target_ = Target{surah, ayah, ++generation_};
            next_ = Target{};
            eof_pending_ = false;
            fetch_failures_ = 0;
            state_ = State::kLoading;
            hui::sys::log("[recitation] toggle %d:%d -> start (generation %llu)", surah, ayah,
                          static_cast<unsigned long long>(generation_));
            break;
        case State::kPlaying:
            // Tap pauses: the decode loop freezes on kPaused and the
            // recitation stream detaches from the mixer, so the pause lands
            // at once. The ring KEEPS its unheard frames — draining them
            // here lost the verse tail: resume then found an empty ring and,
            // with the decode already finished, the eof-advance path skipped
            // the remainder (owner-reported tail cut; logs 2026-12-16:
            // 3:1 and 3:7 advanced ~1.3 s early right after a resume).
            // Detaching keeps the frames; resume re-attaches and continues
            // the verse exactly where the pause landed.
            state_ = State::kPaused;
            mixer_attached_ = false;
            detach_mixer = true;
            hui::sys::log("[recitation] toggle %d:%d -> pause", surah, ayah);
            break;
        case State::kPaused:
            state_ = State::kPlaying;
            mixer_attached_ = true;
            reattach_mixer = true;
            hui::sys::log("[recitation] toggle %d:%d -> resume", surah, ayah);
            break;
        case State::kLoading:
            // A press while loading cancels the fetch — the escape hatch
            // the pause-only mapping needs: presses during a slow fetch
            // used to be ignored entirely ("no way of stopping the audio").
            stop_locked();
            clear_ring = true;
            hui::sys::log("[recitation] toggle %d:%d -> stop (loading)", surah, ayah);
            break;
        }
    }
    if (detach_mixer && mixer_ != nullptr)
        mixer_->swap_stream(0, nullptr);
    if (reattach_mixer && mixer_ != nullptr)
        mixer_->swap_stream(0, &ring_);
    if (clear_ring)
    {
        // A cancel-while-loading throws the buffered frames away: they were
        // decoded but never heard, so they count as discarded, not played.
        frames_discarded_.fetch_add(ring_.available(), std::memory_order_relaxed);
        ring_.drain();
    }
}

void RecitationPlayer::stop()
{
    bool reattach_mixer = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_locked();
        if (!mixer_attached_)
        {
            mixer_attached_ = true;
            reattach_mixer = true;
        }
    }
    if (reattach_mixer && mixer_ != nullptr)
        mixer_->swap_stream(0, &ring_);
    frames_discarded_.fetch_add(ring_.available(), std::memory_order_relaxed);
    ring_.drain();
    frames_written_.store(0, std::memory_order_relaxed);
    frames_discarded_.store(0, std::memory_order_relaxed);
}

void RecitationPlayer::restart()
{
    int surah = 0;
    int ayah = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (target_.surah == 0)
            return; // nothing loaded; the tap path starts a verse instead
        surah = target_.surah;
        ayah = target_.ayah;
    }
    // A fresh generation for the same verse: the decode loop abandons the
    // old session and reopens the file from the top. The ring is cleared
    // so the audio already heard does not bleed into the restart; a decode
    // straggler from the old generation may slip in before it notices the
    // bump, but that is at most one packet (~26 ms) of the same verse.
    play(surah, ayah);
    frames_discarded_.fetch_add(ring_.available(), std::memory_order_relaxed);
    ring_.drain();
    frames_written_.store(0, std::memory_order_relaxed);
    frames_discarded_.store(0, std::memory_order_relaxed);
    hui::sys::log("[recitation] restart %d:%d", surah, ayah);
}

void RecitationPlayer::stop_locked()
{
    target_ = Target{};
    next_ = Target{};
    eof_pending_ = false;
    eof_decode_done_ = false;
    // Bump the generation so a decode wait or ring feed in flight for the
    // old target sees the change and aborts. Without it, a stop during
    // kLoading left the decode thread waiting for a file that would still
    // arrive, and a stop at EOF queued the next verse anyway.
    ++generation_;
    state_ = State::kIdle;
}

void RecitationPlayer::cycle_repeat()
{
    std::lock_guard<std::mutex> lock(mutex_);
    repeat_ = static_cast<Repeat>((static_cast<int>(repeat_) + 1) % 3);
}

void RecitationPlayer::update(float /*dt*/)
{
    int surah = 0;
    int ayah = 0;
    bool due = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (eof_pending_)
        {
            eof_pending_ = false;
            surah = target_.surah;
            ayah = target_.ayah;
            due = surah != 0;
        }
        else if (eof_decode_done_ && state_ == State::kPlaying && ring_.available() == 0)
        {
            // The file decoded but its last samples are still in the ring:
            // advance at playback end, not decode end, so the page never
            // leads the reciter.
            eof_decode_done_ = false;
            eof_pending_ = true;
            surah = target_.surah;
            ayah = target_.ayah;
            due = surah != 0;
        }
    }
    if (due && on_advance_)
    {
        // Position at the advance, next to the offline file duration: if this
        // ever lands short of the file's length the reciter's tail is being
        // cut (owner, 2026-12-14), and the gap names the culprit.
        hui::sys::log(
            "[recitation] advance from %d:%d at %.3f s (written %llu)", surah, ayah, position(),
            static_cast<unsigned long long>(frames_written_.load(std::memory_order_relaxed)));
        on_advance_(surah, ayah);
    }
}

namespace
{

// Abortive socket close. After a completed transfer the server keeps the
// connection alive, and curl_easy_cleanup can block waiting for the peer's
// side of the TCP teardown — up to the server's keep-alive idle timer
// (~120 s, observed 2026-12-13: a 0.2 s download "took" 120 s and stranded
// the reader behind it, twice in one session). SO_LINGER {1, 0} makes
// close() send RST and return at once. Safe here: every byte of a completed
// transfer is already on disk before cleanup runs, and a failed fetch's
// socket is discarded anyway.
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
        // Bound any read-driven block — e.g. a TLS shutdown waiting for the
        // peer's close_notify — instead of letting it ride the server's
        // keep-alive timer.
        struct timeval tv
        {
        };
        tv.tv_sec = 2;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    return CURL_SOCKOPT_OK;
}

// One download attempt: `url` into the temporary file `tmp`. Returns
// CURLE_OK on a complete transfer; error_buffer carries curl's detail for
// the log. The TLS setup is the player-wide policy: the validity-window
// override callback with the CA bundle riding along as user data (curl skips
// CAINFO when verifypeer is off), IPv4-only, generous timeouts.
CURLcode fetch_to_tmp(const std::string &url, const std::string &tmp, const std::string &ca_path,
                      char *error_buffer)
{
    CURL *handle = curl_easy_init();
    if (handle == nullptr)
        return CURLE_FAILED_INIT;
    // Measure the cache volume's write speed at fetch time. A degraded
    // filesystem blocks curl inside the write callback, where
    // CURLOPT_TIMEOUT is not checked — the probe names that culprit instead
    // of leaving the slow-fetch mystery to log archaeology.
    {
        const std::string probe_path = tmp + ".probe";
        if (std::FILE *probe = std::fopen(probe_path.c_str(), "wb"))
        {
            std::vector<char> blob(262144, 0);
            const auto probe_started = std::chrono::steady_clock::now();
            const std::size_t wrote = std::fwrite(blob.data(), 1, blob.size(), probe);
            std::fflush(probe);
            const long long probe_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - probe_started)
                                           .count();
            std::fclose(probe);
            std::remove(probe_path.c_str());
            hui::sys::log("[recitation] fs probe: %llu bytes in %lld ms",
                          static_cast<unsigned long long>(wrote), probe_ms);
        }
    }
    std::FILE *out = std::fopen(tmp.c_str(), "wb");
    if (out == nullptr)
    {
        curl_easy_cleanup(handle);
        return CURLE_WRITE_ERROR;
    }
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 10L);
    // A server that completes the TLS handshake and then sends nothing would
    // otherwise block curl_easy_perform forever: curl has no response-header
    // timeout, and LOW_SPEED only counts once data is flowing. Observed
    // 2026-12-13: the download thread hung on the first fetch of a session
    // and every later verse waited forever (only cached verses played).
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 30L);
    // Never reuse a connection: a half-open one left by a previous fetch is
    // a classic hang source for one-shot downloads.
    curl_easy_setopt(handle, CURLOPT_FRESH_CONNECT, 1L);
    curl_easy_setopt(handle, CURLOPT_SOCKOPTFUNCTION, an_sockopt);
    curl_easy_setopt(handle, CURLOPT_SOCKOPTDATA, nullptr);
    // Ask the server to close right after the response: without it the
    // connection rides the server's keep-alive idle timer (~120 s) and the
    // TLS/TCP teardown blocks curl after the transfer is already complete
    // (observed 2026-12-13: fetch "done" in 0.3 s, reader waiting 120 s+).
    struct curl_slist *headers = curl_slist_append(nullptr, "Connection: close");
    curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, 20L);
    // The sandbox has no IPv6 route: without this curl can spend the whole
    // connect timeout on an AAAA lookup that never answers.
    curl_easy_setopt(handle, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_USERAGENT, "AlQuran/1.0 (PS5 homebrew)");
    curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, error_buffer);
    if (!ca_path.empty())
        curl_easy_setopt(handle, CURLOPT_CAINFO, ca_path.c_str());
    curl_easy_setopt(handle, CURLOPT_SSL_CTX_FUNCTION, console_tls::ssl_ctx_callback);
    curl_easy_setopt(handle, CURLOPT_SSL_CTX_DATA, &ca_path);
    // The callback overrides ONLY validity-window errors; curl still
    // re-checks the stored verify result after the handshake and would fail
    // the transfer anyway (host-proven), so peer verification is relaxed
    // here. Chain, trust and hostname remain enforced.
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 0L);
    const CURLcode code = curl_easy_perform(handle);
    // Where the time went, by curl's own clocks. If these totals are small
    // while the download loop's fetch_seconds is large, the transfer was
    // blocked inside the write callback (filesystem), not on the network.
    if (code == CURLE_OK)
    {
        curl_off_t total = 0;
        curl_off_t ttfb = 0;
        curl_off_t conn = 0;
        curl_off_t speed = 0;
        curl_easy_getinfo(handle, CURLINFO_TOTAL_TIME_T, &total);
        curl_easy_getinfo(handle, CURLINFO_STARTTRANSFER_TIME_T, &ttfb);
        curl_easy_getinfo(handle, CURLINFO_CONNECT_TIME_T, &conn);
        curl_easy_getinfo(handle, CURLINFO_SPEED_DOWNLOAD_T, &speed);
        hui::sys::log("[recitation] curl: total=%.1fs ttfb=%.1fs conn=%.1fs speed=%.0f B/s",
                      static_cast<double>(total) / 1e6, static_cast<double>(ttfb) / 1e6,
                      static_cast<double>(conn) / 1e6, static_cast<double>(speed));
    }
    std::fclose(out);
    if (code != CURLE_OK)
        std::remove(tmp.c_str()); // a failed attempt leaves nothing behind
    // Teardown off the critical path: a server that ignores Connection:
    // close (or stalls its close_notify) would otherwise hold this thread
    // for its keep-alive timer while the reader waits. The detached thread
    // owns the handle + header list; the destructor waits briefly for any
    // stragglers before curl_global_cleanup.
    g_pending_cleanups.fetch_add(1);
    std::thread(
        [handle, headers]
        {
            curl_easy_cleanup(handle);
            curl_slist_free_all(headers);
            g_pending_cleanups.fetch_sub(1);
        })
        .detach();
    return code;
}

} // namespace

void RecitationPlayer::download_loop()
{
    while (!stop_)
    {
        Target want{};
        Target ahead{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            want = target_;
            ahead = next_;
            // A terminal error is not terminal forever: once per cooldown the
            // reader's verse gets one more attempt, so a transient host
            // failure self-heals without a manual toggle.
            if (state_ == State::kError && want.surah != 0)
            {
                const auto now = std::chrono::steady_clock::now();
                if (error_since_.time_since_epoch().count() == 0)
                    error_since_ = now;
                else if (now - error_since_ >= kErrorRetryCooldown)
                {
                    state_ = State::kLoading;
                    fetch_failures_ = 0;
                    decode_failures_ = 0;
                    error_since_ = {};
                    hui::sys::log("[recitation] retrying %d:%d after error cooldown", want.surah,
                                  want.ayah);
                }
            }
        }
        std::vector<Target> queue;
        if (want.surah != 0)
            queue.push_back(want);
        if (ahead.surah != 0)
            queue.push_back(ahead);
        if (queue.empty())
        {
            std::this_thread::sleep_for(kPoll);
            continue;
        }

        bool fetched = false;
        for (const Target &t : queue)
        {
            const std::string path = cached_path(t.surah, t.ayah);
            long long size = 0;
            if (file_size(path, &size) && size > 0)
                continue;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                // The reader gave up on this verse: stop fetching entirely,
                // prefetch hint included, so a dead link is not hammered every
                // poll. A fresh play()/toggle() leaves kError and resumes.
                if (state_ == State::kError)
                    continue;
            }
            // The prefetch hint is whatever in the queue is not the reader's
            // current target: target generations are always >= 1 (play()
            // pre-increments), hints carry 0.
            const bool is_target = want.surah != 0 && t.generation == want.generation;
            if (!is_target && prefetch_failed_.surah == t.surah &&
                prefetch_failed_.ayah == t.ayah &&
                std::chrono::steady_clock::now() - prefetch_failed_at_ < kPrefetchRetryCooldown)
                continue;
            const std::string tmp = path + ".part";
            char error_buffer[CURL_ERROR_SIZE] = {0};
            const auto fetch_started = std::chrono::steady_clock::now();
            hui::sys::log("[recitation] fetching %03d%03d", t.surah, t.ayah);
            // The reciter's folders are read under the mutex: a switch
            // mid-fetch must not mix two reciters' URLs in one verse.
            std::string folder;
            std::string mirror;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                folder = reciter_folder_;
                mirror = reciter_mirror_;
            }
            const std::string primary = recitation_url(t.surah, t.ayah, folder);
            bool used_mirror = false;
            CURLcode code = fetch_to_tmp(primary, tmp, ca_path_, error_buffer);
            if (code != CURLE_OK && !mirror.empty())
            {
                // Primary host failed (throttle, blip, DNS): the mirror carries
                // byte-identical files, so retry there before this verse
                // counts as a failure.
                hui::sys::log("[recitation] fetch %s failed (%d: %s); trying mirror",
                              primary.c_str(), static_cast<int>(code),
                              error_buffer[0] != '\0' ? error_buffer : curl_easy_strerror(code));
                std::memset(error_buffer, 0, CURL_ERROR_SIZE);
                used_mirror = true;
                code = fetch_to_tmp(recitation_mirror_url(t.surah, t.ayah, mirror), tmp, ca_path_,
                                    error_buffer);
            }
            if (code != CURLE_OK)
            {
                hui::sys::log("[recitation] fetch %03d%03d failed (%d: %s)", t.surah, t.ayah,
                              static_cast<int>(code),
                              error_buffer[0] != '\0' ? error_buffer : curl_easy_strerror(code));
                std::lock_guard<std::mutex> lock(mutex_);
                // Only the reader's current target moves the player to kError.
                // A prefetch miss is harmless by itself, but if it touched this
                // shared counter it would reset the target's failure count on
                // every pass — the player would retry forever with the badge
                // stuck on "Fetching" instead of giving up. The generation != 0
                // guard matters because an idle target_ is {0,0,gen 0} and a
                // prefetch hint carries gen 0 too: without it, prefetch misses
                // would feed the counter while nothing is playing.
                if (target_.generation != 0 && t.generation == target_.generation)
                {
                    if (t.generation != fetch_failure_generation_)
                    {
                        fetch_failure_generation_ = t.generation;
                        fetch_failures_ = 0;
                    }
                    if (++fetch_failures_ >= 3 && state_ == State::kLoading)
                    {
                        state_ = State::kError;
                        hui::sys::log("[recitation] giving up on %d:%d after %d failures", t.surah,
                                      t.ayah, fetch_failures_);
                    }
                }
                else if (!is_target)
                {
                    // Back off this dead prefetch link: retrying it every poll
                    // cycle is a DNS + TCP + TLS storm against a host that is
                    // not answering, for the lifetime of the reading session.
                    prefetch_failed_ = t;
                    prefetch_failed_at_ = std::chrono::steady_clock::now();
                }
                continue;
            }
            long long fetched_size = 0;
            (void)file_size(tmp, &fetched_size);
            const long long fetch_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                                                std::chrono::steady_clock::now() - fetch_started)
                                                .count();
            hui::sys::log("[recitation] fetched %03d%03d (%lld bytes%s, %lld s)", t.surah, t.ayah,
                          fetched_size, used_mirror ? " mirror" : "", fetch_seconds);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                fetch_failures_ = 0;
            }
            // Publish the completed download. The rename can fail transiently
            // on the sandbox filesystem; with no retry a failed rename became
            // an endless re-fetch storm (the target never looks cached, so
            // every poll cycle downloads it again — observed 2026-12-12:
            // complete .part files sitting unrenamed while the badge stayed
            // on "Fetching..."). Retry briefly, then give up loudly: the
            // errno in the log names the cause instead of leaving a guess.
            bool published = false;
            for (int attempt = 0; attempt < 3 && !published; ++attempt)
            {
                if (std::rename(tmp.c_str(), path.c_str()) == 0)
                    published = true;
                else
                {
                    hui::sys::log("[recitation] rename %s -> %s failed (attempt %d: %s)",
                                  tmp.c_str(), path.c_str(), attempt + 1, std::strerror(errno));
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            }
            if (!published)
            {
                std::remove(tmp.c_str());
                std::lock_guard<std::mutex> lock(mutex_);
                if (target_.generation != 0 && t.generation == target_.generation)
                {
                    if (++fetch_failures_ >= 3 && state_ == State::kLoading)
                    {
                        state_ = State::kError;
                        hui::sys::log("[recitation] giving up on %d:%d after %d rename failures",
                                      t.surah, t.ayah, fetch_failures_);
                    }
                }
                continue;
            }
            hui::sys::log("[recitation] published %03d%03d", t.surah, t.ayah);
            fetched = true;
        }
        if (!fetched)
            std::this_thread::sleep_for(kPoll);
    }
}

void RecitationPlayer::decode_loop()
{
    std::uint64_t session_generation = 0;
    // Did the previous decoder pass end at the file's end (vs failed)? A
    // finished verse stays parked until the reader moves on; a failed one
    // still retries.
    bool session_completed = false;

    while (!stop_)
    {
        Target target{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            target = target_;
        }
        if (target.surah == 0)
        {
            session_generation = 0;
            std::this_thread::sleep_for(kPoll);
            continue;
        }
        if (target.generation == session_generation)
        {
            // The same verse is still the target and its decoder just
            // finished: only a repeat loop reopens it.
            std::lock_guard<std::mutex> lock(mutex_);
            if (!eof_pending_ || repeat_ != Repeat::kAyah)
            {
                // Keep the generation for a finished session: zeroing it made
                // this loop re-decode the same verse every poll, refill the
                // ring and loop the verse forever (seen on hardware,
                // 2026-12-14: every verse repeated with repeat off). Failed
                // sessions still zero it so they get retried.
                if (!session_completed)
                    session_generation = 0;
                std::this_thread::sleep_for(kPoll);
                continue;
            }
            eof_pending_ = false;
        }
        session_generation = target.generation;
        session_completed = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (target.generation != decode_attempt_generation_)
            {
                decode_attempt_generation_ = target.generation;
                decode_failures_ = 0;
            }
        }

        const std::string path = cached_path(target.surah, target.ayah);
        long long size = 0;
        auto wait_started = std::chrono::steady_clock::now();
        auto last_wait_log = wait_started;
        while (!stop_)
        {
            if (file_size(path, &size) && size > 0)
                break;
            std::uint64_t current_generation = 0;
            State state = State::kIdle;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                current_generation = generation_;
                state = state_;
            }
            // The reader moved on, or gave up on this verse: leave the wait
            // so the outer loop picks up the new target instead of sleeping
            // for a file that will never land.
            if (current_generation != target.generation || state == State::kError)
                break;
            // A wait that never ends is the one failure mode this loop cannot
            // recover from on its own; say so every 10 s instead of sleeping
            // silently (observed 2026-12-13: target set, file never published,
            // log went dark for the rest of the session).
            const auto now = std::chrono::steady_clock::now();
            if (now - last_wait_log >= std::chrono::seconds(10))
            {
                last_wait_log = now;
                hui::sys::log(
                    "[recitation] waiting for %03d%03d (%lld s)", target.surah, target.ayah,
                    static_cast<long long>(
                        std::chrono::duration_cast<std::chrono::seconds>(now - wait_started)
                            .count()));
            }
            std::this_thread::sleep_for(kPoll);
        }
        if (stop_)
            break;
        if (!(file_size(path, &size) && size > 0))
            continue;

        // Given up on this verse (fetch, rename or decode)? Park instead of
        // re-attempting a decode that already failed three times; the
        // download thread's cooldown recovers it, or the reader moves on.
        // The sleep stays outside the lock: holding it across the sleep
        // starves the download thread of the mutex for whole polling rounds.
        bool parked = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            parked = state_ == State::kError;
        }
        if (parked)
        {
            std::this_thread::sleep_for(kPoll);
            continue;
        }
        hui::sys::log("[recitation] decoding %03d%03d.mp3", target.surah, target.ayah);

        AVFormatContext *format = avformat_alloc_context();
        const AVCodecParameters *codec_params = nullptr;
        AVCodecContext *codec = nullptr;
        SwrContext *resampler = nullptr;
        AVStream *stream = nullptr;
        if (avformat_open_input(&format, path.c_str(), nullptr, nullptr) != 0 ||
            avformat_find_stream_info(format, nullptr) < 0)
        {
            hui::sys::log("[recitation] open %s failed", path.c_str());
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (target.generation == generation_ && ++decode_failures_ >= 3)
                {
                    state_ = State::kError;
                    hui::sys::log("[recitation] giving up on decoding %d:%d after %d attempts",
                                  target.surah, target.ayah, decode_failures_);
                }
            }
            avformat_free_context(format);
            continue;
        }
        // The demuxer knows the verse's length before a single frame decodes
        // (the mp3 header carries it, or the CBR size implies it; the value
        // is in AV_TIME_BASE microseconds). The highlight's Tier 1 estimate
        // divides this across the words of verses the sync pack does not
        // cover; 0 when the demuxer cannot tell, and those verses simply
        // stay unlit until a pack reaches them.
        std::int32_t verse_ms = 0;
        if (format->duration > 0)
            verse_ms = static_cast<std::int32_t>(format->duration / 1000);
        verse_duration_ms_.store(verse_ms, std::memory_order_release);
        for (unsigned int i = 0; i < format->nb_streams; ++i)
        {
            if (format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
            {
                stream = format->streams[i];
                break;
            }
        }
        const AVCodec *decoder =
            stream != nullptr ? avcodec_find_decoder(stream->codecpar->codec_id) : nullptr;
        // The allocated context MUST land in `codec`. The old code checked
        // avcodec_alloc_context3's result for null and threw the pointer away,
        // so avcodec_parameters_to_context wrote through a null context — a
        // SIGSEGV (fault addr 0xc) that stayed latent until the decode path
        // actually ran on hardware for the first time (2026-12-12: the rename
        // retry let a verse cache land, decode ran, app crashed).
        codec = decoder != nullptr ? avcodec_alloc_context3(nullptr) : nullptr;
        if (codec == nullptr || avcodec_parameters_to_context(codec, stream->codecpar) != 0 ||
            avcodec_open2(codec, decoder, nullptr) != 0)
        {
            hui::sys::log("[recitation] decoder setup failed for %s", path.c_str());
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (target.generation == generation_ && ++decode_failures_ >= 3)
                {
                    state_ = State::kError;
                    hui::sys::log("[recitation] giving up on decoding %d:%d after %d attempts",
                                  target.surah, target.ayah, decode_failures_);
                }
            }
            avcodec_free_context(&codec);
            avformat_close_input(&format);
            continue;
        }
        codec_params = stream->codecpar;

        AVChannelLayout out_layout{};
        av_channel_layout_default(&out_layout, 2);
        const int swr_error = swr_alloc_set_opts2(&resampler, &out_layout, AV_SAMPLE_FMT_FLTP,
                                                  kSampleRate, &codec_params->ch_layout,
                                                  static_cast<AVSampleFormat>(codec_params->format),
                                                  codec_params->sample_rate, 0, nullptr);
        if (swr_error < 0 || resampler == nullptr || swr_init(resampler) != 0)
        {
            hui::sys::log("[recitation] resampler setup failed for %s", path.c_str());
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (target.generation == generation_ && ++decode_failures_ >= 3)
                {
                    state_ = State::kError;
                    hui::sys::log("[recitation] giving up on decoding %d:%d after %d attempts",
                                  target.surah, target.ayah, decode_failures_);
                }
            }
            swr_free(&resampler);
            avcodec_free_context(&codec);
            avformat_close_input(&format);
            continue;
        }

        std::vector<float> planar;
        std::vector<float> interleaved;
        AVFrame *frame = av_frame_alloc();
        AVPacket *packet = av_packet_alloc();
        bool session_done = false;
        auto ring_full_since = std::chrono::steady_clock::time_point{};
        bool ring_full_logged = false;

        while (!stop_ && !session_done)
        {
            State state = State::kIdle;
            std::uint64_t generation = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                state = state_;
                generation = generation_;
            }
            if (generation != target.generation)
            {
                hui::sys::log("[recitation] decode %03d%03d abandoned (gen %llu -> %llu)",
                              target.surah, target.ayah,
                              static_cast<unsigned long long>(target.generation),
                              static_cast<unsigned long long>(generation));
                break; // the reader moved on
            }
            if (state == State::kPaused)
            {
                std::this_thread::sleep_for(kPoll);
                continue;
            }

            const int read_code = av_read_frame(format, packet);
            if (read_code < 0)
            {
                session_done = true;
                break;
            }

            if (avcodec_send_packet(codec, packet) != 0)
            {
                av_packet_unref(packet);
                continue;
            }
            av_packet_unref(packet);

            while (avcodec_receive_frame(codec, frame) == 0)
            {
                const std::size_t in_frames = static_cast<std::size_t>(frame->nb_samples);
                const std::size_t need = static_cast<std::size_t>(swr_get_out_samples(
                                             resampler, static_cast<int>(in_frames))) +
                                         64;
                planar.resize(need * 2);
                const std::uint8_t *in_planes[4] = {frame->data[0], frame->data[1], frame->data[2],
                                                    frame->data[3]};
                std::uint8_t *out_planes[4] = {
                    reinterpret_cast<std::uint8_t *>(planar.data()),
                    reinterpret_cast<std::uint8_t *>(planar.data() + need)};
                const int produced = swr_convert(resampler, out_planes, static_cast<int>(need),
                                                 in_planes, static_cast<int>(in_frames));
                if (produced <= 0)
                    continue;
                interleaved.resize(static_cast<std::size_t>(produced) * 2);
                for (int i = 0; i < produced; ++i)
                {
                    interleaved[static_cast<std::size_t>(i) * 2] =
                        planar[static_cast<std::size_t>(i)];
                    interleaved[static_cast<std::size_t>(i) * 2 + 1] =
                        planar[need + static_cast<std::size_t>(i)];
                }
                std::size_t written = 0;
                const std::size_t total = static_cast<std::size_t>(produced);
                while (written < total && !stop_)
                {
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        if (generation_ != target.generation)
                            break;
                    }
                    const std::size_t space = ring_.space();
                    if (space == 0)
                    {
                        // A ring that stays full means the sink stopped
                        // draining; surface it instead of sleeping silently.
                        const auto stall_now = std::chrono::steady_clock::now();
                        if (ring_full_since.time_since_epoch().count() == 0)
                            ring_full_since = stall_now;
                        else if (!ring_full_logged &&
                                 stall_now - ring_full_since >= std::chrono::seconds(2))
                        {
                            ring_full_logged = true;
                            hui::sys::log("[recitation] ring full %lld s feeding %03d%03d "
                                          "(mixer starved?)",
                                          static_cast<long long>(
                                              std::chrono::duration_cast<std::chrono::seconds>(
                                                  stall_now - ring_full_since)
                                                  .count()),
                                          target.surah, target.ayah);
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(4));
                        continue;
                    }
                    if (ring_full_since.time_since_epoch().count() != 0)
                    {
                        ring_full_since = {};
                        ring_full_logged = false;
                    }
                    // Never hand write() more frames than the buffer still
                    // holds: `space` is the ring's free capacity (~1.5 s deep)
                    // and far exceeds what is left of this packet (one MP3
                    // frame is ~26 ms), which would read — and play — garbage
                    // past the end of `interleaved`.
                    const std::size_t put = ring_.write(interleaved.data() + written * 2,
                                                        std::min(space, total - written));
                    written += put;
                    frames_written_.fetch_add(put, std::memory_order_relaxed);
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    decode_failures_ = 0;
                    if (state_ == State::kLoading && generation_ == target.generation)
                        state_ = State::kPlaying;
                }
            }
        }

        av_frame_free(&frame);
        av_packet_free(&packet);
        swr_free(&resampler);
        avcodec_free_context(&codec);
        avformat_close_input(&format);
        (void)codec_params;

        if (stop_)
            break;
        if (session_done)
        {
            session_completed = true;
            hui::sys::log(
                "[recitation] EOF %03d%03d after %llu frames", target.surah, target.ayah,
                static_cast<unsigned long long>(frames_written_.load(std::memory_order_relaxed)));
            std::lock_guard<std::mutex> lock(mutex_);
            // Only an active recitation advances: a stop (generation bump)
            // that landed while the decoder was finishing must not queue the
            // next verse against the reader's will.
            if (generation_ == target.generation)
            {
                // Decode end is not playback end: the ring still holds up to
                // ~1.4 s of unplayed audio, and advancing here jumped the
                // page ahead of the reciter (owner, 2026-12-14). update()
                // fires the advance once the ring drains to silence.
                eof_decode_done_ = true;
            }
        }
    }
}

} // namespace alquran