// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/annexb.hpp"

#include <cstring>

namespace alquran::media
{
namespace
{

std::uint32_t be16(const std::uint8_t *p)
{
    return (static_cast<std::uint32_t>(p[0]) << 8) | static_cast<std::uint32_t>(p[1]);
}

std::uint32_t be_length(const std::uint8_t *p, std::uint8_t len_size)
{
    std::uint32_t v = 0;
    for (std::uint8_t i = 0; i < len_size; ++i)
        v = (v << 8) | p[i];
    return v;
}

// Capacity tracking uses an explicit `used` counter: subtracting two pointers
// where either may be null is undefined behaviour, and the static analyzer
// flags it correctly. `*cursor == nullptr` stays the out-of-room signal.
void write_start_code(std::uint8_t **cursor, std::size_t dst_cap, std::size_t &used)
{
    static constexpr std::uint8_t kCode[4] = {0, 0, 0, 1};
    if (used + 4 > dst_cap)
    {
        *cursor = nullptr;
        return;
    }
    std::memcpy(*cursor, kCode, 4);
    *cursor += 4;
    used += 4;
}

void write_nal(std::uint8_t **cursor, std::size_t dst_cap, const std::uint8_t *nal,
               std::size_t nal_len, std::size_t &used)
{
    write_start_code(cursor, dst_cap, used);
    if (*cursor == nullptr)
        return;
    if (used + nal_len > dst_cap)
    {
        *cursor = nullptr;
        return;
    }
    std::memcpy(*cursor, nal, nal_len);
    *cursor += nal_len;
    used += nal_len;
}

// HEVC NAL type of the first byte of a NAL payload (ITU-T H.265 Table 7-1).
int hevc_nal_type(std::uint8_t first)
{
    return static_cast<int>(first >> 1) & 0x3f;
}

} // namespace

bool parse_avcc(const std::uint8_t *data, std::size_t n, BitstreamConfig *out)
{
    // avcC: version(1) profile(1) compat(1) level(1), then
    // 0xFC|lengthSizeMinusOne, 0xE0|numSPS, SPS[], numPPS, PPS[].
    if (n < 7 || data[0] != 1)
        return false;
    out->hevc = false;
    out->nal_length_size = static_cast<std::uint8_t>((data[4] & 0x03) + 1);
    out->param_sets.clear();
    std::size_t pos = 5;
    const std::size_t num_sps = data[pos++] & 0x1f;
    for (std::size_t i = 0; i < num_sps; ++i)
    {
        if (pos + 2 > n)
            return false;
        const std::size_t len = be16(data + pos);
        pos += 2;
        if (len == 0 || pos + len > n)
            return false;
        out->param_sets.emplace_back(data + pos, data + pos + len);
        pos += len;
    }
    if (pos + 1 > n)
        return false;
    const std::size_t num_pps = data[pos++];
    for (std::size_t i = 0; i < num_pps; ++i)
    {
        if (pos + 2 > n)
            return false;
        const std::size_t len = be16(data + pos);
        pos += 2;
        if (len == 0 || pos + len > n)
            return false;
        out->param_sets.emplace_back(data + pos, data + pos + len);
        pos += len;
    }
    return !out->param_sets.empty();
}

bool parse_hvcc(const std::uint8_t *data, std::size_t n, BitstreamConfig *out)
{
    // hvcC fixed header (payload-relative, ISO/IEC 14496-15 8.3.3.1):
    // version at 0, level_idc at 12, byte 21 packs constantFrameRate(2) /
    // numTemporalLayers(3) / temporalIdNested(1) / lengthSizeMinusOne(2) —
    // the NAL length lives in the LOW two bits of byte 21 — numOfArrays at
    // byte 22, then one section per parameter-set type from byte 23. Only the
    // framing facts and the raw NAL bytes matter here; the profile/level
    // fields stay unparsed.
    if (n < 23 || data[0] != 1)
        return false;
    out->hevc = true;
    out->nal_length_size = static_cast<std::uint8_t>((data[21] & 0x03) + 1);
    out->param_sets.clear();
    std::size_t pos = 22; // numOfArrays sits at byte 22; arrays start at 23
    const std::size_t num_arrays = data[pos++];
    for (std::size_t a = 0; a < num_arrays; ++a)
    {
        if (pos + 3 > n)
            return false;
        // array_completeness(1) reserved(1) nal_unit_type(6), numNalus(16)
        pos += 1; // completeness + type byte(s): type sits in the low 6 bits
        const std::size_t num_nalus = be16(data + pos);
        pos += 2;
        for (std::size_t i = 0; i < num_nalus; ++i)
        {
            if (pos + 2 > n)
                return false;
            const std::size_t len = be16(data + pos);
            pos += 2;
            if (len == 0 || pos + len > n)
                return false;
            out->param_sets.emplace_back(data + pos, data + pos + len);
            pos += len;
        }
    }
    return !out->param_sets.empty();
}

bool parse_codec_config(VideoCodec codec, const std::uint8_t *data, std::size_t n,
                        BitstreamConfig *out)
{
    if (codec == VideoCodec::kH264)
        return parse_avcc(data, n, out);
    if (codec == VideoCodec::kHevc)
        return parse_hvcc(data, n, out);
    return false;
}

int hevc_profile_idc(const BitstreamConfig &cfg)
{
    if (!cfg.hevc)
        return -1;
    for (const std::vector<std::uint8_t> &nal : cfg.param_sets)
    {
        if (nal.size() < 4)
            continue;
        if (((nal[0] >> 1) & 0x3F) != 33) // SPS
            continue;
        return static_cast<int>(nal[3] & 0x1F);
    }
    return -1;
}

std::size_t to_annexb(const std::uint8_t *sample, std::size_t n, const BitstreamConfig &cfg,
                      std::uint8_t *dst, std::size_t dst_cap)
{
    // Worst case: every NAL grows by 4 start-code bytes, plus the injected
    // parameter sets. Measure first, then write; a short buffer is a no-op.
    std::size_t need = 0;
    for (const auto &ps : cfg.param_sets)
        need += 4 + ps.size();
    std::size_t pos = 0;
    while (pos < n)
    {
        if (pos + cfg.nal_length_size > n)
            return 0;
        const std::uint32_t len = be_length(sample + pos, cfg.nal_length_size);
        if (len == 0 || pos + cfg.nal_length_size + len > n)
            return 0;
        const std::uint8_t *nal = sample + pos + cfg.nal_length_size;
        bool skip = false;
        if (cfg.hevc)
        {
            const int type = hevc_nal_type(nal[0]);
            // 48..63: Dolby Vision RPU / enhancement layers (EVO's rule).
            // 32..34: VPS/SPS/PPS — dropped because the config's copies are
            // injected in front of the AU instead.
            skip = type >= 48 || (!cfg.param_sets.empty() && type >= 32 && type <= 34);
        }
        else
        {
            const int type = static_cast<int>(nal[0] & 0x1f);
            // 7/8: SPS/PPS, same reasoning as the HEVC parameter sets.
            skip = !cfg.param_sets.empty() && (type == 7 || type == 8);
        }
        need += skip ? 0 : 4 + len;
        pos += cfg.nal_length_size + len;
    }
    if (need > dst_cap)
        return 0;

    std::uint8_t *cursor = dst;
    std::size_t used = 0;
    for (const auto &ps : cfg.param_sets)
        write_nal(&cursor, dst_cap, ps.data(), ps.size(), used);
    pos = 0;
    while (cursor != nullptr && pos < n)
    {
        const std::uint32_t len = be_length(sample + pos, cfg.nal_length_size);
        const std::uint8_t *nal = sample + pos + cfg.nal_length_size;
        bool skip = false;
        if (cfg.hevc)
        {
            const int type = hevc_nal_type(nal[0]);
            skip = type >= 48 || (!cfg.param_sets.empty() && type >= 32 && type <= 34);
        }
        else
        {
            const int type = static_cast<int>(nal[0] & 0x1f);
            skip = !cfg.param_sets.empty() && (type == 7 || type == 8);
        }
        if (!skip)
            write_nal(&cursor, dst_cap, nal, len, used);
        pos += cfg.nal_length_size + len;
    }
    if (cursor == nullptr)
        return 0;
    return used;
}

int annexb_first_vcl_type(const std::uint8_t *au, std::size_t n, bool hevc)
{
    for (std::size_t i = 0; i + 3 <= n; ++i)
    {
        if (au[i] != 0 || au[i + 1] != 0 || au[i + 2] != 1)
            continue;
        const std::size_t payload = i + 3;
        if (payload >= n)
            break;
        if (hevc)
        {
            const int type = hevc_nal_type(au[payload]);
            if (type <= 31)
                return type; // a VCL NAL, not VPS/SPS/PPS/AUD/SEI
        }
        else
        {
            const int type = static_cast<int>(au[payload] & 0x1f);
            if (type >= 1 && type <= 5)
                return type;
        }
        i = payload;
    }
    return -1;
}

} // namespace alquran::media