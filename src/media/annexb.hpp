// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// The Annex-B rewrite for the Showcase backdrop video (owner 2026-12-17:
// "yes of course, thats the whole of this feature"). sceVideodec2 wants
// start-code access units with the parameter sets in band; MP4 samples carry
// length-prefixed NALs and park SPS/PPS/VPS in the avcC/hvcC box instead.
// This module is the bridge, and it is pure: no PS5 headers, no network, so
// the host tests can drive it with synthetic bitstreams.
//
// The avcC/hvcC parsers follow ISO 14496-15 (avcC) and the HEVC config box;
// the rewrite mirrors what EVO Player's hardware-verified path does with
// ffmpeg's mp4toannexb bitstream filters plus its RPU/duplicate-strip pass
// (evo_vdec_native.c, hevc_copy_base_layer).

#pragma once

#include "media/mp4_stream.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace alquran::media
{

// What one track's extradata says about its NAL framing.
struct BitstreamConfig
{
    bool hevc = false;
    std::uint8_t nal_length_size = 4; // bytes per length prefix (1..4)
    // Raw NAL bytes (no start code), in box order: SPS/PPS for AVC,
    // VPS/SPS/PPS for HEVC. Empty when the file carried no config box.
    std::vector<std::vector<std::uint8_t>> param_sets;
};

// Parses the payload of an avcC box (H.264) or hvcC box (HEVC). False on a
// malformed box; a box that parses always yields nal_length_size 1..4.
bool parse_avcc(const std::uint8_t *data, std::size_t n, BitstreamConfig *out);
bool parse_hvcc(const std::uint8_t *data, std::size_t n, BitstreamConfig *out);
bool parse_codec_config(VideoCodec codec, const std::uint8_t *data, std::size_t n,
                        BitstreamConfig *out);

// Rewrites one length-prefixed sample into one Annex-B access unit:
//   - every NAL gets a 4-byte start code,
//   - the config's parameter sets are injected in front of the AU (the
//     hardware decoder restarts cleanly on a loop or a mid-stream reset only
//     when every AU carries them),
//   - in-band parameter sets are dropped when the config supplied its own
//     (they would otherwise reach the decoder twice),
//   - HEVC NAL types 48..63 are dropped (Dolby Vision RPU / enhancement
//     layers the PS5 VCN does not want; same rule as EVO's base-layer copy).
// Returns the bytes written, or 0 when the sample is truncated, a NAL length
// runs past the end, or dst cannot hold the result.
std::size_t to_annexb(const std::uint8_t *sample, std::size_t n, const BitstreamConfig &cfg,
                      std::uint8_t *dst, std::size_t dst_cap);

// The first VCL NAL type of an Annex-B access unit, or -1 when the AU holds
// none. H.264: 1..5 are VCL (5 = IDR). HEVC: 0..31 are VCL (16..23 IRAP).
// Used to gate pictures on a keyframe after a refused reset (EVO's need_irap).
int annexb_first_vcl_type(const std::uint8_t *au, std::size_t n, bool hevc);

// The HEVC general_profile_idc of the first SPS in a parsed config box, or
// -1 when the config is not HEVC or carries no SPS. Fixed bit layout per
// ISO/IEC 14496-15: after the 2-byte NAL header, nal[2] packs vps_id(4) /
// max_sub_layers_minus1(3) / nesting(1), and nal[3] opens profile_tier_level
// with profile_space(2) / tier(1) / profile_idc(5) — the low five bits of
// nal[3]; no Exp-Golomb field precedes it. The backdrop's hardware path
// decodes 8-bit 4:2:0 Main only (profile 1): Main10 (2) and above must be
// skipped before a single sample reaches the decoder — the owner's hardware
// pass (2026-12-18) showed the 10-bit catalog clips decoding to shapes or
// dying on send, which was the frozen loading bar and the "just shapes".
int hevc_profile_idc(const BitstreamConfig &cfg);

} // namespace alquran::media