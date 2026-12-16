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

// One streaming recitation source on everyayah.com. `folder` is the
// /data/<folder>/ directory that holds the SSSAAA.mp3 files; `mirror` is a
// byte-identical fallback prefix tried after the primary fetch fails (""
// when no mirror was verified for that reciter).
struct Reciter
{
    const char *id;     // stable slug; persisted in the reader's settings
    const char *label;  // shown in the picker
    const char *folder; // everyayah.com/data/<folder>/
    const char *mirror; // fallback host prefix, "" for none
};

// The picker's list, in picker order; the first entry is the default.
// Every folder and its probe verses (001001, 002001) were verified against
// the live host on 2026-12-14: all answer 200 with real content lengths.
// Only the default has a mirror: the HuggingFace dataset is byte-identical
// to Yasser Ad-Dussary's folder (verified 30/30 on 2026-12-12), and no
// other reciter's mirror has been checked.
inline const std::vector<Reciter> &reciters()
{
    static const std::vector<Reciter> kList = {
        {"yasser", "Yasser Ad-Dussary", "Yasser_Ad-Dussary_128kbps",
         "https://huggingface.co/datasets/Quran-Auido/yasser-ad-dossari-128kbps/resolve/main/"},
        {"basit", "Abdul Basit (Murattal)", "Abdul_Basit_Murattal_192kbps", ""},
        {"alafasy", "Mishary Alafasy", "Alafasy_128kbps", ""},
        {"sudais", "Abdurrahmaan As-Sudais", "Abdurrahmaan_As-Sudais_192kbps", ""},
        {"husary", "Mahmoud Al-Husary", "Husary_128kbps", ""},
        {"minshawi", "El-Minshawi (Murattal)", "Minshawy_Murattal_128kbps", ""},
        {"muaiqly", "Maher Al-Muaiqly", "MaherAlMuaiqly128kbps", ""},
        {"ayyoub", "Muhammad Ayyoub", "Muhammad_Ayyoub_128kbps", ""},
        {"rifai", "Hani Ar-Rifai", "Hani_Rifai_192kbps", ""},
        {"shuraym", "Saood Ash-Shuraym", "Saood_ash-Shuraym_128kbps", ""},
        {"shaatree", "Abu Bakr Ash-Shaatree", "Abu_Bakr_Ash-Shaatree_128kbps", ""},
        {"abdulkareem", "Muhammad AbdulKareem", "Muhammad_AbdulKareem_128kbps", ""},
        {"alqatami", "Nasser Alqatami", "Nasser_Alqatami_128kbps", ""},
        {"alqasim", "Muhsin Al-Qasim", "Muhsin_Al_Qasim_192kbps", ""},
        {"yassin", "Sahl Yassin", "Sahl_Yassin_128kbps", ""},
    };
    return kList;
}

// The reciter a settings id points at, or nullptr when unknown.
inline const Reciter *find_reciter(const std::string &id)
{
    for (const Reciter &rec : reciters())
        if (id == rec.id)
            return &rec;
    return nullptr;
}

inline const Reciter &default_reciter()
{
    return reciters().front();
}

// everyayah.com names its files SSSAAA.mp3: three-digit surah, two-digit
// ayah, e.g. 002001.mp3 for al-Baqara 1. The scheme was verified against
// the live host (in-range verses answer 200, one past the end 404).
inline std::string recitation_url(int surah, int ayah, const std::string &folder)
{
    char name[16];
    std::snprintf(name, sizeof(name), "%03d%03d.mp3", surah, ayah);
    return std::string("https://everyayah.com/data/") + folder + "/" + name;
}

// The reciter's mirror when it has one: tried only after the primary fetch
// fails, so a throttled or briefly unreachable everyayah cannot strand the
// recitation. Empty when the reciter has no verified mirror.
inline std::string recitation_mirror_url(int surah, int ayah, const std::string &mirror)
{
    if (mirror.empty())
        return {};
    char name[16];
    std::snprintf(name, sizeof(name), "%03d%03d.mp3", surah, ayah);
    return mirror + name;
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

    // cache_dir is the base that holds one subdirectory per reciter (the
    // verses themselves never mix); on_advance fires on the frame thread
    // when a verse ends and the repeat mode says to move on.
    bool init(const std::string &cache_dir, const Reciter &reciter,
              std::function<void(int, int)> on_advance, std::string *error);
    // Switches the streaming source: playback stops and the cache moves to
    // the new reciter's subdirectory. Returns false when the new directory
    // cannot be created, leaving the current reciter playing.
    bool set_reciter(const Reciter &reciter, std::string *error);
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
    // The id of the reciter currently streaming (settings-stable slug).
    const std::string &reciter_id() const
    {
        return reciter_id_;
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
    // Seconds of the current verse's audio the mixer has consumed: the
    // word highlight's clock. Frames written minus buffered minus discarded
    // is exactly what played. A pause freezes the clock: the ring keeps its
    // unheard frames (the mixer stream detaches for silence) so resume
    // continues the verse where it stopped.
    float position() const;
    // The current verse's audio duration in milliseconds, as the demuxer
    // reported it when the decode opened the file (0 while unknown or when
    // the demuxer cannot tell). The highlight's Tier 1 estimate divides it
    // across the words of verses the sync pack does not cover.
    std::int32_t verse_duration_ms() const
    {
        return verse_duration_ms_.load(std::memory_order_acquire);
    }
    // The cached file's size in bytes, or -1 when the verse is not cached:
    // the sync pack's drift guard compares it to the aligned audio's size.
    std::int64_t cached_bytes(int surah, int ayah) const;
    bool cached(int surah, int ayah) const;
    // The cache file a verse occupies. Public so the app can clear the cache
    // verse by verse when the "Downloaded audio" setting says clear-at-launch.
    std::string cached_path(int surah, int ayah) const;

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

    std::string cache_dir_;
    // The base cache_dir_ was derived from, and the streaming source: the
    // folder and mirror are read by the download thread, so they are only
    // ever written under mutex_ (see set_reciter).
    std::string cache_root_;
    std::string reciter_id_;
    std::string reciter_folder_;
    std::string reciter_mirror_;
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
    // Playback clock accounting (see position()): frames this session wrote
    // into the ring, and frames drained unplayed — a pause clears the buffer
    // and those frames were decoded but never heard.
    std::atomic<std::uint64_t> frames_written_{0};
    std::atomic<std::uint64_t> frames_discarded_{0};
    // The current verse's duration in milliseconds (see verse_duration_ms()).
    // Written by the decode thread when it opens the file, read by the frame
    // thread through the accessor.
    std::atomic<std::int32_t> verse_duration_ms_{0};
    // Whether the mixer's slot 0 currently holds the ring: a pause detaches
    // it (immediate silence, unheard frames kept in the ring for resume);
    // resume, a new play() and stop() re-attach it. Guarded by mutex_.
    bool mixer_attached_ = true;
    Repeat repeat_ = Repeat::kNone;
    bool stop_ = false;
    bool eof_pending_ = false;
    // Decode reached the file's end but the ring still holds unplayed audio:
    // the advance fires when the ring drains, not here (see update()).
    bool eof_decode_done_ = false;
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