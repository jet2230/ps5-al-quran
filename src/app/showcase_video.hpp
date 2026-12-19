// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Showcase video backdrop (owner 2026-12-17: "recite verse by verse over
// a backdrop" — the whole feature). Streams a screensaver clip over HTTP
// range requests, demuxes it with the MP4 walker, rewrites samples to
// Annex-B, decodes on the console's hardware videodec2, converts NV12 to
// RGBA and presents it as the full-screen quad behind the verse overlay.
//
// Threading follows the recitation player's proven shape: ONE worker thread
// owns fetch → demux → decode → convert for the whole session; the frame
// thread only calls draw() and polls the frame ring. The worker paces the
// sample feed to the clip's native rate (the hardware decoder runs as fast
// as it is fed); a stall resyncs the clock instead of bursting to catch up.
// Clip switches bump a generation counter so a leaving worker parks at its
// next boundary instead of being killed mid-transfer.
//
// The frame ring is three cover-converted RGBA slots. The worker never
// overwrites a slot the frame thread may still be uploading (the
// reading_slot_ guard); the frame thread always takes the newest complete
// frame, so a stalled presenter drops frames instead of playing in slow
// motion — right for an ambient backdrop.
//
// The backdrop is ambient: it does NOT sync to the recitation. The verse
// overlay rides on top; when the video fails (host unreachable, decoder
// error) the themed gradient backdrop carries the screen exactly as before —
// the feature degrades to today's behaviour, never to a black hole.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "media/clip_catalog.hpp"

namespace hui::gfx
{
class DrawList;
} // namespace hui::gfx

namespace alquran::media
{
struct VdecFrame;     // defined in media/vdec_native.hpp (PS5-side; the header
                      // stays include-light for app.hpp)
class HttpByteReader; // defined in media/http_byte_reader.hpp
class Mp4Stream;      // defined in media/mp4_stream.hpp
} // namespace alquran::media

namespace alquran
{

class ShowcaseVideo
{
  public:
    enum class State : std::uint8_t
    {
        kIdle,    // nothing running; the gradient backdrop carries
        kLoading, // opening the clip (probe + demux + decoder bring-up)
        kPlaying, // frames flowing into the ring
        kError,   // the clip chain kept failing; gradient carries, retry on
                  // the next start()
    };

    // Both defaulted special members are declared here and defined out of
    // line in the .cpp: Warmed holds unique_ptrs to types this header only
    // forward-declares, and an inline definition would make every TU that
    // constructs a ShowcaseVideo instantiate their destructors incomplete.
    ShowcaseVideo();
    ~ShowcaseVideo();
    ShowcaseVideo(const ShowcaseVideo &) = delete;
    ShowcaseVideo &operator=(const ShowcaseVideo &) = delete;

    // Loads the bundled catalog (assets/showcase_clips.json, read through the
    // same save::read_file path the language registry uses) and starts the
    // worker thread. False when the catalog is missing or unparseable — the
    // app then keeps the gradient backdrop and logs once.
    bool init(std::string *error);

    // Begins (or restarts) the backdrop loop: a shuffled walk through the
    // catalog, one clip at a time, reshuffling when the queue drains. Safe
    // to call while playing (switches clips) and while stopped.
    void start();
    // Runs ONE catalog clip on an endless loop (the home main-menu backdrop,
    // owner 2026-12-19: the Siamese Fighting Fish). Replaces whatever the
    // worker was serving; the reshuffle path replays a single-clip queue
    // forever. False when the id is not in the catalog (gradient carries).
    bool start_loop_single(const std::string &clip_id);
    // Stops the backdrop: the worker parks at its next boundary, the ring is
    // dropped and draw() draws nothing (the app's gradient backdrop shows
    // through). Does not join the worker thread — that outlives the screen.
    void stop();

    // Frame thread: uploads the newest frame and draws the full-screen quad
    // (slightly dimmed so the verse stays readable). No-op when no frame is
    // ready — the gradient backdrop carries until one is.
    void draw(hui::gfx::DrawList &list);

    State state() const
    {
        return static_cast<State>(state_.load(std::memory_order_acquire));
    }
    // The catalog id of the clip in flight (badge/debug), "" when none.
    std::string clip_id() const;

