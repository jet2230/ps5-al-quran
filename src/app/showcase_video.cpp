// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// The Showcase backdrop's worker: fetch → demux → Annex-B → hardware decode
// → NV12→RGBA → frame ring. See showcase_video.hpp for the contract; this
// file is the machinery.

#include "app/showcase_video.hpp"

#include "app/pack_fetch.hpp"
#include "core/diag.hpp"
#include "core/save_file.hpp"
#include "gfx/draw_list.hpp"
#include "gfx/gl_program.hpp"
#include "media/annexb.hpp"
#include "media/http_byte_reader.hpp"
#include "media/mp4_stream.hpp"
#include "media/nv12_convert.hpp"
#include "media/vdec_native.hpp"
#include "platform/ps5/system.hpp"

#include <GL/glcorearb.h>

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <sys/stat.h>
#include <sys/types.h>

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

// The home-clip cache (owner 2026-12-20): /app0 survives app updates, so a
// downloaded backdrop clip outlives the release that fetched it.
constexpr const char *kCacheDir = "/app0/cache/showcase";
// A sane clip download is many MB; anything below this floor is an error
// page or a truncated transfer, and is never renamed into place.
constexpr std::size_t kMinCacheBytes = 1u << 20;

// NV12 -> RGB conversion quad. The sources carry no #version line; the kit
// prepends "#version 460 core". Mirrors media/nv12_convert.cpp (BT.709
// limited range, clamped); the UV texture is RG8, so r = Cb and g = Cr.
const char *kVideoVertSrc = R"(
out vec2 v_uv;
void main()
{
    // Full-screen strip derived from gl_VertexID: no vertex attributes at
    // all, so the program cannot be mis-wired by attribute locations and no
    // VAO layout is involved (the stack's linker picks locations freely).
    vec2 t = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    v_uv = t;
    gl_Position = vec4(t * 2.0 - 1.0, 0.0, 1.0);
}
)";

const char *kVideoFragSrc = R"(
in vec2 v_uv;
out vec4 o_color;
uniform sampler2D u_y;
uniform sampler2D u_uv;
uniform vec2 u_uv_scale;
uniform vec2 u_uv_offset;
void main()
{
    vec2 uv = v_uv * u_uv_scale + u_uv_offset;
    float y = (texture(u_y, uv).r - 0.0627451) * 1.1643836;
    float cb = texture(u_uv, uv).r - 0.5;
    float cr = texture(u_uv, uv).g - 0.5;
    float r = y + 1.7929 * cr;
    float g = y - 0.2132 * cb - 0.5326 * cr;
    float b = y + 2.1124 * cb;
    o_color = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);
}
)";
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

// mkdir -p for the cache folder (the updater keeps its own copy; this is
// the cache's). False when a level cannot be created.
bool mkdir_p(const std::string &path)
{
    if (path.empty())
        return true;
    struct stat info
    {
    };
    if (stat(path.c_str(), &info) == 0)
        return S_ISDIR(info.st_mode) != 0;
    const std::size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && slash > 0 && !mkdir_p(path.substr(0, slash)))
        return false;
    return ::mkdir(path.c_str(), 0777) == 0 || errno == EEXIST;
}
} // namespace

ShowcaseVideo::ShowcaseVideo()
{
}

ShowcaseVideo::Warmed::~Warmed()
{
}

ShowcaseVideo::ParkedEpisode::~ParkedEpisode()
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
    if (cache_dl_.joinable())
        cache_dl_.join();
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
    // Ring slots hold pitched NV12 now; the vectors size themselves at the
    // first publish (heap, per the >16 KiB rule).
    worker_running_.store(true, std::memory_order_release);
    worker_ = std::thread(&ShowcaseVideo::worker_loop, this);
    warmer_ = std::thread(&ShowcaseVideo::warmer_loop, this);
    hui::sys::log("[showcase-video] catalog loaded: %zu clips", catalog_.size());
    write_diag("=== init, catalog %zu clips", catalog_.size());
    return true;
}

