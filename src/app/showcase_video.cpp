// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// The Showcase backdrop's worker: fetch → demux → Annex-B → hardware decode
// → NV12→RGBA → frame ring. See showcase_video.hpp for the contract; this
// file is the machinery.

#include "app/showcase_video.hpp"

#include "core/save_file.hpp"
#include "gfx/draw_list.hpp"
#include "media/annexb.hpp"
#include "media/http_byte_reader.hpp"
#include "media/mp4_stream.hpp"
#include "media/nv12_convert.hpp"
#include "media/vdec_native.hpp"
#include "platform/ps5/system.hpp"

#include <GL/glcorearb.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <random>

namespace alquran
{

namespace
{
constexpr const char *kCatalogPath = "/app0/assets/showcase_clips.json";
// The clip stream's own dim: the verse overlay rides on top, so the backdrop
// sits slightly back (owner checks readability from the couch).
constexpr float kVideoDim = 0.85f;
// Give up on the backdrop after this many clips in a row fail to open —
// the same cap the bulk download worker uses; a dead host must not spin.
// Reaching it is a COOLDOWN, not a quit (see worker_loop).
constexpr int kMaxConsecutiveFailures = 5;
// The dead-host breaker: a host that refused the probe this many times is
// skipped without a request for the rest of the session. Two, because one
// refusal can be a transient blip.
constexpr int kHostFailureLimit = 2;
// The prefetch window for clip streams: 2 MB covers ~3-4 s of 1080p HEVC
// (the 512 KB default covers under a second), so the feed's synchronous
// reads stay off the network except once per few seconds — every stall the
// pacer has to resync around is a visible hiccup (owner 2026-12-18: jerky).
constexpr std::size_t kClipPrefetch = 2u << 20;
// A heartbeat every this many fed samples (~30 s at 30 fps): a "stopped
// streaming" report should be diagnosable from the log alone.
constexpr std::uint64_t kHeartbeatSamples = 900;
// The cooldown after kMaxConsecutiveFailures, and the rest after a whole
// pass of dead-host skips: bounded waiting, never a spin, never a quit.
constexpr int kCooldownSeconds = 60;
constexpr int kAllDeadRestSeconds = 15;

using Clock = std::chrono::steady_clock;

// Monotonic ms since boot on every worker log line: the stutter and the
// stuck-visit reports are periodic, and periods are only provable from a
// log with times on it.
long long log_t()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch())
        .count();
}

// std::random_device is a BROKEN STUB in this toolchain's libc++: its
// ctor/dtor are empty (ret-only) and operator() is a tail `jmp` through a GOT
// slot that carries no relocation, so the slot stays NULL and the jump faults
// at RIP=0 — a deterministic SIGSEGV. That is exactly what killed both
// Showcase launches (owner, 2026-12-17): start() seeded mt19937 from
// random_device and never returned. Never call it here. Seed from the
// monotonic clock instead; recitation.cpp already proves steady_clock works
// on this target.
std::uint32_t seed_from_clock()
{
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch())
            .count();
    return static_cast<std::uint32_t>(ms);
}

// The URL's host (scheme://host[:port]/...), "" when malformed. The
// dead-host breaker keys on it: the Apple CDN refused every variant from
// this network (owner 2026-12-18: "stopped streaming the video"), and ~half
// the catalog lives there, so the shuffled walk kept coming back to dead
// clips until the give-up cap ended the session for good.
std::string url_host(const std::string &url)
{
    const std::size_t sep = url.find("://");
    if (sep == std::string::npos)
        return {};
    std::size_t end = url.find('/', sep + 3);
    if (end == std::string::npos)
        end = url.size();
    std::string host = url.substr(sep + 3, end - sep - 3);
    const std::size_t colon = host.find(':');
    if (colon != std::string::npos)
        host = host.substr(0, colon);
    return host;
}
} // namespace

ShowcaseVideo::ShowcaseVideo()
{
}

ShowcaseVideo::Warmed::~Warmed()
{
}

ShowcaseVideo::~ShowcaseVideo()
{
    generation_.fetch_add(1, std::memory_order_acq_rel);
    worker_running_.store(false, std::memory_order_release);
    warm_cv_.notify_all(); // wake the warmer so the join is prompt
    if (worker_.joinable())
        worker_.join();
    {
        std::lock_guard<std::mutex> lock(warm_mtx_);
        warmed_.reset(); // free any pre-opened clip with its connections
    }
    if (warmer_.joinable())
        warmer_.join();
}