    // ---- loading gate (owner 2026-12-18: "do not show anything until the
    // video buffer is loaded and ready to play") ----
    // Bring-up progress of the clip in flight, 0..1: milestones as the
    // worker probes the host, demuxes and opens the decoder, 1 with the
    // first published frame. The app's loading bar DRAINS with it (full
    // when the fetch starts, empty when the clip is ready).
    float load_progress() const
    {
        return load_progress_.load(std::memory_order_acquire);
    }
    // True from the current clip's first published frame until the worker
    // starts the next one — the app gates its entry on this and shows the
    // transition bar over the frozen frame while it is false.
    bool clip_ready() const
    {
        return clip_ready_.load(std::memory_order_acquire);
    }
    // True once the worker has published at least one frame this session —
    // the entry point uses it to skip a pointless reshuffle of a primed,
    // mid-episode worker (owner 2026-12-18 wavy-gradient load window).
    bool has_frames() const
    {
        return written_.load(std::memory_order_acquire) > 0;
    }
    // Jitter forensics (owner 2026-12-18): microseconds the last publish
    // spent in the NV12->RGBA convert — the worker-side CPU hog suspect.
    std::atomic<long long> dbg_publish_us_{0};
    // Draw-side jitter forensics (owner 2026-12-19 residual): microseconds
    // the last frame-thread draw() spent overall, and how much of that was
    // the GL texture upload — the two candidates inside the app.draw phase.
    std::atomic<long long> dbg_draw_us_{0};
    std::atomic<long long> dbg_upload_us_{0};

  private:
    void worker_loop();
    void draw_impl(hui::gfx::DrawList &list);
    // One clip's whole life: variant fallback → probe → demux → decode loop.
    // Returns false when the clip could not be played (the worker tries the
    // next); a generation change mid-clip also returns false, which the
    // worker loop tells apart from a failure. host_failures is the session's
    // dead-host ledger (host → failed opens), worker-thread only. unplayable
    // is the session's bit-depth condemnation (clip ids whose every variant
    // is above 8-bit HEVC): a condemned clip skips without a probe, and the
    // worker loop counts a skip as neither play nor failure.
    bool run_clip(const media::ClipEntry &clip, std::uint64_t generation,
                  std::unordered_map<std::string, int> &host_failures,
                  std::unordered_set<std::string> &unplayable);
    // Ratchets the bring-up progress upward (worker-thread only).
    void bump_load(float progress);
    // Variant fallback: the clip's URLs in preference order (1080-SDR →
    // 1080-H264 → 4K-SDR; see select_clip_variants).
    static std::vector<std::string> variant_urls(const media::ClipEntry &clip);
    // Cover-converts one decoded frame into the ring and publishes it.
    // False when the generation changed while waiting for a free slot.
    bool publish_frame(const media::VdecFrame &frame, std::uint32_t display_w,
                       std::uint32_t display_h, std::uint64_t generation);

    // ---- next-clip warmer (owner 2026-12-19: "continuous bg smooth video")
    // ----
    // While the worker plays clip N, the helper thread pre-opens clip N+1:
    // its HTTP reader and demuxed sample table park in `warmed_`. run_clip()
    // steals a match, so the switch costs a decoder open plus a first frame
    // (the held last frame carries ~half a second) instead of a probe +
    // demux + decode chain under the between-clips loading bar. Results are
    // stamped with the clip id and the generation; a miss (skipped clip,
    // failed warm, stale stamp) falls back to the fresh path untouched.
    struct Warmed
    {
        ~Warmed(); // out of line: the reader/demuxer types are complete only in the .cpp
        std::string clip_id;
        std::uint64_t generation = 0;
        std::string url; // the variant that warmed — run_clip tries it first
        bool consumed = false;
        std::unique_ptr<media::HttpByteReader> reader;
        std::unique_ptr<media::Mp4Stream> mp4; // points at reader (heap-stable)
    };
    void warmer_loop();
    // Opens + demuxes one clip for the handoff and stores the result (or a
    // miss). Helper-thread only; parks on warm_cv_ between targets.
    void warm_clip(const media::ClipEntry &clip);