void ShowcaseVideo::start()
{
    // A fresh walk starts with no pending resume nudge (owner 2026-12-22).
    resume_request_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (prime_pending_ && !prime_queue_.empty())
        {
            // First visit (owner 2026-12-20): reuse the queue prime() built
            // at launch, so its head is the clip the warmer pre-opened — the
            // switch steals the handoff instead of probing from cold.
            queue_ = prime_queue_;
            prime_queue_.clear();
            prime_pending_ = false;
        }
        else
        {
            queue_ = catalog_;
            std::shuffle(queue_.begin(), queue_.end(), std::mt19937{seed_from_clock()});
        }
        // Resume-first (owner 2026-12-20): a clip the user left mid-play
        // heads the new walk, so re-entering Showcase continues it exactly
        // where the menu visit interrupted — not a different clip from
        // cold. A parked clip that left the catalog falls through to the
        // fresh walk.
        if (parked_)
        {
            const auto it =
                std::find_if(queue_.begin(), queue_.end(), [this](const media::ClipEntry &e)
                             { return e.id == parked_->clip_id; });
            if (it != queue_.end())
            {
                if (it != queue_.begin())
                    std::iter_swap(queue_.begin(), it);
                hui::sys::log("[showcase-video] resume: %s heads the walk at sample %zu",
                              parked_->clip_id.c_str(), parked_->sample_idx);
            }
            else
            {
                hui::sys::log("[showcase-video] resume: %s left the catalog — fresh walk",
                              parked_->clip_id.c_str());
                parked_.reset();
            }
        }
        single_loop_queue_ = false;
    }
    generation_.fetch_add(1, std::memory_order_acq_rel);
}

void ShowcaseVideo::prime_first_showcase_clip()
{
    if (catalog_.empty())
        return;
    media::ClipEntry target;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!prime_pending_)
            return; // the first Showcase visit already happened
        if (prime_queue_.empty())
        {
            prime_queue_ = catalog_;
            std::shuffle(prime_queue_.begin(), prime_queue_.end(), std::mt19937{seed_from_clock()});
        }
        if (prime_queue_.empty())
            return;
        target = prime_queue_.front();
    }
    {
        std::lock_guard<std::mutex> lock(warm_mtx_);
        if (warmed_ != nullptr && warmed_->clip_id == target.id)
            return; // already primed for this clip
        if (!warm_target_done_)
            return; // a warm is already running (cannot overlap in practice)
        warm_target_ = target;
        warm_prime_ = true;
        warm_target_done_ = false;
    }
    warm_cv_.notify_all();
    hui::sys::log("[showcase-video][t=%lld] priming first showcase clip %s while home loops",
                  log_t(), target.id.c_str());
}

std::string ShowcaseVideo::local_clip_path(const std::string &clip_id)
{
    return std::string(kCacheDir) + "/" + clip_id + ".mp4";
}

void ShowcaseVideo::park_episode(const std::string &clip_id, const std::string &url,
                                 std::unique_ptr<media::HttpByteReader> reader,
                                 std::unique_ptr<media::Mp4Stream> mp4,
                                 std::unique_ptr<media::VdecNative> vdec, std::size_t sample_idx)
{
    std::lock_guard<std::mutex> lock(mutex_);
    parked_ = std::make_unique<ParkedEpisode>();
    parked_->clip_id = clip_id;
    parked_->url = url;
    parked_->reader = std::move(reader);
    parked_->mp4 = std::move(mp4);
    parked_->vdec = std::move(vdec);
    parked_->sample_idx = sample_idx;
}

void ShowcaseVideo::cache_home_clip(const std::string &clip_id)
{
    media::ClipEntry clip;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const media::ClipEntry &entry : catalog_)
        {
            if (entry.id == clip_id)
            {
                clip = entry;
                found = true;
                break;
            }
        }
    }
    if (!found)
    {
        hui::sys::log("[showcase-video] cache: clip %s not in catalog", clip_id.c_str());
        return;
    }
    const std::string dest = local_clip_path(clip_id);
    struct stat info
    {
    };
    if (stat(dest.c_str(), &info) == 0 && info.st_size >= static_cast<off_t>(kMinCacheBytes))
    {
        hui::sys::log("[showcase-video] cache: %s already cached (%lld B)", clip_id.c_str(),
                      static_cast<long long>(info.st_size));
        return;
    }
    const std::vector<std::string> urls = variant_urls(clip);
    if (urls.empty())
    {
        hui::sys::log("[showcase-video] cache: %s carries no playable variant", clip_id.c_str());
        return;
    }
    if (cache_dl_busy_.exchange(true, std::memory_order_acq_rel))
        return; // one download at a time
    if (cache_dl_.joinable())
        cache_dl_.join(); // reap a finished download before reassigning
    hui::sys::log("[showcase-video] cache: downloading home clip %s -> %s", clip_id.c_str(),
                  dest.c_str());
    cache_dl_ = std::thread(&ShowcaseVideo::cache_download_loop, this, urls.front(), dest);
}

