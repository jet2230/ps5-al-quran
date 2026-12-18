// Derived from EVO Player (projects/evoplayer/media) - Copyright (C) 2026 Sain Saji
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// The sceVideodec2 decode core, ported from EVO Player's hardware-verified
// backend (media/src/evo_vdec_native.c). The bring-up, ring geometry, decode
// loop, drain and teardown sequences below are that file's, stage for stage —
// proven on console 2026-09-03 (1920x1088 NV12 H.264, every call 0) and again
// through 2026-10-01 on 4K HEVC — because the VCN service rejects guesses:
// a wrong size field, prot or level does not degrade, it faults.
//
// What was left behind on purpose (see vdec_native.hpp): the ffmpeg
// bitstream-filter seam (annexb.hpp does the rewrite), Dolby Vision, VP9,
// the stats ring, the resident-slot pool and the nwd watchdog. The error
// philosophy carries over: a sceVideodec2 call that RETURNS an error ends the
// session (receive() then reports -1); a call that never returns wedges the
// calling thread, which the backdrop worker must treat the way EVO's playback
// controller treats a hung decode thread.

#include "media/vdec_native.hpp"

#include "media/annexb.hpp"

#include <cstring>

namespace alquran::media
{
namespace
{

// --- externs (libkernel, linked through the SDK stub directory; the same
// declarations demo_renderer.cpp uses) --------------------------------------
extern "C"
{
    std::size_t sceKernelGetDirectMemorySize();
    int sceKernelAllocateDirectMemory(std::int64_t search_start, std::int64_t search_end,
                                      std::size_t length, std::size_t alignment, int memory_type,
                                      std::int64_t *physical_address);
    int sceKernelMapDirectMemory(void **address, std::size_t length, int protection, int flags,
                                 std::int64_t physical_address, std::size_t alignment);
    int sceKernelReleaseDirectMemory(std::int64_t physical_address, std::size_t length);
    int sceKernelMunmap(void *address, std::size_t length);
    int sceKernelMapNamedFlexibleMemory(void **address, std::size_t length, int protect, int flags,
                                        const char *name);
    int sceKernelReleaseFlexibleMemory(void *address, std::size_t length);
    // libSceSysmodule (not libkernel): the sysmodule loader the videodec2
    // bring-up needs. The build wraps it (--wrap=sceSysmoduleLoadModule);
    // runtime_shims.c forwards the call to the real loader.
    int sceSysmoduleLoadModule(std::uint16_t id);
}

// --- hardware-verified geometry (EVO's evo_vdec_native.c constants) --------

// One input-AU slot. EVO cut this from 16 MiB to 8 MiB and measured ~50x the
// largest 4K IDR actually observed (~165 KB); four slots per decoder.
constexpr std::size_t kInputSlotBytes = 0x800000u;
// The input-AU ring: DECODE_INPUT_QUEUE_DEPTH worth of slots, matching the
// decoder's own input queue.
constexpr unsigned kPipelineBufferCount = 4;
// The output/detile frame pool. Targets handed to Decode and consumed
// immediately; 8 keeps three spare slots beyond the deepest consumer (the
// input queue + the hold-back window).
constexpr unsigned kFramePoolSlots = 8;
// Frames held back before the first one is handed out (EVO's
// EVO_VDEC_REORDER_DEPTH; the ring is depth + 1).
constexpr int kReorderDepth = 4;
constexpr int kRoSlots = kReorderDepth + 1;
// pipeline_depth for CreateDecoder: SharpProspero's production value for the
// proven codecs (the 10-bit slots' shallow 1 do not apply here).
constexpr std::uint32_t kPipelineDepth = 4;
// max_dpb_frames = -1: the decoder self-sizes its DPB (SharpProspero's
// production config, hardware-verified).
constexpr std::int32_t kAutoDpbFrames = -1;
// Decode errors tolerated between a flush and the first picture out of it —
// roughly one open-GOP leading run, bounded so a stream that cannot be
// decoded at all still ends (EVO's POST_FLUSH_ERR_TOLERANCE).
constexpr int kPostFlushErrTolerance = 32;
// The resident ceiling both codecs share (EVO_VDEC_NATIVE_MAX_W/H): 4K was
// measured up on hardware 2026-09-11 with nothing failing.
constexpr std::uint32_t kMaxWidth = 3840;
constexpr std::uint32_t kMaxHeight = 2176;

// Per-codec CreateDecoder fields (EVO's g_codec, AVC and HEVC rows). The
// max_level scale is per-codec: AVC = level x10 (51 = 5.1); HEVC =
// general_level_idc-style x30 (123 = 1080p, 153 = 4K), as ProsperoLight
// passes them.
struct CodecMode
{
    std::uint32_t codec_type;
    std::uint32_t profile;
    std::int32_t level_1080;
    std::int32_t level_4k;
};

constexpr CodecMode kCodecModes[] = {
    {SCE_VIDEODEC2_CODEC_AVC, 100, 51, 52},  // H.264 High
    {SCE_VIDEODEC2_CODEC_HEVC, 1, 123, 153}, // HEVC Main
};

std::size_t align16k(std::size_t v)
{
    return (v + 0x3fffu) & ~static_cast<std::size_t>(0x3fffu);
}

int roundup16(int v)
{
    return (v + 15) & ~15;
}

// EVO's alloc_direct: direct type 12, 0x4000 alignment, then map. Every
// region in the verified bring-up maps with prot 0x33 (CPU r/w + GPU all) —
// including the frame pool, despite the ABI header's 0x32 crib note; 0x33 is
// what ran on hardware.
int alloc_direct(std::size_t size, int prot, std::int64_t limit, std::int64_t *start, void **addr)
{
    int rc = sceKernelAllocateDirectMemory(0, limit, size, 0x4000, 12, start);
    if (rc == 0)
        rc = sceKernelMapDirectMemory(addr, size, prot, 0, *start, 0x4000);
    return rc;
}

void free_direct(void *addr, std::int64_t start, std::size_t size)
{
    if (addr)
        sceKernelMunmap(addr, size);
    if (start >= 0)
        sceKernelReleaseDirectMemory(start, size);
}

// HEVC NAL types EVO's random-access logic keys on (ITU-T H.265 Table 7-1,
// as catalogued in evo_vdec_native.c): 0..5 trailing pictures (past these, no
// RASL until the next IRAP), 8..9 RASL leading (references precede the IRAP:
// undecodable after a random access), 16..23 IRAP.
constexpr int kHevcTrailingHi = 5;
constexpr int kHevcRaslN = 8;
constexpr int kHevcRaslR = 9;
constexpr int kHevcIrapLo = 16;
constexpr int kHevcIrapHi = 23;

} // namespace

bool VdecNative::open(VdecCodec codec, std::uint32_t w, std::uint32_t h,
                      const std::vector<std::uint8_t> &extradata)
{
    // A stale session must never block a fresh open (EVO refuses a second
    // opener of a claimed slot; the backdrop worker owns this object, so a
    // second open is an intentional reset).
    close();
    codec_ = codec;
    hevc_ = codec == VdecCodec::kHevc;

    // Size for the CODED picture, not the display size (EVO's open): an
    // encoder may pad to its CTB size (up to 64) — a slot one CTB short
    // refuses every AU with 0x811d0302. Pad to 16, then to 64 when that
    // stays under the ceiling; refuse beyond it (no EVO-style fallback
    // exists here).
    int cw = roundup16(static_cast<int>(w));
    int ch = roundup16(static_cast<int>(h));
    if (cw < 16 || ch < 16)
        return false;
    if (static_cast<unsigned>((cw + 63) & ~63) <= kMaxWidth)
        cw = (cw + 63) & ~63;
    if (static_cast<unsigned>((ch + 63) & ~63) <= kMaxHeight)
        ch = (ch + 63) & ~63;
    if (static_cast<unsigned>(cw) > kMaxWidth || static_cast<unsigned>(ch) > kMaxHeight)
        return false;

    if (bringup(static_cast<std::uint32_t>(cw), static_cast<std::uint32_t>(ch)) != 0)
    {
        teardown();
        return false;
    }

    build_preamble(extradata);
    reset_session();
    // Defensive parameter-set injection (EVO submits its stored Annex-B
    // extradata as one AU at open and after every flush): the caller's
    // to_annexb() already puts the config's sets in band, and a repeated
    // identical set is standard-legal, but a seek that reaches the service
    // with no parameter sets faults (EVO #57, 0x811d0303), so the module
    // injects them itself as well.
    if (!preamble_.empty())
        submit(preamble_.data(), preamble_.size(), false);
    return !fatal_;
}

int VdecNative::bringup(std::uint32_t w, std::uint32_t h)
{
    // libSceVideodec2 is not auto-loaded from the eboot's module metadata:
    // until sysmodule 207 is up, the ten sceVideodec2 imports below are null
    // and the first call jumps to address 0 (the RIP=0 crash when the Showcase
    // screen first opened a clip). EVO loads it the same way before any decoder
    // call (evo_vdec_native_probe); the load is idempotent, the build wraps the
    // symbol and runtime_shims.c forwards it to the real loader. Gate on the
    // result so a failed load ends the session instead of faulting.
    static const int module_rc = sceSysmoduleLoadModule(SCE_SYSMODULE_VIDEODEC2);
    if (module_rc != 0)
        return module_rc;

    const std::int64_t dm = static_cast<std::int64_t>(sceKernelGetDirectMemorySize());
    const CodecMode &mode = kCodecModes[hevc_ ? 1 : 0];

    // Compute-memory query -> 16K-aligned direct map -> compute queue.
    // EVO's slot_bringup, first half.
    SceVideodec2ComputeMemoryInfo cm{};
    SceVideodec2ComputeConfigInfo cc{};
    cm.size = sizeof cm;
    int rc = sceVideodec2QueryComputeMemoryInfo(&cm);
    if (rc != 0)
        return rc;
    compute_size_ = align16k(static_cast<std::size_t>(cm.cpu_gpu_size));
    rc = alloc_direct(compute_size_, 0x33, dm, &compute_start_, &compute_mem_);
    if (rc != 0)
        return rc;
    cm.cpu_gpu = compute_mem_;
    cm.cpu_gpu_size = compute_size_;
    cc.size = sizeof cc;
    rc = sceVideodec2AllocateComputeQueue(&cc, &cm, &compute_queue_);
    if (rc != 0)
        return rc;
    if (!compute_queue_)
        return -1;

    // Decoder config + memory query. ProsperoLight's production fields
    // throughout: DPB auto, depth 4, affinity 0x3F, priority 700.
    SceVideodec2DecoderConfigInfo config{};
    SceVideodec2DecoderMemoryInfo mem{};
    config.size = sizeof config;
    config.resource_type = SCE_VIDEODEC2_RESOURCE_COMPUTE;
    config.codec_type = mode.codec_type;
    config.profile = mode.profile;
    config.max_level = (w > 1920 || h > 1088) ? mode.level_4k : mode.level_1080;
    // Level 5.1 caps a picture at 8,912,896 luma samples (EVO's rule): a
    // larger HEVC frame needs Level 6.1 (183 on the x30 scale) or the
    // QueryDecoderMemoryInfo refuses the config.
    if (mode.codec_type == SCE_VIDEODEC2_CODEC_HEVC &&
        static_cast<std::int64_t>(w) * static_cast<std::int64_t>(h) > 8912896)
        config.max_level = 183;
    config.max_width = static_cast<std::int32_t>(w);
    config.max_height = static_cast<std::int32_t>(h);
    config.max_dpb_frames = kAutoDpbFrames;
    config.pipeline_depth = kPipelineDepth;
    config.compute_queue =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(compute_queue_));
    config.cpu_affinity = 0x3f;
    config.cpu_priority = 700;
    config.optimize_progressive = 1;