    // ---- frame ring (worker writes, frame thread reads) ----
    static constexpr int kRingSlots = 3;
    static constexpr std::uint32_t kFrameW = 1920;
    static constexpr std::uint32_t kFrameH = 1080;
    struct Slot
    {
        std::vector<std::uint8_t> nv12; // coded luma+chroma planes, row pitch included
        std::uint32_t src_w = 0;        // display size (aspect + cover crop)
        std::uint32_t src_h = 0;
        std::uint32_t coded_w = 0; // coded luma width (texture width)
        std::uint32_t coded_h = 0; // MB-padded luma height (UV plane offset)
        std::uint32_t y_pitch = 0; // luma and chroma row stride in bytes
    };

    // NV12 shader path: compile the conversion program lazily, (re)allocate
    // the plane textures and upload the new frame. Returns false when the
    // stack cannot compile the program — the caller then falls back to the
    // CPU convert + RGBA texture.
    bool ensure_video_gl(const Slot &slot);
    // Offscreen conversion pass: the shader writes an RGBA texture of this
    // frame; the kit's batch then presents it through the proven path (an
    // immediate draw here lands on a target the runtime never presents —
    // diag 2026-12-19: draw glerr 0 but nothing on screen).
    void render_convert();
    // CPU fallback: convert the slot to RGBA and upload it as texture_.
    void upload_rgba_fallback(const Slot &slot);

    std::vector<media::ClipEntry> catalog_; // immutable after init
    std::vector<media::ClipEntry> queue_;   // shuffled order, written by start()
    mutable std::mutex mutex_;              // guards queue_ + clip_id_
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<std::uint8_t> state_{0};
    std::string clip_id_;
    // The loading gate's two signals (worker writes, frame thread reads).
    std::atomic<float> load_progress_{0.0f};
    std::atomic<bool> clip_ready_{false};

    Slot slots_[kRingSlots];
    std::atomic<std::uint64_t> written_{0}; // worker: next seq to write
    std::atomic<int> reading_slot_{-1};     // frame thread: slot in flight
    std::uint64_t last_drawn_ = ~0ull;      // frame thread only
    std::uint32_t texture_ = 0;             // GL name, frame thread only
    // NV12-to-RGB shader path: the frame thread uploads the coded planes
    // (half the bytes of RGBA) and the fragment shader converts, which keeps
    // the per-frame driver copy inside the vblank budget (owner 2026-12-19:
    // home-fish stutter). video_prog_ == 0 means the stack could not compile
    // it; upload_rgba_fallback() + list.image() then carry the old path.
    std::uint32_t video_prog_ = 0;
    std::uint32_t video_vao_ =
        0;                       // empty VAO: core profile refuses attribute-less draws without one
    std::uint32_t y_tex_ = 0;    // luma plane (R8)
    std::uint32_t uv_tex_ = 0;   // chroma plane (RG8)
    std::uint32_t conv_fbo_ = 0; // offscreen target for the NV12 convert
    std::uint32_t conv_tex_ = 0; // converted RGBA the kit batch presents
    std::int32_t loc_y_ = -1;
    std::int32_t loc_uv_ = -1;
    std::int32_t loc_uv_scale_ = -1;
    std::int32_t loc_uv_offset_ = -1;
    std::uint32_t tex_w_ = 0; // coded geometry the current textures hold
    std::uint32_t tex_h_ = 0;
    std::uint32_t tex_pitch_ = 0;
    bool video_prog_tried_ = false;
    bool quad_logged_ = false;                    // one-shot: first quad draw logs its GL error
    bool diag_[4] = {false, false, false, false}; // one-shot diag-file lines
    float uv_scale_[2] = {1.0f, 1.0f};            // cover-crop mapping, set per upload
    float uv_offset_[2] = {0.0f, 0.0f};
    std::vector<std::uint8_t> rgba_fallback_; // CPU convert when no shader path
    std::int64_t last_pub_ms_ = 0;            // worker only: publish-gap detector

    std::thread worker_;
    std::atomic<bool> worker_running_{false};

    // The warmer's state (worker + helper threads, guarded by warm_mtx_).
    std::thread warmer_;
    std::mutex warm_mtx_;
    std::condition_variable warm_cv_;
    media::ClipEntry warm_target_;   // the clip the helper should pre-open
    bool warm_target_done_ = true;   // helper finished (hit or miss) with it
    std::unique_ptr<Warmed> warmed_; // the completed handoff, if any
};

} // namespace alquran