bool ShowcaseVideo::init(std::string *error)
{
    std::string text;
    if (!hui::save::read_file(kCatalogPath, &text, 4u << 20))
    {
        if (error != nullptr)
            *error = "catalog unreadable";
        return false;
    }
    if (!media::parse_clip_catalog(text, &catalog_))
    {
        if (error != nullptr)
            *error = "catalog unparseable";
        return false;
    }
    // Prune the retired Apple Aerial endpoints (owner 2026-12-18: every
    // episode opened with a ~30 s wavy-gradient probe window on these
    // dead sylvan.apple.com URLs — Apple retired the public endpoint, so
    // they are unreachable from every network, not just this one).
    {
        std::size_t dropped_urls = 0;
        std::size_t kept = 0;
        for (auto &clip : catalog_)
        {
            std::vector<std::pair<std::string, std::string>> live;
            live.reserve(clip.urls.size());
            for (auto &u : clip.urls)
            {
                if (u.second.find("sylvan.apple.com") != std::string::npos)
                    ++dropped_urls;
                else
                    live.push_back(std::move(u));
            }
            clip.urls = std::move(live);
            if (!clip.urls.empty())
                ++kept;
        }
        catalog_.erase(std::remove_if(catalog_.begin(), catalog_.end(),
                                      [](const media::ClipEntry &c) { return c.urls.empty(); }),
                       catalog_.end());
        hui::sys::log("[showcase-video] catalog pruned: %zu dead URLs, %zu clips kept",
                      dropped_urls, kept);
    }
    if (catalog_.empty())
    {
        if (error != nullptr)
            *error = "catalog empty";
        return false;
    }
    // The ring slots are heap vectors (the >16 KiB rule: never on a thread
    // stack) — allocate them once, here on the frame thread at startup.
    for (auto &slot : slots_)
        slot.rgba.assign(static_cast<std::size_t>(kFrameW) * kFrameH * 4u, 0);
    worker_running_.store(true, std::memory_order_release);
    worker_ = std::thread(&ShowcaseVideo::worker_loop, this);
    warmer_ = std::thread(&ShowcaseVideo::warmer_loop, this);
    hui::sys::log("[showcase-video] catalog loaded: %zu clips", catalog_.size());
    return true;
}

void ShowcaseVideo::start()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_ = catalog_;
        std::shuffle(queue_.begin(), queue_.end(), std::mt19937{seed_from_clock()});
    }
    generation_.fetch_add(1, std::memory_order_acq_rel);
}

void ShowcaseVideo::stop()
{
    // Bump first so a worker mid-transfer parks at its next boundary, then
    // flip the state so draw() stops immediately (the gradient carries).
    generation_.fetch_add(1, std::memory_order_acq_rel);
    state_.store(static_cast<std::uint8_t>(State::kIdle), std::memory_order_release);
    // The gate signals reset with it: the next entry shows the loading bar
    // until the first frame, never a stale "ready" from the last visit.
    clip_ready_.store(false, std::memory_order_release);
    load_progress_.store(0.0f, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        clip_id_.clear();
    }
}

std::string ShowcaseVideo::clip_id() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return clip_id_;
}

std::vector<std::string> ShowcaseVideo::variant_urls(const media::ClipEntry &clip)
{
    std::vector<std::string> out;
    for (const std::string &key : media::select_clip_variants(clip))
    {
        if (const std::string *url = clip.url(key))
            out.push_back(*url);
    }
    return out;
}