    mem.size = sizeof mem;
    rc = sceVideodec2QueryDecoderMemoryInfo(&config, &mem);
    if (rc != 0)
        return rc;

    // The one flexible-memory allocation: the decoder's own CPU workspace.
    cpu_map_ = align16k(static_cast<std::size_t>(mem.cpu_size));
    rc = sceKernelMapNamedFlexibleMemory(&mem.cpu, cpu_map_, 0x03, 0, "AlqVdecNative");
    if (rc != 0)
        return rc;
    if (!mem.cpu)
        return -1;
    cpu_mem_ = mem.cpu;

    gpu_size_ = align16k(static_cast<std::size_t>(mem.gpu_size));
    cpu_gpu_size_ = align16k(static_cast<std::size_t>(mem.cpu_gpu_size));
    frame_size_ = align16k(static_cast<std::size_t>(mem.max_frame_size));
    input_pool_ = kInputSlotBytes * kPipelineBufferCount;
    frame_pool_ = frame_size_ * kFramePoolSlots;
    if (frame_size_ == 0)
        return -1;
    mem.gpu_size = gpu_size_;
    if (cpu_gpu_size_)
        mem.cpu_gpu_size = cpu_gpu_size_;

    rc = alloc_direct(gpu_size_, 0x33, dm, &gpu_start_, &gpu_mem_);
    if (rc != 0)
        return rc;
    mem.gpu = gpu_mem_;
    if (cpu_gpu_size_)
    {
        rc = alloc_direct(cpu_gpu_size_, 0x33, dm, &cpu_gpu_start_, &cpu_gpu_mem_);
        if (rc != 0)
            return rc;
        mem.cpu_gpu = cpu_gpu_mem_;
    }
    rc = alloc_direct(input_pool_, 0x33, dm, &input_start_, &input_mem_);
    if (rc != 0)
        return rc;
    rc = alloc_direct(frame_pool_, 0x33, dm, &frame_start_, &frame_mem_);
    if (rc != 0)
        return rc;