void ShowcaseVideo::cache_download_loop(std::string url, std::string dest)
{
    // The .part name keeps a half-written file out of playback's way; the
    // rename lands only a complete, sane-sized download. The catalog carries
    // no digest: the size floor rejects error pages, and the demuxer rejects
    // anything that is not a playable MP4 at playback time (which then falls
    // through to the HTTP ladder).
    const std::string part = dest + ".part";
    std::string error;
    bool ok = false;
    if (mkdir_p(kCacheDir))
        ok = fetch::fetch_file(url, part, nullptr, &error);
    else
        error = "cache dir not creatable";
    struct stat info
    {
    };
    const long long size =
        stat(part.c_str(), &info) == 0 ? static_cast<long long>(info.st_size) : 0;
    if (ok && size >= static_cast<long long>(kMinCacheBytes) &&
        std::rename(part.c_str(), dest.c_str()) == 0)
    {
        hui::sys::log("[showcase-video] cache: %s cached (%lld B)", dest.c_str(), size);
    }
    else
    {
        hui::sys::log("[showcase-video] cache: download failed (%s; %lld B) — streaming carries",
                      error.c_str(), size);
        std::remove(part.c_str());
    }
    cache_dl_busy_.store(false, std::memory_order_release);
}

bool ShowcaseVideo::start_loop_single(const std::string &clip_id)
{
    media::ClipEntry found;
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const media::ClipEntry &clip : catalog_)
        {
            if (clip.id == clip_id)
            {
                found = clip;
                ok = true;
                break;
            }
        }
        queue_ = ok ? std::vector<media::ClipEntry>{found} : std::vector<media::ClipEntry>{};
        // The home backdrop's single-clip loop: its episodes never park (a
        // parked Showcase episode must survive the menu visit).
        single_loop_queue_ = true;
    }
    if (!ok)
    {
        hui::sys::log("[showcase-video] loop-single clip %s not in catalog", clip_id.c_str());
        return false;
    }
    // A fresh loop starts with no pending resume nudge (owner 2026-12-22).
    resume_request_.store(false, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_acq_rel);
    return true;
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
        bool parkable = true;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            my_queue = queue_;
            parkable = !single_loop_queue_;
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
                    // be back, and the probes are not free. The app's
                    // connectivity probe can wake the rest early (owner
                    // 2026-12-22: "when the internet connection is picked up
                    // it let it resume"): on the wake the dead-host ledger
                    // clears, so the next pass re-probes the hosts the drop
                    // condemned instead of skipping them all over again.
                    hui::sys::log("[showcase-video] no clip played in a full pass — resting %d s",
                                  kAllDeadRestSeconds);
                    bool woken = false;
                    for (int i = 0; i < kAllDeadRestSeconds; ++i)
                    {
                        if (!worker_running_.load(std::memory_order_acquire) ||
                            generation_.load(std::memory_order_acquire) != gen)
                            break;
                        if (resume_request_.exchange(false, std::memory_order_acq_rel))
                        {
                            woken = true;
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::seconds(1));
                    }
                    if (!worker_running_.load(std::memory_order_acquire) ||
                        generation_.load(std::memory_order_acquire) != gen)
                        break;
                    if (woken)
                    {
                        hui::sys::log("[showcase-video] connectivity restored — re-probing hosts");
                        host_failures.clear();
                        failures = 0;
                    }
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
                warm_prime_ = false; // between-clips warms never outlive their generation
            }
            warm_cv_.notify_all();
            if (run_clip(clip, gen, host_failures, unplayable, parkable))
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
                    // The connectivity probe wakes the cooldown early (owner
                    // 2026-12-22) and clears the ledger with it.
                    hui::sys::log("[showcase-video] %d clips in a row failed — cooling down %d s",
                                  failures, kCooldownSeconds);
                    bool woken = false;
                    for (int i = 0; i < kCooldownSeconds; ++i)
                    {
                        if (!worker_running_.load(std::memory_order_acquire) ||
                            generation_.load(std::memory_order_acquire) != gen)
                            break;
                        if (resume_request_.exchange(false, std::memory_order_acq_rel))
                        {
                            woken = true;
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::seconds(1));
                    }
                    if (!worker_running_.load(std::memory_order_acquire) ||
                        generation_.load(std::memory_order_acquire) != gen)
                        break;
                    if (woken)
                    {
                        // The app confirmed the connection is back: the
                        // ledger's condemned hosts may answer again, so the
                        // walk re-probes them. A full cooldown (no wake)
                        // keeps the ledger — skipping stays cheap while the
                        // link is still down.
                        hui::sys::log("[showcase-video] connectivity restored — re-probing hosts");
                        host_failures.clear();
                    }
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
        bool prime = false;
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
            prime = warm_prime_;
        }
        warm_clip(target, prime);
    }
    hui::sys::log("[showcase-video] warmer stopped");
}