void ShowcaseVideo::worker_loop()
{
    std::uint64_t served = 0;
    while (worker_running_.load(std::memory_order_acquire))
    {
        const std::uint64_t gen = generation_.load(std::memory_order_acquire);
        if (gen == served)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        served = gen;

        std::vector<media::ClipEntry> my_queue;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            my_queue = queue_;
        }
        if (my_queue.empty())
        {
            state_.store(static_cast<std::uint8_t>(State::kIdle), std::memory_order_release);
            continue;
        }
        state_.store(static_cast<std::uint8_t>(State::kLoading), std::memory_order_release);
        hui::sys::log("[showcase-video] backdrop loop started (%zu clips)", my_queue.size());

        std::mt19937 rng{seed_from_clock()};
        std::size_t pos = 0;
        int failures = 0;
        // The dead-host ledger (host → failed opens), worker-thread only:
        // once a host refused kHostFailureLimit probes it is skipped without
        // a request for the rest of the session. Without this the shuffled
        // walk kept returning to the Apple CDN's dead clips (~half the
        // catalog from this network) until the give-up cap ended the session
        // — the owner's "stopped streaming the video" (2026-12-18).
        std::unordered_map<std::string, int> host_failures;
        // The bit-depth ledger (clip ids condemned above 8-bit HEVC): the
        // owner's hardware pass (2026-12-18) showed the 10-bit catalog clips
        // (RobinFrcd's reunion set, the community 4K .movs) reaching the
        // 8-bit-only hardware decoder and producing shapes or dying on send —
        // the frozen loading bar and the "just shapes" were these files.
        // Condemned clips skip without a probe for the rest of the session,
        // and a skip is not a failure (it must not feed the give-up cap).
        std::unordered_set<std::string> unplayable;
        bool played_since_reshuffle = false;
        while (worker_running_.load(std::memory_order_acquire) &&
               generation_.load(std::memory_order_acquire) == gen)
        {
            if (pos >= my_queue.size())
            {
                std::shuffle(my_queue.begin(), my_queue.end(), rng);
                pos = 0;
                hui::sys::log("[showcase-video] queue drained — reshuffled");
                if (!played_since_reshuffle)
                {
                    // A whole pass of dead-host skips: rest before the next
                    // pass instead of spinning the lookups — the network may
                    // be back, and the probes are not free.
                    hui::sys::log("[showcase-video] no clip played in a full pass — resting %d s",
                                  kAllDeadRestSeconds);
                    for (int i = 0; i < kAllDeadRestSeconds; ++i)
                    {
                        if (!worker_running_.load(std::memory_order_acquire) ||
                            generation_.load(std::memory_order_acquire) != gen)
                            break;
                        std::this_thread::sleep_for(std::chrono::seconds(1));
                    }
                    if (!worker_running_.load(std::memory_order_acquire) ||
                        generation_.load(std::memory_order_acquire) != gen)
                        break;
                }
                played_since_reshuffle = false;
            }
            const media::ClipEntry &clip = my_queue[pos];
            // Dead-host skip: every variant of this clip points at a host
            // the breaker has condemned — move on without spending a probe.
            bool all_hosts_dead = true;
            const std::vector<std::string> probe_urls = variant_urls(clip);
            for (const std::string &url : probe_urls)
            {
                const std::string host = url_host(url);
                const auto known = host_failures.find(host);
                if (host.empty() || known == host_failures.end() ||
                    known->second < kHostFailureLimit)
                {
                    all_hosts_dead = false;
                    break;
                }
            }
            if (!probe_urls.empty() && all_hosts_dead)
            {
                ++pos;
                continue;
            }
            // Warmed handoff (owner 2026-12-19: "continuous bg smooth video"):
            // signal the helper to pre-open the NEXT clip in queue order while
            // this one plays, so the switch costs a decoder open + first frame
            // instead of a probe + demux + decode chain under the loading bar.
            // The reshuffle boundary (pos+1 == size) has no predictable next —
            // that one transition keeps the fresh path, once per queue pass.
            {
                std::lock_guard<std::mutex> lock(warm_mtx_);
                warm_target_ = pos + 1 < my_queue.size() ? my_queue[pos + 1] : media::ClipEntry{};
                warm_target_done_ = false;
            }
            warm_cv_.notify_all();
            if (run_clip(clip, gen, host_failures, unplayable))
            {
                failures = 0;
                ++pos;
                played_since_reshuffle = true;
            }
            else
            {
                // A generation change here is a leave, not a failure.
                if (generation_.load(std::memory_order_acquire) != gen ||
                    !worker_running_.load(std::memory_order_acquire))
                    break;
                if (unplayable.count(clip.id) != 0)
                {
                    // Condemned for bit depth, not by a transient failure:
                    // moving on must not feed the consecutive-failure cap.
                    ++pos;
                    continue;
                }
                ++failures;
                hui::sys::log("[showcase-video] clip %s failed (%d in a row)", clip.id.c_str(),
                              failures);
                if (failures >= kMaxConsecutiveFailures)
                {
                    // Cooldown, NOT a quit (owner 2026-12-18): the old
                    // permanent give-up killed the backdrop for the session
                    // after one dead-host run. Rest a minute, then the walk
                    // resumes — the host breaker keeps the skipping cheap.
                    hui::sys::log("[showcase-video] %d clips in a row failed — cooling down %d s",
                                  failures, kCooldownSeconds);
                    for (int i = 0; i < kCooldownSeconds; ++i)
                    {
                        if (!worker_running_.load(std::memory_order_acquire) ||
                            generation_.load(std::memory_order_acquire) != gen)
                            break;
                        std::this_thread::sleep_for(std::chrono::seconds(1));
                    }
                    if (!worker_running_.load(std::memory_order_acquire) ||
                        generation_.load(std::memory_order_acquire) != gen)
                        break;
                    failures = 0;
                }
                ++pos;
            }
        }
    }
    hui::sys::log("[showcase-video] worker stopped");
}