    rc = sceVideodec2CreateDecoder(&config, &mem, &decoder_);
    if (rc != 0)
        return rc;
    if (!decoder_)
        return -1;
    // Keep the exact config/memory pair so a flush can renew the decoder on
    // the same memory (EVO's slot_renew_decoder).
    cfg_ = config;
    mem_ = mem;
    have_cfg_ = true;
    return sceVideodec2Reset(decoder_);
}

void VdecNative::teardown()
{
    // EVO's slot_teardown order, verbatim: DeleteDecoder, then the direct
    // regions outermost-in, then the flex map, then the compute queue last.
    if (decoder_)
    {
        sceVideodec2DeleteDecoder(decoder_);
        decoder_ = nullptr;
    }
    free_direct(frame_mem_, frame_start_, frame_pool_);
    free_direct(input_mem_, input_start_, input_pool_);
    free_direct(cpu_gpu_mem_, cpu_gpu_start_, cpu_gpu_size_);
    free_direct(gpu_mem_, gpu_start_, gpu_size_);
    if (cpu_mem_)
    {
        sceKernelReleaseFlexibleMemory(cpu_mem_, cpu_map_);
        sceKernelMunmap(cpu_mem_, cpu_map_);
    }
    if (compute_queue_)
    {
        sceVideodec2ReleaseComputeQueue(compute_queue_);
        compute_queue_ = nullptr;
    }
    free_direct(compute_mem_, compute_start_, compute_size_);

    frame_mem_ = nullptr;
    frame_start_ = -1;
    frame_pool_ = 0;
    input_mem_ = nullptr;
    input_start_ = -1;
    input_pool_ = 0;
    cpu_gpu_mem_ = nullptr;
    cpu_gpu_start_ = -1;
    cpu_gpu_size_ = 0;
    gpu_mem_ = nullptr;
    gpu_start_ = -1;
    gpu_size_ = 0;
    cpu_mem_ = nullptr;
    cpu_map_ = 0;
    compute_queue_ = nullptr;
    compute_mem_ = nullptr;
    compute_start_ = -1;
    compute_size_ = 0;
    frame_size_ = 0;
    cfg_ = SceVideodec2DecoderConfigInfo{};
    mem_ = SceVideodec2DecoderMemoryInfo{};
    have_cfg_ = false;
}