void ShowcaseVideo::warm_clip(const media::ClipEntry &clip, bool persistent)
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
            warmed->persistent = persistent;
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
                             std::unordered_set<std::string> &unplayable, bool parkable)
{
    if (unplayable.count(clip.id) != 0)
        return false; // condemned for bit depth on an earlier pass
    // Resume a parked episode (owner 2026-12-20): the clip the user left
    // mid-play comes back with its reader, demuxer and decoder held across
    // the visit — the feed continues at the exact sample.
    std::unique_ptr<ParkedEpisode> resumed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (parked_ && parked_->clip_id == clip.id)
            resumed = std::move(parked_);
    }
    // Warmed handoff (owner 2026-12-19: "continuous bg smooth video"): if the
    // helper thread pre-opened this clip during the previous episode, take it
    // — the probe + demux are already done, and clip_ready_ stays up so the
    // between-clips bar never shows and the held last frame carries the
    // ~half-second decoder bring-up. A miss keeps today's reset-and-bar flow.
    std::unique_ptr<Warmed> taken;
    {
        std::lock_guard<std::mutex> lock(warm_mtx_);
        // The launch-primed handoff (owner 2026-12-20) survives the entry's
        // generation bump: it was warmed for exactly this visit.
        if (warmed_ && warmed_->clip_id == clip.id &&
            (warmed_->generation == generation || warmed_->persistent))
            taken = std::move(warmed_);
        else
            warmed_.reset(); // stale (skipped clip or new visit): drop it
    }
    if (!taken && resumed == nullptr)
    {
        // A new clip episode: the gate signals reset with it (the app's
        // loading bar refills, the transition bar shows until the first
        // frame). A resumed episode keeps its ready signal — its picture is
        // warm and the feed restarts within a frame.
        clip_ready_.store(false, std::memory_order_release);
        load_progress_.store(0.0f, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        clip_id_ = clip.id;
    }
    std::vector<std::string> urls = variant_urls(clip);
    // Local cache first (owner 2026-12-20): the home backdrop clip is
    // downloaded to /app0 at launch, so its episodes open from disk —
    // instant, network-free. stat-gated: a missing, empty or too-small file
    // (a failed download never renames into place) falls through to the
    // HTTP ladder untouched.
    const std::string cached = local_clip_path(clip.id);
    struct stat cached_stat
    {
    };
    if (stat(cached.c_str(), &cached_stat) == 0 &&
        cached_stat.st_size >= static_cast<off_t>(kMinCacheBytes))
        urls.insert(urls.begin(), "file://" + cached);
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
    if (resumed)
    {
        // The parked variant first; an incomplete park or a URL that left
        // the catalog drops the resume — the ladder opens fresh.
        const auto it = std::find(urls.begin(), urls.end(), resumed->url);
        if (it == urls.end() || !resumed->reader || !resumed->mp4 || !resumed->vdec)
            resumed.reset();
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
        // Heap-owned: the warmed handoff and the parked episode move their
        // reader + demuxer (+ decoder) in already-opened, and Mp4Stream
        // points at the reader for the whole feed (the >16 KiB rule keeps
        // both off the stack anyway).
        std::unique_ptr<media::HttpByteReader> reader;
        std::unique_ptr<media::Mp4Stream> mp4;
        std::unique_ptr<media::VdecNative> vdec;
        std::size_t start_sample = 0;
        if (resumed && url == resumed->url)
        {
            reader = std::move(resumed->reader);
            mp4 = std::move(resumed->mp4);
            vdec = std::move(resumed->vdec);
            start_sample = resumed->sample_idx;
            hui::sys::log("[showcase-video][t=%lld] %s: resumed at sample %zu — the park held",
                          log_t(), clip.id.c_str(), start_sample);
        }
        else if (taken && !taken->consumed && url == taken->url)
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
        // The resumed episode brings its decoder along; a fresh one opens
        // here. The hardware state stays off the stack (the >16 KiB rule),
        // which is also what lets the park hold it.
        bool fresh_decoder = false;
        if (vdec == nullptr)
        {
            vdec = std::make_unique<media::VdecNative>();
            if (!vdec->open(vcodec, track.width, track.height, track.extradata))
            {
                hui::sys::log("[showcase-video] decoder open failed for %s (%ux%u)", url.c_str(),
                              track.width, track.height);
                continue;
            }
            fresh_decoder = true;
        }
        if (fresh_decoder)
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
        std::size_t sample_idx = start_sample;
        bool draining = false;
        bool done = false;
        // A resumed episode whose parked connection went stale bails to the
        // next variant (set inside the loop, handled after it).
        bool stale_resume = false;
        // Episode watchdog (owner 2026-12-18: visits that sat on the gradient
        // / "wavy colours" backdrop): a clip that never delivers a first
        // frame, or stops delivering mid-clip, is abandoned for the next
        // variant instead of riding a 20-30 s timeout chain past the gate.
        const Clock::time_point clip_start = Clock::now();
        // A resumed episode is mid-clip by definition: the gap timer starts
        // from now and the first-frame watchdog never applies.
        const bool resuming = vdec != nullptr;
        Clock::time_point last_pub = resuming ? Clock::now() : clip_start;
        bool got_frame = resuming;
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
                    const auto w0 = Clock::now();
                    if (!mp4->read_sample(0, sample_idx, au_buf.data(), sref.size))
                    {
                        hui::sys::log("[showcase-video] sample %zu read failed at %s", sample_idx,
                                      url.c_str());
                        if (resuming)
                        {
                            // The parked connection went stale while the
                            // menu ran: restart this clip from the next
                            // variant instead of handing the visit to a
                            // different clip.
                            stale_resume = true;
                            break;
                        }
                        return false;
                    }
                    const auto w1 = Clock::now();
                    const std::size_t annexb_n = media::to_annexb(
                        au_buf.data(), sref.size, bc, annexb_buf.data(), annexb_buf.size());
                    if (annexb_n == 0)
                    {
                        hui::sys::log("[showcase-video] sample %zu rewrite failed — skipped",
                                      sample_idx);
                    }
                    else if (!vdec->send(annexb_buf.data(), annexb_n))
                    {
                        hui::sys::log("[showcase-video] decoder fatal on send (%s)", url.c_str());
                        return false;
                    }
                    const auto w2 = Clock::now();
                    // Worker-step attribution: the publish-gap detector
                    // (2026-12-19) shows a ~270 ms worker freeze every GOP;
                    // these timers name the step that owns it.
                    const auto step_ms = [](const Clock::time_point a, const Clock::time_point b) {
                        return std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
                    };
                    if (step_ms(w0, w1) > 100)
                        write_diag("worker read stall %lld ms at sample %zu",
                                   static_cast<long long>(step_ms(w0, w1)), sample_idx);
                    if (step_ms(w1, w2) > 100)
                        write_diag("worker send stall %lld ms at sample %zu",
                                   static_cast<long long>(step_ms(w1, w2)), sample_idx);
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
            const auto r0 = Clock::now();
            const int r = vdec->receive(&frame);
            const auto r1 = Clock::now();
            const long long recv_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(r1 - r0).count();
            if (recv_ms > 100)
                write_diag("worker recv stall %lld ms at sample %zu", recv_ms, sample_idx);
            if (r == 1)
            {
                if (frame.data != nullptr)
                {
                    if (!publish_frame(frame, track.width, track.height, generation))
                    {
                        // A leave landed inside the slot guard: park as the
                        // loop exit does, so the episode is not lost.
                        if (parkable && generation_.load(std::memory_order_acquire) != generation)
                            park_episode(clip.id, url, std::move(reader), std::move(mp4),
                                         std::move(vdec), sample_idx);
                        return false;
                    }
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
                        if (!diag_[3])
                        {
                            diag_[3] = true;
                            write_diag("worker first frame %s coded=%ux%u pitch=%u",
                                       clip.id.c_str(), frame.width, frame.height, frame.y_pitch);
                        }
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
                vdec->send(nullptr, 0); // end of stream: drain the tail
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
        if (stale_resume)
            continue; // next variant, opened fresh
        // Park or finish (owner 2026-12-20): a generation change mid-clip is
        // a leave, not an end. A catalog episode holds its whole state —
        // reader, demuxer, decoder, feed position — so re-entering Showcase
        // resumes this clip exactly here; the home loop's single-clip mode
        // never parks. A finished clip tears down as before.
        const bool left = generation_.load(std::memory_order_acquire) != generation;
        if (left && parkable)
        {
            hui::sys::log("[showcase-video][t=%lld] clip %s parked at sample %zu/%zu", log_t(),
                          clip.id.c_str(), sample_idx, track.samples.size());
            park_episode(clip.id, url, std::move(reader), std::move(mp4), std::move(vdec),
                         sample_idx);
            return false;
        }
        vdec->close();
        if (left)
            return false; // left mid-clip in single-loop mode: not a failure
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
    const auto g0 = std::chrono::steady_clock::now();
    while (reading_slot_.load(std::memory_order_acquire) == slot)
    {
        if (generation_.load(std::memory_order_acquire) != generation)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const long long guard_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g0)
            .count();
    if (guard_ms > 50)
        write_diag("guard wait %lld ms at w=%llu", guard_ms, static_cast<unsigned long long>(w));
    // Publish the decoded picture as pitched NV12: the frame thread's shader
    // converts, so this thread only pays the plane memcpy. The old scalar
    // NV12->RGBA loop cost ~34 ms here AND an 8.3 MB immediate upload cost
    // ~15 ms of driver CPU on the frame thread every video frame — that
    // pair is the home-fish stutter (owner 2026-12-19). NV12 halves the bus
    // bytes and keeps every source pixel (no re-encode).
    const std::uint32_t pitch_c = frame.c_pitch != 0 ? frame.c_pitch : frame.y_pitch;
    Slot &s = slots_[slot];
    const std::size_t y_bytes = static_cast<std::size_t>(frame.y_pitch) * frame.height;
    const std::size_t uv_rows = (frame.height + 1) / 2;
    s.nv12.resize(y_bytes + static_cast<std::size_t>(pitch_c) * uv_rows);
    for (std::uint32_t row = 0; row < frame.height; ++row)
        std::memcpy(&s.nv12[static_cast<std::size_t>(row) * frame.y_pitch],
                    &frame.data[static_cast<std::size_t>(row) * frame.y_pitch], frame.width);
    const std::uint8_t *uv_src = frame.data + y_bytes;
    for (std::size_t row = 0; row < uv_rows; ++row)
        std::memcpy(&s.nv12[y_bytes + row * pitch_c], &uv_src[row * pitch_c], frame.width);
    s.src_w = display_w;
    s.src_h = display_h;
    s.coded_w = frame.width;
    s.coded_h = frame.height;
    s.y_pitch = frame.y_pitch;
    if (!diag_[1])
    {
        diag_[1] = true;
        write_diag("first publish w=%llu src=%ux%u coded=%ux%u pitch=%u",
                   static_cast<unsigned long long>(w), display_w, display_h, frame.width,
                   frame.height, frame.y_pitch);
    }
    // Video-side freeze detector: a publish gap means the ring ran dry or
    // the worker stalled — the stutter's fingerprint regardless of the main
    // thread's own stall watchdog.
    const std::int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count();
    const std::int64_t last_ms = last_pub_ms_;
    if (last_ms != 0 && now_ms - last_ms > 100)
        write_diag("publish gap %lld ms at w=%llu", static_cast<long long>(now_ms - last_ms),
                   static_cast<unsigned long long>(w));
    last_pub_ms_ = now_ms;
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
    // Frame-thread cost of the whole backdrop step, for the stall breakdown.
    const auto t0 = std::chrono::steady_clock::now();
    draw_impl(list);
    dbg_draw_us_.store(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0)
            .count());
}

void ShowcaseVideo::draw_impl(hui::gfx::DrawList &list)
{
    if (state_.load(std::memory_order_acquire) != static_cast<std::uint8_t>(State::kPlaying))
        return;
    const std::uint64_t w = written_.load(std::memory_order_acquire);
    if (w == 0)
        return; // no frame yet — the gradient backdrop carries
    const std::uint64_t latest = w - 1;
    const int slot = static_cast<int>(latest % static_cast<std::uint64_t>(kRingSlots));
    const Slot &s = slots_[slot];
    if (!diag_[2])
    {
        diag_[2] = true;
        write_diag("draw first state=%u w=%llu slot=%d nv12=%zu",
                   static_cast<unsigned int>(state_.load(std::memory_order_acquire)),
                   static_cast<unsigned long long>(w), slot, s.nv12.size());
    }
    if (s.nv12.empty())
        return;

    // Upload only when there is something new (the first frame always is);
    // between clips the texture holds the last frame, so the backdrop
    // freezes for the switch instead of flashing the gradient. The
    // reading_slot_ guard spans the whole GL read: the worker's tail drain
    // publishes in bursts and must never overwrite the slot mid-upload.
    const bool upload = latest != last_drawn_;
    if (upload)
    {
        const auto u0 = std::chrono::steady_clock::now();
        reading_slot_.store(slot, std::memory_order_release);
        if (!ensure_video_gl(s))
            upload_rgba_fallback(s);
        else
            render_convert();
        reading_slot_.store(-1, std::memory_order_release);
        dbg_upload_us_.store(std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::steady_clock::now() - u0)
                                 .count());
    }
    else
    {
        dbg_upload_us_.store(0);
    }
    last_drawn_ = latest;

    if (video_prog_ != 0)
    {
        // The converted frame rides the kit's batch — the same proven path
        // the original build used, queued first so the menu lands on top.
        list.image(conv_tex_,
                   {0.0f, 0.0f, static_cast<float>(kFrameW), static_cast<float>(kFrameH)},
                   hui::gfx::kFullUv, {1.0f, 1.0f, 1.0f, kVideoDim});
        return;
    }
    // Full-screen quad, slightly dimmed so the verse overlay stays readable.
    list.image(texture_, {0.0f, 0.0f, static_cast<float>(kFrameW), static_cast<float>(kFrameH)},
               hui::gfx::kFullUv, {1.0f, 1.0f, 1.0f, kVideoDim});
}

bool ShowcaseVideo::ensure_video_gl(const Slot &slot)
{
    if (!video_prog_tried_)
    {
        video_prog_tried_ = true;
        video_prog_ = hui::gfx::build_program("nv12-video", kVideoVertSrc, kVideoFragSrc);
        if (video_prog_ != 0)
        {
            loc_y_ = glGetUniformLocation(video_prog_, "u_y");
            loc_uv_ = glGetUniformLocation(video_prog_, "u_uv");
            loc_uv_scale_ = glGetUniformLocation(video_prog_, "u_uv_scale");
            loc_uv_offset_ = glGetUniformLocation(video_prog_, "u_uv_offset");
            // The shader reads gl_VertexID and needs no attributes, but the
            // core profile still refuses a draw with no VAO bound (diag
            // 2026-12-19: glerr 0x502 on drawArrays) — bind an empty one.
            glGenVertexArrays(1, &video_vao_);
            // Offscreen RGBA target for the convert pass.
            glGenFramebuffers(1, &conv_fbo_);
            glGenTextures(1, &conv_tex_);
            glBindTexture(GL_TEXTURE_2D, conv_tex_);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(kFrameW),
                         static_cast<GLsizei>(kFrameH), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindFramebuffer(GL_FRAMEBUFFER, conv_fbo_);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, conv_tex_,
                                   0);
            const unsigned int status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            write_diag("conv fbo=%u status=0x%x", static_cast<unsigned int>(conv_fbo_), status);
            if (status != GL_FRAMEBUFFER_COMPLETE)
            {
                hui::sys::log("[showcase-video] conv FBO incomplete (0x%x) — CPU convert path",
                              status);
                video_prog_ = 0;
            }
            else
            {
                hui::sys::log("[showcase-video] NV12 shader path active");
            }
        }
        else
        {
            hui::sys::log("[showcase-video] NV12 shader failed to build — CPU convert path");
        }
        write_diag("prog=%u", static_cast<unsigned int>(video_prog_));
    }
    if (video_prog_ == 0)
        return false;

    // Plane textures: R8 luma + RG8 chroma, reallocated when the clip's
    // coded geometry changes (row pitch included).
    if (tex_w_ != slot.coded_w || tex_h_ != slot.coded_h || tex_pitch_ != slot.y_pitch)
    {
        tex_w_ = slot.coded_w;
        tex_h_ = slot.coded_h;
        tex_pitch_ = slot.y_pitch;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glGenTextures(1, &y_tex_);
        glBindTexture(GL_TEXTURE_2D, y_tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, static_cast<GLsizei>(slot.coded_w),
                     static_cast<GLsizei>(slot.coded_h), 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenTextures(1, &uv_tex_);
        glBindTexture(GL_TEXTURE_2D, uv_tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, static_cast<GLsizei>((slot.coded_w + 1) / 2),
                     static_cast<GLsizei>((slot.coded_h + 1) / 2), 0, GL_RG, GL_UNSIGNED_BYTE,
                     nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    // Cover-crop mapping: screen-normalised uv -> coded-plane-normalised uv,
    // mirroring nv12_to_rgba_cover's centre crop.
    if (slot.src_w != 0 && slot.src_h != 0)
    {
        const double scale = std::max(static_cast<double>(kFrameW) / slot.src_w,
                                      static_cast<double>(kFrameH) / slot.src_h);
        const double vis_w = static_cast<double>(kFrameW) / scale;
        const double vis_h = static_cast<double>(kFrameH) / scale;
        const double off_x = (static_cast<double>(slot.src_w) - vis_w) * 0.5;
        const double off_y = (static_cast<double>(slot.src_h) - vis_h) * 0.5;
        uv_scale_[0] = static_cast<float>(static_cast<double>(kFrameW) / (scale * slot.src_w));
        uv_scale_[1] = static_cast<float>(static_cast<double>(kFrameH) / (scale * slot.src_h));
        uv_offset_[0] = static_cast<float>(off_x / slot.src_w);
        uv_offset_[1] = static_cast<float>(off_y / slot.src_h);
    }

    // Upload both planes with their row pitches; ~4.2 MB total instead of
    // 8.3, and the driver copy stays inside the vblank budget.
    const std::size_t y_bytes = static_cast<std::size_t>(slot.y_pitch) * slot.coded_h;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    // Row length is in PIXELS of the upload format: R8 takes the byte pitch,
    // RG8 takes half of it (two bytes per pixel).
    glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLsizei>(slot.y_pitch));
    glBindTexture(GL_TEXTURE_2D, y_tex_);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(slot.coded_w),
                    static_cast<GLsizei>(slot.coded_h), GL_RED, GL_UNSIGNED_BYTE, slot.nv12.data());
    glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLsizei>(slot.y_pitch / 2));
    glBindTexture(GL_TEXTURE_2D, uv_tex_);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>((slot.coded_w + 1) / 2),
                    static_cast<GLsizei>((slot.coded_h + 1) / 2), GL_RG, GL_UNSIGNED_BYTE,
                    slot.nv12.data() + y_bytes);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    if (!diag_[0])
    {
        diag_[0] = true;
        write_diag("upload glerr=0x%x w=%u h=%u pitch=%u", static_cast<unsigned int>(glGetError()),
                   slot.coded_w, slot.coded_h, slot.y_pitch);
    }
    return true;
}

