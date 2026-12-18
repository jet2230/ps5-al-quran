// Derived from EVO Player (projects/evoplayer/media) - Copyright (C) 2026 Sain Saji
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Hardware decode for the Showcase backdrop (owner 2026-12-17: "yes of
// course, thats the whole of this feature"): the VCN block through
// libSceVideodec2, ported from EVO Player's hardware-verified backend
// (media/src/evo_vdec_native.c, proven on console from 2026-09-03 through
// 2026-10-01). H.264/HEVC 8-bit only — the catalog is SDR 4:2:0, so the
// module speaks Annex-B in and NV12 out, and nothing else.
//
// The EVO seams this module deliberately does NOT carry: ffmpeg bitstream
// filters (the app's annexb.hpp does the length-prefix rewrite and injects
// the parameter sets instead), Dolby Vision RPU reshaping, VP9, the stats
// ring, and the nwd hang watchdog — a sceVideodec2 call that never returns
// simply wedges the calling thread here, the same contract EVO's playback
// controller lives under.
//
// Threading: no worker thread. EVO's backend is driven synchronously by its
// play loop; every hardware call in this module runs on the calling thread.
// All methods must therefore be called from ONE thread and never re-entered
// (the backdrop worker owns the object for its lifetime).

#pragma once

#include "media/sce_videodec2.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace alquran::media
{

enum class VdecCodec : std::uint8_t
{
    kH264,
    kHevc
};

// One decoded picture, NV12: the Y plane starts at `data` and the
// interleaved UV plane sits behind it at data + y_pitch * height. Both
// planes BORROW decoder memory (the frame-pool slot the hardware wrote):
// the pointer stays valid only until the next send/receive/flush/close call
// on this decoder — present or copy the frame before making any further
// call, exactly like EVO's evo_vdec_receive contract.
//
// `height` is the MB-padded CODED luma height the decoder reports (a 1080p
// picture is 1088), which is also where the UV plane starts; `width` is the
// coded luma width. Crop to the display size at present time if they differ.
struct VdecFrame
{
    const std::uint8_t *data = nullptr;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t y_pitch = 0; // luma stride in bytes
    std::uint32_t c_pitch = 0; // NV12: chroma row stride == luma stride
};

class VdecNative
{
  public:
    VdecNative() = default;
    // Tears the decoder down if it is still up (no-op otherwise).
    ~VdecNative()
    {
        close();
    }
    VdecNative(const VdecNative &) = delete;
    VdecNative &operator=(const VdecNative &) = delete;

    // Brings the decoder up for a stream of `codec` at coded size w x h
    // (rounded to 16, then to the 64 CTB size when that stays under the
    // 3840x2176 ceiling — EVO's open() sizing). `extradata` is the track's
    // avcC or hvcC box payload; when it parses, its parameter sets are
    // injected in front of the first AU as a defensive second layer behind
    // the caller's own to_annexb() injection. Re-opening an open instance
    // closes it first. False when any bring-up stage fails (the memory is
    // then torn down again) or the size exceeds the ceiling.
    bool open(VdecCodec codec, std::uint32_t w, std::uint32_t h,
              const std::vector<std::uint8_t> &extradata);

    // Submits one Annex-B access unit (start-code NALs; the caller has
    // already run it through to_annexb(), parameter sets in band). A null
    // pointer or n == 0 is the end-of-stream signal: everything buffered is
    // drained through sceVideodec2Flush so receive() can hand out the tail.
    // False on a fatal decode error or an AU that cannot fit an input slot.
    bool send(const std::uint8_t *annexb_au, std::size_t n);

    // Pulls one decoded frame: 1 = frame written to *out (planes borrow
    // decoder memory), 0 = need more input (the pipeline is shallow — with
    // the verified constants expect roughly the input-queue depth, 4 AUs,
    // plus the 4-frame hold-back window, before the first picture appears),
    // -1 = fatal (or not open).
    int receive(VdecFrame *out);

    // Seek: drops everything buffered, renews the decoder on its own memory
    // (a mid-stream Reset leaves some streams unable to restart — EVO #57)
    // and re-arms the random-access state. The caller must resume at a
    // keyframe AU carrying its parameter sets (to_annexb).
    void flush();

    // Full teardown: DeleteDecoder, then the memory in EVO's verified order,
    // then the compute queue. Idempotent; the destructor calls this.
    void close();

    // True between a successful open() and the next close()/fatal error.
    bool ok() const
    {
        return decoder_ != nullptr && !fatal_;
    }

  private:
    struct PendingFrame
    {
        const std::uint8_t *data = nullptr;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t y_pitch = 0;
        std::uint32_t c_pitch = 0;
        bool used = false;
    };

    // Full bring-up at the given coded size: compute-memory query ->
    // compute-queue allocation -> decoder-memory query -> direct maps ->
    // CreateDecoder -> Reset. EVO's slot_bringup, verbatim sequences.
    int bringup(std::uint32_t w, std::uint32_t h);
    // EVO's slot_teardown, verbatim order.
    void teardown();
    // One AU through sceVideodec2Decode (EVO's decode_one minus the
    // ffmpeg/Dolby/VP9 seams). `present` false = a parameter-set preamble
    // AU: its output is never harvested. False only on a fatal error.
    bool submit(const std::uint8_t *au, std::size_t n, bool present);
    // Buffered pictures -> sceVideodec2Flush until empty (EVO's
    // drain_decoder, guard 64).
    void drain();
    // One output picture -> the hold-back ring (EVO's ro_harvest NV12
    // borrow path; dropped when the ring is full, as EVO drops them).
    void harvest(const SceVideodec2OutputInfo *out);
    // Parses extradata into the Annex-B preamble injected before the first
    // AU (and after every flush). Empty when there is nothing to inject.
    void build_preamble(const std::vector<std::uint8_t> &extradata);
    // Per-stream session state (EVO's open/flush re-arm).
    void reset_session();

    // --- hardware handles and memory (EVO's dec_slot fields) -------------
    void *compute_queue_ = nullptr;
    void *decoder_ = nullptr;
    void *compute_mem_ = nullptr;
    std::int64_t compute_start_ = -1;
    std::size_t compute_size_ = 0;
    void *cpu_mem_ = nullptr; // the flex map (mem.cpu)
    std::size_t cpu_map_ = 0;
    void *gpu_mem_ = nullptr;
    std::int64_t gpu_start_ = -1;
    std::size_t gpu_size_ = 0;
    void *cpu_gpu_mem_ = nullptr;
    std::int64_t cpu_gpu_start_ = -1;
    std::size_t cpu_gpu_size_ = 0;
    void *input_mem_ = nullptr;
    std::int64_t input_start_ = -1;
    std::size_t input_pool_ = 0;
    void *frame_mem_ = nullptr;
    std::int64_t frame_start_ = -1;
    std::size_t frame_pool_ = 0;
    std::size_t frame_size_ = 0;
    // What the decoder was created with, so a flush can renew it on the
    // same memory (EVO's slot_renew_decoder).
    SceVideodec2DecoderConfigInfo cfg_{};
    SceVideodec2DecoderMemoryInfo mem_{};
    bool have_cfg_ = false;

    // --- per-stream session state ----------------------------------------
    VdecCodec codec_ = VdecCodec::kH264;
    bool hevc_ = false;
    bool fatal_ = false;
    bool flushing_ = false;
    // HEVC open-GOP state (EVO): drop RASL leading pictures after a random
    // access, and hold pictures after a refused keyframe until the next IRAP.
    bool drop_leading_ = false;
    bool need_irap_ = false;
    int post_flush_errs_ = 0;
    int since_flush_out_ = 0;
    // Rotates both the input-AU ring and the frame pool (EVO's au_ring).
    std::uint64_t ring_ = 0;
    // The hold-back / output ring (EVO's RO_SLOTS).
    PendingFrame ro_[5];
    int ro_count_ = 0;
    std::vector<std::uint8_t> preamble_;
};

} // namespace alquran::media