void ShowcaseVideo::warmer_loop()
{
    // The next-clip helper (owner 2026-12-19: "continuous bg smooth video"):
    // parks on warm_cv_ until the worker signals the clip after the one it is
    // playing, then pre-opens it (probe + demux + first-sample health read)
    // while that episode still runs. The switch itself is then only a decoder
    // open and a first frame — no between-clips loading bar. Same lifecycle
    // as the worker: spawned by init(), joined by the destructor, parked by
    // the generation counter.
    while (worker_running_.load(std::memory_order_acquire))
    {
        media::ClipEntry target;
        {
            std::unique_lock<std::mutex> lock(warm_mtx_);
            warm_cv_.wait(lock,
                          [this]
                          {
                              return !worker_running_.load(std::memory_order_acquire) ||
                                     (!warm_target_.id.empty() && !warm_target_done_);
                          });
            if (!worker_running_.load(std::memory_order_acquire))
                break;
            if (warm_target_.id.empty() || warm_target_done_)
                continue;
            target = warm_target_;
        }
        warm_clip(target);
    }
    hui::sys::log("[showcase-video] warmer stopped");
}

void ShowcaseVideo::warm_clip(const media::ClipEntry &clip)
{
    const std::uint64_t gen = generation_.load(std::memory_order_acquire);
    // The same gates run_clip's fresh path applies, so a doomed clip (no
    // video track, unsupported codec, above-8-bit HEVC) never takes the
    // handoff slot. Between variants and between steps the generation and
    // running flags are re-checked: a leave or restart invalidates the work.
    for (const std::string &url : variant_urls(clip))
    {
        if (!worker_running_.load(std::memory_order_acquire) ||
            generation_.load(std::memory_order_acquire) != gen)
            break;
        auto reader = std::make_unique<media::HttpByteReader>();
        if (!reader->open(url))
            continue; // this variant's host did not answer: try the next
        reader->set_prefetch(kClipPrefetch);
        auto mp4 = std::make_unique<media::Mp4Stream>();
        if (!mp4->open(*reader))
            continue;
        const media::Mp4Info &info = mp4->info();
        if (info.video.empty() || info.video[0].samples.empty() || info.video[0].width == 0 ||
            info.video[0].height == 0)
            continue;
        const media::VideoTrack &track = info.video[0];
        const bool hevc = track.codec == media::VideoCodec::kHevc;
        if (track.codec != media::VideoCodec::kH264 && !hevc)
            continue; // the hardware path decodes 8-bit H.264/HEVC only
        if (hevc && !track.extradata.empty())
        {
            media::BitstreamConfig bc;
            bc.hevc = true;
            if (media::parse_codec_config(media::VideoCodec::kHevc, track.extradata.data(),
                                          track.extradata.size(), &bc) &&
                media::hevc_profile_idc(bc) > 1)
                continue; // above 8-bit Main: condemned before it plays
        }
        // Health check: read the first sample now. It validates the stream
        // end to end AND leaves those bytes in the reader's warm window, so
        // the worker's first feed read at the switch costs no network.
        std::vector<std::uint8_t> probe(track.samples[0].size);
        if (!probe.empty() && !mp4->read_sample(0, 0, probe.data(), probe.size()))
            continue;
        {
            std::lock_guard<std::mutex> lock(warm_mtx_);
            auto warmed = std::make_unique<Warmed>();
            warmed->clip_id = clip.id;
            warmed->generation = gen;
            warmed->url = url;
            warmed->reader = std::move(reader);
            warmed->mp4 = std::move(mp4);
            warmed_ = std::move(warmed);
        }
        hui::sys::log("[showcase-video][t=%lld] warmer: %s pre-opened (%ux%u %s)", log_t(),
                      clip.id.c_str(), track.width, track.height, hevc ? "hevc" : "h264");
        break;
    }
    {
        std::lock_guard<std::mutex> lock(warm_mtx_);
        warm_target_done_ = true;
    }
}