void ShowcaseVideo::render_convert()
{
    glBindFramebuffer(GL_FRAMEBUFFER, conv_fbo_);
    glViewport(0, 0, static_cast<GLsizei>(kFrameW), static_cast<GLsizei>(kFrameH));
    glUseProgram(video_prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, y_tex_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, uv_tex_);
    glUniform1i(loc_y_, 0);
    glUniform1i(loc_uv_, 1);
    glUniform2f(loc_uv_scale_, uv_scale_[0], uv_scale_[1]);
    glUniform2f(loc_uv_offset_, uv_offset_[0], uv_offset_[1]);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glBindVertexArray(video_vao_);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glActiveTexture(GL_TEXTURE0);
    if (!quad_logged_)
    {
        quad_logged_ = true;
        const unsigned int err = static_cast<unsigned int>(glGetError());
        hui::sys::log("[showcase-video] first convert pass run, glerr=0x%x", err);
        write_diag("convert glerr=0x%x", err);
    }
}

void ShowcaseVideo::upload_rgba_fallback(const Slot &slot)
{
    if (rgba_fallback_.size() != static_cast<std::size_t>(kFrameW) * kFrameH * 4u)
        rgba_fallback_.resize(static_cast<std::size_t>(kFrameW) * kFrameH * 4u);
    media::nv12_to_rgba_cover(slot.nv12.data(), slot.src_w, slot.src_h, slot.coded_h, slot.y_pitch,
                              rgba_fallback_.data(), kFrameW, kFrameH);
    if (texture_ == 0)
    {
        glGenTextures(1, &texture_);
        glBindTexture(GL_TEXTURE_2D, texture_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(kFrameW),
                     static_cast<GLsizei>(kFrameH), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     rgba_fallback_.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    else
    {
        glBindTexture(GL_TEXTURE_2D, texture_);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(kFrameW),
                        static_cast<GLsizei>(kFrameH), GL_RGBA, GL_UNSIGNED_BYTE,
                        rgba_fallback_.data());
    }
}

} // namespace alquran