void VdecNative::build_preamble(const std::vector<std::uint8_t> &extradata)
{
    preamble_.clear();
    if (extradata.empty())
        return;
    // avcC / hvcC box payload -> the app's parser; param_sets are raw NAL
    // bytes without start codes, so the preamble re-adds the 4-byte codes.
    BitstreamConfig cfg;
    const VideoCodec vc = hevc_ ? VideoCodec::kHevc : VideoCodec::kH264;
    if (!parse_codec_config(vc, extradata.data(), extradata.size(), &cfg))
        return; // nothing injectable; the caller's in-band sets carry the stream
    for (const auto &ps : cfg.param_sets)
    {
        static constexpr std::uint8_t kStartCode[4] = {0, 0, 0, 1};
        preamble_.insert(preamble_.end(), kStartCode, kStartCode + 4);
        preamble_.insert(preamble_.end(), ps.begin(), ps.end());
    }
}

void VdecNative::reset_session()
{
    for (auto &f : ro_)
        f.used = false;
    ro_count_ = 0;
    ring_ = 0;
    flushing_ = false;
    fatal_ = false;
    need_irap_ = false;
    post_flush_errs_ = 0;
    since_flush_out_ = 0;
    // Whatever comes next is a random-access point (EVO arms this at open
    // and at every flush): HEVC leading pictures reference what never was.
    drop_leading_ = true;
}