bool ShowcaseVideo::run_clip(const media::ClipEntry &clip, std::uint64_t generation,
                             std::unordered_map<std::string, int> &host_failures,
                             std::unordered_set<std::string> &unplayable)
{
    if (unplayable.count(clip.id) != 0)
        return false; // condemned for bit depth on an earlier pass
    // Warmed handoff (owner 2026-12-19: "continuous bg smooth video"): if the
    // helper thread pre-opened this clip during the previous episode, take it
    // — the probe + demux are already done, and clip_ready_ stays up so the
    // between-clips bar never shows and the held last frame carries the
    // ~half-second decoder bring-up. A miss keeps today's reset-and-bar flow.
    std::unique_ptr<Warmed> taken;
    {
        std::lock_guard<std::mutex> lock(warm_mtx_);
        if (warmed_ && warmed_->clip_id == clip.id && warmed_->generation == generation)
            taken = std::move(warmed_);
        else
            warmed_.reset(); // stale (skipped clip or new visit): drop it
    }
    if (!taken)
    {
        // A new clip episode: the gate signals reset with it (the app's
        // loading bar refills, the transition bar shows until the first frame).
        clip_ready_.store(false, std::memory_order_release);
        load_progress_.store(0.0f, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        clip_id_ = clip.id;
    }
    std::vector<std::string> urls = variant_urls(clip);
    if (urls.empty())
    {
        hui::sys::log("[showcase-video] clip %s carries no playable variant", clip.id.c_str());
        return false;
    }
    if (taken)
    {
        // The warmed variant first; the rest stay as the fallback ladder.
        const auto it = std::find(urls.begin(), urls.end(), taken->url);
        if (it == urls.end())
            taken.reset(); // its URL left the catalog — ignore the warm result
        else if (it != urls.begin())
            std::iter_swap(it, urls.begin());
    }
    int variants = 0;
    int profile_skips = 0;

    for (const std::string &url : urls)
    {
        ++variants;
        if (generation_.load(std::memory_order_acquire) != generation)
            return false;

        // ---- fetch: probe + range reads through the HTTP reader ----
        // Heap-owned: the warmed handoff moves its reader + demuxer in
        // already-opened, and Mp4Stream points at the reader for the whole
        // feed (the >16 KiB rule keeps both off the stack anyway).
        std::unique_ptr<media::HttpByteReader> reader;
        std::unique_ptr<media::Mp4Stream> mp4;
        if (taken && !taken->consumed && url == taken->url)
        {
            taken->consumed = true;
            reader = std::move(taken->reader);
            mp4 = std::move(taken->mp4);
            hui::sys::log("[showcase-video][t=%lld] %s: warmed handoff — probe + demux skipped",
                          log_t(), clip.id.c_str());
        }
        else
        {
            reader = std::make_unique<media::HttpByteReader>();
            if (!reader->open(url))
            {
                const std::string host = url_host(url);
                if (!host.empty())
                    ++host_failures[host];
                hui::sys::log("[showcase-video] %s unreachable", url.c_str());
                continue;
            }
            {
                const std::string host = url_host(url);
                if (!host.empty())
                    host_failures[host] = 0; // the host answered: not dead
            }
            if (!reader->ranges_honoured())
                hui::sys::log("[showcase-video] %s ignores ranges — pulling whole file",
                              url.c_str());
            // A window of a few seconds of clip, so the feed's synchronous
            // reads miss the network only once per few seconds.
            reader->set_prefetch(kClipPrefetch);
            bump_load(0.15f);

            // ---- demux ----
            mp4 = std::make_unique<media::Mp4Stream>();
            if (!mp4->open(*reader))
            {
                hui::sys::log("[showcase-video] %s is not a playable MP4", url.c_str());
                continue;
            }
            bump_load(0.4f);
        }
        const media::Mp4Info &info = mp4->info();
        if (info.video.empty())
        {
            hui::sys::log("[showcase-video] %s carries no video track", url.c_str());
            continue;
        }
        const media::VideoTrack &track = info.video[0];
        if (track.samples.empty() || track.width == 0 || track.height == 0)
        {
            hui::sys::log("[showcase-video] %s video track is empty", url.c_str());
            continue;
        }
        media::VdecCodec vcodec;
        if (track.codec == media::VideoCodec::kH264)
            vcodec = media::VdecCodec::kH264;
        else if (track.codec == media::VideoCodec::kHevc)
            vcodec = media::VdecCodec::kHevc;
        else
        {
            hui::sys::log("[showcase-video] %s codec unsupported (only H.264/HEVC 8-bit)",
                          url.c_str());
            continue;
        }

        // ---- hardware decoder ----
        media::VdecNative vdec;
        if (!vdec.open(vcodec, track.width, track.height, track.extradata))
        {
            hui::sys::log("[showcase-video] decoder open failed for %s (%ux%u)", url.c_str(),
                          track.width, track.height);
            continue;
        }
        bump_load(0.65f);
        media::BitstreamConfig bc;
        bc.hevc = vcodec == media::VdecCodec::kHevc;
        if (!track.extradata.empty())
        {
            if (!media::parse_codec_config(track.codec, track.extradata.data(),
                                           track.extradata.size(), &bc))
                hui::sys::log("[showcase-video] %s config box unparseable — in-band only",
                              url.c_str());
        }
        // 8-bit Main only (owner hardware pass 2026-12-18): the profile sits
        // in the SPS at a fixed bit offset, so this costs nothing and catches
        // the 10-bit clips before a single sample reaches the decoder.
        if (bc.hevc)
        {
            const int profile = media::hevc_profile_idc(bc);
            if (profile > 1)
            {
                hui::sys::log("[showcase-video] %s: HEVC profile %d — above 8-bit Main; the "
                              "hardware path decodes 8-bit only",
                              url.c_str(), profile);
                ++profile_skips;
                continue;
            }
        }
        state_.store(static_cast<std::uint8_t>(State::kPlaying), std::memory_order_release);
        hui::sys::log("[showcase-video] decoding %s: %ux%u %s, %zu samples, %.1fs", url.c_str(),
                      track.width, track.height,
                      vcodec == media::VdecCodec::kHevc ? "hevc" : "h264", track.samples.size(),
                      track.duration_seconds());

        // ---- feed → decode → convert loop, paced to the clip's native rate ----
        // Buffers on the heap (the >16 KiB rule). Worst-case Annex-B size:
        // 1-byte length prefixes expand 4x, plus the parameter-set preamble.
        std::size_t max_au = 0;
        for (const auto &s : track.samples)
            max_au = std::max(max_au, static_cast<std::size_t>(s.size));
        std::vector<std::uint8_t> au_buf(max_au + 16);
        std::vector<std::uint8_t> annexb_buf(max_au * 4 + 16384);

        Clock::time_point feed_target = Clock::now();
        std::size_t sample_idx = 0;
        bool draining = false;
        bool done = false;
        // Episode watchdog (owner 2026-12-18: visits that sat on the gradient
        // / "wavy colours" backdrop): a clip that never delivers a first
        // frame, or stops delivering mid-clip, is abandoned for the next
        // variant instead of riding a 20-30 s timeout chain past the gate.
        const Clock::time_point clip_start = Clock::now();
        Clock::time_point last_pub = clip_start;
        bool got_frame = false;
        while (!done && worker_running_.load(std::memory_order_acquire) &&
               generation_.load(std::memory_order_acquire) == generation)
        {
            const Clock::time_point tick = Clock::now();
            if (got_frame && tick - last_pub > std::chrono::seconds(10))
            {
                hui::sys::log("[showcase-video][t=%lld] %s: no frame for 10 s mid-clip — "
                              "abandoned",
                              log_t(), clip.id.c_str());
                return false;
            }
            if (!got_frame && tick - clip_start > std::chrono::seconds(12))
            {
                hui::sys::log("[showcase-video][t=%lld] %s: no first frame within 12 s — "
                              "abandoned",
                              log_t(), clip.id.c_str());
                return false;
            }
            if (!draining && sample_idx < track.samples.size())
            {
                const Clock::time_point now = Clock::now();
                if (now >= feed_target)
                {
                    const media::SampleRef &sref = track.samples[sample_idx];
                    const double dur = track.timescale != 0
                                           ? static_cast<double>(sref.duration) /
                                                 static_cast<double>(track.timescale)
                                           : 1.0 / 30.0;
                    const double paced = dur > 0.0 ? dur : 1.0 / 30.0;
                    // Stall resync (owner 2026-12-18: jerky playback): a
                    // blocking read can leave the feed clock far behind, and
                    // feeding the backlog back-to-back overflows the
                    // decoder's ~4-AU input ring — the dropped pictures are
                    // the judder. Once the backlog exceeds the ring, snap the
                    // clock to now and re-pace from there: the backdrop is
                    // ambient, a slipped timeline is invisible, a dropped
                    // frame is not.
                    const long long behind_ms =
                        std::chrono::duration_cast<std::chrono::milliseconds>(now - feed_target)
                            .count();
                    if (behind_ms > 4 * static_cast<long long>(paced * 1000.0))
                        feed_target = now;
                    if (!mp4->read_sample(0, sample_idx, au_buf.data(), sref.size))
                    {
                        hui::sys::log("[showcase-video] sample %zu read failed at %s", sample_idx,
                                      url.c_str());
                        return false;
                    }
                    const std::size_t annexb_n = media::to_annexb(
                        au_buf.data(), sref.size, bc, annexb_buf.data(), annexb_buf.size());
                    if (annexb_n == 0)
                    {
                        hui::sys::log("[showcase-video] sample %zu rewrite failed — skipped",
                                      sample_idx);
                    }
                    else if (!vdec.send(annexb_buf.data(), annexb_n))
                    {
                        hui::sys::log("[showcase-video] decoder fatal on send (%s)", url.c_str());
                        return false;
                    }
                    feed_target += std::chrono::duration_cast<Clock::duration>(
                        std::chrono::duration<double>(paced));
                    ++sample_idx;
                    // Heartbeat: a "stopped streaming" report should be
                    // diagnosable from the log alone (~30 s of clip each).
                    if (sample_idx % kHeartbeatSamples == 0)
                        hui::sys::log("[showcase-video][t=%lld] %s: %zu/%zu samples fed", log_t(),
                                      clip.id.c_str(), static_cast<std::size_t>(sample_idx),
                                      track.samples.size());
                }
            }

            media::VdecFrame frame;
            const int r = vdec.receive(&frame);
            if (r == 1)
            {
                if (frame.data != nullptr)
                {
                    if (!publish_frame(frame, track.width, track.height, generation))
                        return false;
                    got_frame = true;
                    last_pub = Clock::now();
                    if (!clip_ready_.exchange(true, std::memory_order_acq_rel))
                    {
                        // The first frame of this clip: the gate opens (the
                        // app latches past its entry loading bar) and the
                        // drain bar empties for good.
                        load_progress_.store(1.0f, std::memory_order_release);
                        hui::sys::log("[showcase-video][t=%lld] %s: first frame - ready "
                                      "(coded %ux%u ypitch %u)",
                                      log_t(), clip.id.c_str(), frame.width, frame.height,
                                      frame.y_pitch);
                    }
                }
            }
            else if (r == -1)
            {
                hui::sys::log("[showcase-video] decoder fatal (%s)", url.c_str());
                return false;
            }

            if (!draining && sample_idx >= track.samples.size())
            {
                vdec.send(nullptr, 0); // end of stream: drain the tail
                draining = true;
            }
            if (draining && r == 0)
                done = true; // tail exhausted — the clip is complete

            if (r != 1)
            {
                // Sleep toward the next feed in small steps so a generation
                // change parks the worker quickly; 1 ms when there is nothing
                // scheduled (draining or waiting on the decoder).
                const Clock::time_point now = Clock::now();
                if (!draining && now < feed_target)
                {
                    const auto wait_ms =
                        std::chrono::duration_cast<std::chrono::milliseconds>(feed_target - now)
                            .count();
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(std::clamp<long long>(wait_ms, 1, 10)));
                }
                else
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        }
        vdec.close();
        if (generation_.load(std::memory_order_acquire) != generation)
            return false; // left mid-clip: not a failure
        hui::sys::log("[showcase-video][t=%lld] clip %s complete", log_t(), clip.id.c_str());
        return true;
    }
    if (variants > 0 && profile_skips == variants)
    {
        // Every rendition of this clip is above 8-bit: nothing in the session
        // will ever play it — condemn it so later passes skip the probe.
        unplayable.insert(clip.id);
        hui::sys::log("[showcase-video] clip %s: every variant is above 8-bit — condemned for "
                      "the session",
                      clip.id.c_str());
    }
    hui::sys::log("[showcase-video] every variant of clip %s failed", clip.id.c_str());
    return false;
}

void ShowcaseVideo::bump_load(float progress)
{
    // Worker-thread only: a monotonic ratchet within one clip episode, so a
    // failed variant's milestones never rewind the app's bar.
    if (progress > load_progress_.load(std::memory_order_relaxed))
        load_progress_.store(progress, std::memory_order_release);
}

bool ShowcaseVideo::publish_frame(const media::VdecFrame &frame, std::uint32_t display_w,
                                  std::uint32_t display_h, std::uint64_t generation)
{
    const auto t0 = std::chrono::steady_clock::now();
    const std::uint64_t w = written_.load(std::memory_order_relaxed);
    const int slot = static_cast<int>(w % static_cast<std::uint64_t>(kRingSlots));
    // Never overwrite the slot the frame thread may still be uploading (the
    // guard only bites when the presenter lags a full ring behind).
    while (reading_slot_.load(std::memory_order_acquire) == slot)
    {
        if (generation_.load(std::memory_order_acquire) != generation)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // Cover-fit the decoded picture (coded size in, display size for the
    // aspect, MB-padded height for the UV offset) into the 1920x1080 slot.
    media::nv12_to_rgba_cover(frame.data, display_w, display_h, frame.height, frame.y_pitch,
                              slots_[slot].rgba.data(), kFrameW, kFrameH);
    dbg_publish_us_.store(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0)
            .count());
    written_.store(w + 1, std::memory_order_release);
    // Pace the publish to the source frame rate (owner 2026-12-18 jitter
    // flood): the convert is a ~2 Mpixel scalar loop on this thread, and
    // decoding as fast as the network allows turned every catch-up burst
    // into a CPU-starvation window where the main thread's update AND draw
    // both bloated ~80 ms (preemption hits every phase equally — the
    // uniform 159-160 ms stall signature). Capping at ~30 fps matches the
    // clips' own rate and keeps the worker off the main thread's core.
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    const auto budget = std::chrono::milliseconds(30);
    if (elapsed < budget)
        std::this_thread::sleep_for(budget - elapsed);
    return true;
}

void ShowcaseVideo::draw(hui::gfx::DrawList &list)
{
    if (state_.load(std::memory_order_acquire) != static_cast<std::uint8_t>(State::kPlaying))
        return;
    const std::uint64_t w = written_.load(std::memory_order_acquire);
    if (w == 0)
        return; // no frame yet — the gradient backdrop carries
    const std::uint64_t latest = w - 1;
    const int slot = static_cast<int>(latest % static_cast<std::uint64_t>(kRingSlots));
    if (slots_[slot].rgba.empty())
        return;
    const std::uint8_t *pixels = slots_[slot].rgba.data();

    // Upload only when there is something new (the first frame always is);
    // between clips the texture holds the last frame, so the backdrop
    // freezes for the switch instead of flashing the gradient. The
    // reading_slot_ guard spans the whole GL read: the worker's tail drain
    // publishes in bursts and must never overwrite the slot mid-upload.
    const bool upload = texture_ == 0 || latest != last_drawn_;
    if (upload)
    {
        reading_slot_.store(slot, std::memory_order_release);
        if (texture_ == 0)
        {
            glGenTextures(1, &texture_);
            glBindTexture(GL_TEXTURE_2D, texture_);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(kFrameW),
                         static_cast<GLsizei>(kFrameH), 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        else
        {
            glBindTexture(GL_TEXTURE_2D, texture_);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(kFrameW),
                            static_cast<GLsizei>(kFrameH), GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        }
        reading_slot_.store(-1, std::memory_order_release);
    }
    last_drawn_ = latest;

    // Full-screen quad, slightly dimmed so the verse overlay stays readable.
    list.image(texture_, {0.0f, 0.0f, static_cast<float>(kFrameW), static_cast<float>(kFrameH)},
               hui::gfx::kFullUv, {1.0f, 1.0f, 1.0f, kVideoDim});
}

} // namespace alquran