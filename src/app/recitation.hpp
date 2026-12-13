// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors.

#pragma once

// Streaming recitation for the Mushaf view: Yasser Al-Dussary's ayah-by-
// ayah audio from everyayah.com. Files land in a cache on the console's
// data volume, ffmpeg decodes them on a worker thread into the kit's mixer
// stream ring, and the player walks the surah ayah by ayah with the
// reader. Nothing here touches the frame thread but update().

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio/mixer.hpp"
#include "audio/stream_ring.hpp"

namespace alquran
{

// everyayah.com names its files SSSAAA.mp3: three-digit surah, two-digit
// ayah, e.g. 002001.mp3 for al-Baqara 1. The scheme was verified against
// the live host (in-range verses answer 200, one past the end 404).
inline std::string recitation_url(int surah, int ayah)
{
    char name[16];
    std::snprintf(name, sizeof(name), "%03d%03d.mp3", surah, ayah);
    return std::string("https://everyayah.com/data/Yasser_Ad-Dussary_128kbps/") + name;
}

// Byte-identical per-ayah mirror (verified 30/30 against the primary host,
// 2026-12-12). Tried only after the primary fetch fails, so a throttled or
// briefly unreachable everyayah cannot strand the recitation.
inline std::string recitation_mirror_url(int surah, int ayah)
{
    char name[16];
    std::snprintf(name, sizeof(name), "%03d%03d.mp3", surah, ayah);
    return std::string("https://huggingface.co/datasets/Quran-Auido/yasser-ad-dossari-128kbps/"
                       "resolve/main/") +
           name;
}

inline std::string recitation_file_name(int surah, int ayah)
{
    char name[16];
    std::snprintf(name, sizeof(name), "%03d%03d.mp3", surah, ayah);
    return name;
}

class RecitationPlayer
{
  public:
    enum class State : std::uint8_t
    {
        kIdle,    // nothing loaded
        kLoading, // fetching or decoding the target ayah
        kPlaying, // audio flowing
        kPaused,  // loaded, held by the reader
        kError,   // the fetch kept failing; the reader may try again
    };

    enum class Repeat : std::uint8_t
    {
        kNone,  // advance through the mushaf
        kAyah,  // loop the current verse
        kSurah, // loop the current chapter
    };

    // cache_dir holds the mp3 files; on_advance fires on the frame thread
    // when a verse ends and the repeat mode says to move on.
    bool init(const std::string &cache_dir, std::function<void(int, int)> on_advance,
              std::string *error);
    ~RecitationPlayer();

    RecitationPlayer() = default;
    RecitationPlayer(const RecitationPlayer &) = delete;
    RecitationPlayer &operator=(const RecitationPlayer &) = delete;

    // Hands the player's ring to one of the mixer's stream slots.
    void attach(hui::audio::Mixer &mixer);

    void play(int surah, int ayah);
    void toggle(int surah, int ayah);
    // Restarts the verse that is loaded, from its beginning (the reader's
    // hold on the triangle). A no-op when nothing is loaded.
    void restart();
    void stop();
    void cycle_repeat();

    // The verse the reader is about to reach; the download thread fetches
    // it ahead so auto-advance never waits on the network.
    void prefetch(int surah, int ayah);

    State state() const
    {
        return state_.load(std::memory_order_acquire);
    }
    Repeat repeat() const
    {
        return repeat_;
    }
    int surah() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return target_.surah;
    }
    int ayah() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return target_.ayah;
    }
    bool cached(int surah, int ayah) const;

    // Consumes end-of-verse notices on the frame thread.
    void update(float dt);

  private:
    struct Target
    {
        int surah = 0;
        int ayah = 0;
        std::uint64_t generation = 0;
    };

    void download_loop();
    void decode_loop();
    // stop()'s body, for callers that already hold mutex_ (toggle).
    void stop_locked();
    std::string cached_path(int surah, int ayah) const;

    std::string cache_dir_;
    std::function<void(int, int)> on_advance_;

    hui::audio::StreamRing ring_{1u << 16};
    hui::audio::Mixer *mixer_ = nullptr;

    mutable std::mutex mutex_;
    Target target_;
    Target next_; // prefetch hint, surah 0 when none
    // Cooldown for the last failed prefetch hint: a dead link must not be
    // re-fetched every poll cycle (each retry is a full DNS + TCP + TLS
    // round against a host that is not answering). Download-thread only.
    Target prefetch_failed_{};
    std::chrono::steady_clock::time_point prefetch_failed_at_{};
    std::atomic<State> state_{State::kIdle};
    Repeat repeat_ = Repeat::kNone;
    bool stop_ = false;
    bool eof_pending_ = false;
    std::uint64_t generation_ = 0;
    // The download thread's view of the current target's fetch: how many
    // times in a row it failed, and for which generation. Three failures in
    // a row move the player to kError so the badge stops saying "paused"
    // about a verse that will never arrive.
    int fetch_failures_ = 0;
    std::uint64_t fetch_failure_generation_ = 0;
    // Decode-thread failure accounting for the current target's file: three
    // setup failures in a row move the player to kError instead of silently
    // retrying a verse that will not decode (the old behaviour parked the
    // loop on kIdle and the badge read "Fetching" forever). Protected by
    // mutex_: the download thread resets it when the error cooldown recovers.
    int decode_failures_ = 0;
    std::uint64_t decode_attempt_generation_ = 0;
    // When the player entered kError. The download thread grants one more
    // attempt per cooldown so a transient host failure self-heals without a
    // manual toggle. Download-thread only.
    std::chrono::steady_clock::time_point error_since_{};
    std::string ca_path_; // bundled CA bundle, empty when the file is absent

    std::thread download_thread_;
    std::thread decode_thread_;
};

} // namespace alquran