bool VdecNative::submit(const std::uint8_t *au, std::size_t n, bool present)
{
    if (!decoder_ || fatal_ || n == 0 || n > kInputSlotBytes)
    {
        if (decoder_ && !fatal_ && n > kInputSlotBytes)
            fatal_ = true; // an AU that cannot fit an input slot ends it (EVO: -1)
        return false;
    }

    // HEVC open-GOP random access (EVO's drop_undecodable_leading): RASL
    // pictures reference what sits before the IRAP and were never decoded —
    // the service reports an error on every one of them. Drop them before
    // they reach the decoder; no ring slot, no picture.
    if (hevc_ && drop_leading_)
    {
        const int type = annexb_first_vcl_type(au, n, true);
        if (type == kHevcRaslN || type == kHevcRaslR)
            return true;
        if (type >= 0 && type <= kHevcTrailingHi)
            drop_leading_ = false;
    }

    const unsigned islot = static_cast<unsigned>(ring_ % kPipelineBufferCount);
    const unsigned fslot = static_cast<unsigned>(ring_ % kFramePoolSlots);
    ring_++;

    std::uint8_t *slot_mem =
        static_cast<std::uint8_t *>(input_mem_) + static_cast<std::size_t>(islot) * kInputSlotBytes;
    std::memcpy(slot_mem, au, n);

    // After a refused keyframe, every picture up to the next one references
    // what was never decoded: green and scrambled blocks if submitted (EVO's
    // need_irap). HEVC only — H.264 streams in the catalog restart on IDR.
    int irap = false;
    if (hevc_)
    {
        const int vcl = annexb_first_vcl_type(slot_mem, n, true);
        irap = vcl >= kHevcIrapLo && vcl <= kHevcIrapHi;
        if (need_irap_ && vcl >= 0 && !irap)
            return true; // held, not submitted
    }

    SceVideodec2InputData in{};
    SceVideodec2FrameBuffer fb{};
    SceVideodec2OutputInfo out{};
    in.size = sizeof in;
    in.au = slot_mem;
    in.au_size = n;
    // The app API carries no timestamps; EVO passes the stream PTS and
    // "unknown" DTS, and its backend assumes display-order emission (the
    // output info has no PTS field), so a constant PTS cannot reorder.
    in.pts = 0;
    in.dts = ~static_cast<std::uint64_t>(0);
    in.attached = 0;
    fb.size = sizeof fb;
    fb.buffer =
        static_cast<std::uint8_t *>(frame_mem_) + static_cast<std::size_t>(fslot) * frame_size_;
    fb.buffer_size = frame_size_;
    out.size = sizeof out;

    const int rc = sceVideodec2Decode(decoder_, &in, &fb, &out);
    if (irap)
        need_irap_ = rc != 0;
    if (rc != 0)
    {
        // Errors before the first picture out of a flush are not evidence
        // the stream is broken — they are evidence we started mid-stream
        // (EVO's bounded tolerance). Past it, or after any picture: fatal.
        if (since_flush_out_ == 0 && ++post_flush_errs_ <= kPostFlushErrTolerance)
            return true;
        fatal_ = true;
        return false;
    }

    // rc == 0 with out.valid == 0 means "buffered, keep feeding" — the
    // caller sees it as receive() == 0 (need more input).
    if (out.valid && out.picture_count)
    {
        since_flush_out_++;
        if (present)
            harvest(&out);
    }
    return true;
}

void VdecNative::drain()
{
    // EVO's drain_decoder: Flush until the service has nothing left, guard
    // 64 so a misbehaving drain cannot spin, stop at the ring's edge.
    for (int guard = 0; guard < 64; guard++)
    {
        const unsigned slot = static_cast<unsigned>(ring_ % kFramePoolSlots);
        ring_++;

        SceVideodec2FrameBuffer fb{};
        SceVideodec2OutputInfo out{};
        fb.size = sizeof fb;
        fb.buffer =
            static_cast<std::uint8_t *>(frame_mem_) + static_cast<std::size_t>(slot) * frame_size_;
        fb.buffer_size = frame_size_;
        out.size = sizeof out;

        const int frc = sceVideodec2Flush(decoder_, &fb, &out);
        if (frc != 0)
            break;
        if (!(out.valid && out.picture_count))
            break;
        harvest(&out);
        if (ro_count_ >= kRoSlots - 1)
            break;
    }
}

void VdecNative::harvest(const SceVideodec2OutputInfo *out)
{
    if (!out->buffer)
        return;
    PendingFrame *s = nullptr;
    for (int i = 0; i < kRoSlots; i++)
    {
        if (!ro_[i].used)
        {
            s = &ro_[i];
            break;
        }
    }
    if (!s)
        return; // ring full: dropped, exactly as EVO's ro_harvest drops them

    // 8-bit NV12 only: the decoder laid out contiguous NV12 (Y, then the
    // interleaved UV plane) in the frame-pool slot it just wrote. Borrow the
    // pointer instead of copying — the hold-back ring is far shorter than
    // the frame-pool cycle before the slot is reused (EVO's NV12 borrow
    // path). pitch_bytes == pitch for 8-bit; the P010 doubling does not
    // occur on this module's codecs.
    const std::uint32_t cw = out->pitch_bytes ? out->pitch_bytes : out->pitch;
    s->data = static_cast<const std::uint8_t *>(out->buffer);
    s->width = out->width;
    s->height = out->height;
    s->y_pitch = cw;
    s->c_pitch = cw; // NV12: chroma row pitch == luma pitch
    s->used = true;
    ro_count_++;
}

bool VdecNative::send(const std::uint8_t *annexb_au, std::size_t n)
{
    if (!decoder_ || fatal_)
        return false;
    if (annexb_au == nullptr || n == 0)
    {
        // End of stream (EVO's send(NULL)): drain everything buffered so
        // receive() can hand out the tail with the hold-back removed.
        drain();
        flushing_ = true;
        return true;
    }
    return submit(annexb_au, n, true);
}

int VdecNative::receive(VdecFrame *out)
{
    if (out == nullptr || decoder_ == nullptr || fatal_)
        return -1;

    // The hold-back window: EVO keeps kReorderDepth pictures buffered so
    // its PTS sort can pick the right one; this module has no timestamps,
    // so pictures leave the ring oldest-first, but the verified ring depth
    // stays (it also absorbs the reorder the decoder itself does).
    const int threshold = flushing_ ? 0 : kReorderDepth;
    if (ro_count_ <= threshold)
        return 0;

    PendingFrame *best = nullptr;
    for (int i = 0; i < kRoSlots; i++)
    {
        if (ro_[i].used)
        {
            best = &ro_[i];
            break;
        }
    }
    if (!best)
        return 0;

    out->data = best->data;
    out->width = best->width;
    out->height = best->height;
    out->y_pitch = best->y_pitch;
    out->c_pitch = best->c_pitch;
    best->used = false;
    ro_count_--;
    return 1;
}

void VdecNative::flush()
{
    if (decoder_ == nullptr)
        return;

    // EVO's seek flush: everything buffered belongs to the old position.
    for (auto &f : ro_)
        f.used = false;
    ro_count_ = 0;
    ring_ = 0;
    flushing_ = false;
    fatal_ = false;
    need_irap_ = false;
    post_flush_errs_ = 0;
    since_flush_out_ = 0;
    drop_leading_ = true;

    // Renew the decoder on its own memory instead of Resetting it mid-stream
    // (EVO's slot_renew_decoder, #57): a plain Reset leaves some streams
    // unable to restart — the first IRAP after it fails (0x811d0303) and
    // nothing comes out afterwards. A decoder created afresh decodes that
    // IRAP like the first one of the file.
    if (!have_cfg_)
    {
        fatal_ = true;
        return;
    }
    sceVideodec2DeleteDecoder(decoder_);
    decoder_ = nullptr;
    SceVideodec2DecoderMemoryInfo mem = mem_;
    int rc = sceVideodec2CreateDecoder(&cfg_, &mem, &decoder_);
    if (rc == 0 && decoder_ != nullptr)
        rc = sceVideodec2Reset(decoder_);
    if (rc != 0 || decoder_ == nullptr)
    {
        decoder_ = nullptr;
        fatal_ = true;
        return;
    }
    // Re-arm the defensive parameter sets for the new position (EVO
    // re-submits its stored extradata after every flush).
    if (!preamble_.empty())
        submit(preamble_.data(), preamble_.size(), false);
}

void VdecNative::close()
{
    teardown();
    preamble_.clear();
    reset_session();
}

} // namespace alquran::media