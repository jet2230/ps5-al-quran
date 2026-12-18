// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/mp4_stream.hpp"

#include <cstring>

namespace alquran::media
{
namespace
{

std::uint32_t be32(const unsigned char *p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

std::uint64_t be64(const unsigned char *p)
{
    return (static_cast<std::uint64_t>(be32(p)) << 32) | static_cast<std::uint64_t>(be32(p + 4));
}

bool fourcc_eq(const char *a, const char *b)
{
    return std::memcmp(a, b, 4) == 0;
}

// The visual sample entry keeps the pixel geometry at payload + 24/+26.
constexpr std::size_t kVisualWidthOffset = 24;
constexpr std::size_t kVisualHeightOffset = 26;

// A runaway stts must not expand into a million-entry vector on a bad file.
constexpr std::size_t kMaxExpandedSamples = 4u * 1000u * 1000u;

} // namespace

bool Mp4Stream::read_header(BoxHeader &out, std::uint64_t pos)
{
    unsigned char head[8];
    if (!reader_->read(pos, head, 8))
        return false;
    const std::uint32_t size32 = be32(head);
    out.offset = pos;
    out.payload = pos + 8;
    std::memcpy(out.type, head + 4, 4);
    out.type[4] = 0;
    if (size32 == 1)
    {
        unsigned char big[8];
        if (!reader_->read(pos + 8, big, 8))
            return false;
        out.size = be64(big);
        out.payload = pos + 16;
    }
    else if (size32 == 0)
    {
        // A zero size runs to the end of the file.
        out.size = reader_->size() - pos;
    }
    else
    {
        out.size = size32;
    }
    return out.size >= 8 && out.offset + out.size <= reader_->size();
}

bool Mp4Stream::open(ByteReader &reader)
{
    reader_ = &reader;
    info_ = Mp4Info{};
    std::uint64_t pos = 0;
    const std::uint64_t end = reader.size();
    while (pos + 8 <= end)
    {
        BoxHeader box{};
        if (!read_header(box, pos))
        {
            return false;
        }
        if (fourcc_eq(box.type, "moov"))
        {
            // A moov without a usable video track simply does not set ok;
            // the scan carries on either way so a later mdat is still found
            // (the head-moov files park their media after the index).
            if (parse_moov(box))
                info_.ok = true;
        }
        else if (fourcc_eq(box.type, "mdat"))
        {
            info_.mdat_offset = box.payload;
            info_.mdat_size = box.size - 8;
        }
        pos += box.size;
    }
    return info_.ok;
}

bool Mp4Stream::parse_moov(const BoxHeader &box)
{
    std::uint64_t pos = box.payload;
    const std::uint64_t end = box.payload + box.size - 8;
    while (pos + 8 <= end)
    {
        BoxHeader child{};
        if (!read_header(child, pos))
        {
            return false;
        }
        if (fourcc_eq(child.type, "trak"))
        {
            VideoTrack track{};
            if (parse_trak(child, track) && track.codec != VideoCodec::kNone)
            {
                info_.video.push_back(std::move(track));
                return true;
            }
        }
        pos += child.size;
    }
    return false;
}

bool Mp4Stream::parse_trak(const BoxHeader &box, VideoTrack &track)
{
    std::uint64_t pos = box.payload;
    const std::uint64_t end = box.payload + box.size - 8;
    while (pos + 8 <= end)
    {
        BoxHeader child{};
        if (!read_header(child, pos))
            return false;
        if (fourcc_eq(child.type, "mdia"))
        {
            if (!parse_mdia(child, track))
            {
                return false;
            }
        }
        pos += child.size;
    }
    return true;
}

bool Mp4Stream::parse_mdia(const BoxHeader &box, VideoTrack &track)
{
    bool video_handler = false;
    std::uint64_t pos = box.payload;
    const std::uint64_t end = box.payload + box.size - 8;
    while (pos + 8 <= end)
    {
        BoxHeader child{};
        if (!read_header(child, pos))
        {
            return false;
        }
        if (fourcc_eq(child.type, "hdlr"))
        {
            unsigned char type[4];
            // hdlr: version+flags(4), pre_defined(4), handler_type(4).
            if (!reader_->read(child.payload + 8, type, 4))
                return false;
            video_handler = std::memcmp(type, "vide", 4) == 0;
        }
        else if (fourcc_eq(child.type, "mdhd"))
        {
            unsigned char head[20];
            if (!reader_->read(child.payload, head, 20))
                return false;
            if (head[0] == 1)
            {
                unsigned char wide[32];
                if (!reader_->read(child.payload, wide, 32))
                    return false;
                track.timescale = be32(wide + 20);
                track.duration_ticks = be64(wide + 24);
            }
            else
            {
                track.timescale = be32(head + 12);
                track.duration_ticks = be32(head + 16);
            }
        }
        else if (fourcc_eq(child.type, "minf"))
        {
            std::uint64_t minf_pos = child.payload;
            const std::uint64_t minf_end = child.payload + child.size - 8;
            while (minf_pos + 8 <= minf_end)
            {
                BoxHeader sub{};
                if (!read_header(sub, minf_pos))
                    return false;
                if (fourcc_eq(sub.type, "stbl") && video_handler)
                {
                    if (!parse_stbl(sub, track))
                        return false;
                }
                minf_pos += sub.size;
            }
        }
        pos += child.size;
    }
    return video_handler;
}

bool Mp4Stream::parse_stbl(const BoxHeader &box, VideoTrack &track)
{
    std::vector<std::uint32_t> sizes;
    std::vector<std::uint32_t> stsc_first;
    std::vector<std::uint32_t> stsc_per;
    std::vector<std::uint64_t> chunk_offsets;
    std::uint64_t pos = box.payload;
    const std::uint64_t end = box.payload + box.size - 8;
    while (pos + 8 <= end)
    {
        BoxHeader child{};
        if (!read_header(child, pos))
            return false;
        if (fourcc_eq(child.type, "stsd"))
        {
            if (!parse_stsd(child, track))
                return false;
        }
        else if (fourcc_eq(child.type, "stts"))
        {
            if (!parse_stts(child, track))
                return false;
        }
        else if (fourcc_eq(child.type, "stsz"))
        {
            unsigned char head[12];
            if (!reader_->read(child.payload, head, 12))
                return false;
            const std::uint32_t fixed = be32(head + 4);
            const std::uint32_t count = be32(head + 8);
            sizes.resize(count);
            if (fixed != 0)
            {
                for (std::uint32_t i = 0; i < count; ++i)
                    sizes[i] = fixed;
            }
            else
            {
                for (std::uint32_t i = 0; i < count; ++i)
                {
                    unsigned char raw[4];
                    if (!reader_->read(child.payload + 12 + i * 4, raw, 4))
                        return false;
                    sizes[i] = be32(raw);
                }
            }
        }
        else if (fourcc_eq(child.type, "stsc"))
        {
            unsigned char head[8];
            if (!reader_->read(child.payload, head, 8))
                return false;
            const std::uint32_t entries = be32(head + 4);
            stsc_first.resize(entries);
            stsc_per.resize(entries);
            for (std::uint32_t i = 0; i < entries; ++i)
            {
                unsigned char raw[12];
                if (!reader_->read(child.payload + 8 + i * 12, raw, 12))
                    return false;
                stsc_first[i] = be32(raw);
                stsc_per[i] = be32(raw + 4);
            }
        }
        else if (fourcc_eq(child.type, "stco") || fourcc_eq(child.type, "co64"))
        {
            const bool wide = fourcc_eq(child.type, "co64");
            unsigned char head[8];
            if (!reader_->read(child.payload, head, 8))
                return false;
            const std::uint32_t count = be32(head + 4);
            chunk_offsets.resize(count);
            for (std::uint32_t i = 0; i < count; ++i)
            {
                unsigned char raw[8];
                if (!reader_->read(child.payload + 8 + i * (wide ? 8 : 4), raw, wide ? 8 : 4))
                    return false;
                chunk_offsets[i] = wide ? be64(raw) : be32(raw);
            }
        }
        pos += child.size;
    }
    if (track.codec == VideoCodec::kNone || sizes.empty() || chunk_offsets.empty())
        return false;
    if (track.samples.empty() || track.samples.size() != sizes.size())
        return false;
    // Walk the chunks, handing out offsets and sizes in sample order.
    std::size_t sample_i = 0;
    std::uint64_t running = 0;
    for (std::size_t chunk = 0; chunk < chunk_offsets.size() && sample_i < sizes.size(); ++chunk)
    {
        // Each chunk offset is absolute: the within-chunk running sum restarts.
        running = 0;
        std::uint32_t per_chunk = 1;
        for (std::size_t e = 0; e < stsc_first.size(); ++e)
            if (stsc_first[e] <= chunk + 1)
                per_chunk = stsc_per[e];
        for (std::uint32_t k = 0; k < per_chunk && sample_i < sizes.size(); ++k)
        {
            track.samples[sample_i].offset = chunk_offsets[chunk] + running;
            track.samples[sample_i].size = sizes[sample_i];
            running += sizes[sample_i];
            ++sample_i;
        }
    }
    return sample_i == sizes.size();
}

bool Mp4Stream::parse_stsd(const BoxHeader &box, VideoTrack &track)
{
    unsigned char head[8];
    if (!reader_->read(box.payload, head, 8))
        return false;
    const std::uint32_t entries = be32(head + 4);
    if (entries == 0)
        return false;
    BoxHeader entry{};
    if (!read_header(entry, box.payload + 8))
        return false;
    const char *codec = entry.type;
    bool wants_config = false;
    if (fourcc_eq(codec, "avc1") || fourcc_eq(codec, "avc3"))
    {
        track.codec = VideoCodec::kH264;
        wants_config = true;
    }
    else if (fourcc_eq(codec, "hvc1") || fourcc_eq(codec, "hev1"))
    {
        track.codec = VideoCodec::kHevc;
        wants_config = true;
    }
    else if (fourcc_eq(codec, "vp08") || fourcc_eq(codec, "vp09"))
    {
        track.codec = VideoCodec::kVp9;
    }
    else
    {
        track.codec = VideoCodec::kNone;
        return true;
    }
    unsigned char geom[2];
    if (!reader_->read(entry.payload + kVisualWidthOffset, geom, 2))
        return false;
    track.width = static_cast<std::uint32_t>(geom[0] << 8 | geom[1]);
    if (!reader_->read(entry.payload + kVisualHeightOffset, geom, 2))
        return false;
    track.height = static_cast<std::uint32_t>(geom[0] << 8 | geom[1]);
    if (wants_config)
    {
        // The visual sample entry's fixed header is 78 bytes; the config box
        // (avcC/hvcC) and any siblings ride behind it. The rewrite needs the
        // parameter sets, so keep the first config box's payload verbatim.
        constexpr std::uint64_t kVisualHeader = 78;
        std::uint64_t pos = entry.payload + kVisualHeader;
        const std::uint64_t end = entry.payload + entry.size - 8;
        while (pos + 8 <= end)
        {
            BoxHeader child{};
            if (!read_header(child, pos))
                break;
            if ((fourcc_eq(child.type, "avcC") || fourcc_eq(child.type, "hvcC")) &&
                track.extradata.empty())
            {
                track.extradata.resize(child.size - 8);
                if (!reader_->read(child.payload, track.extradata.data(), track.extradata.size()))
                    track.extradata.clear();
            }
            pos += child.size;
        }
    }
    return true;
}

bool Mp4Stream::parse_stts(const BoxHeader &box, VideoTrack &track)
{
    unsigned char head[8];
    if (!reader_->read(box.payload, head, 8))
        return false;
    const std::uint32_t entries = be32(head + 4);
    for (std::uint32_t i = 0; i < entries; ++i)
    {
        unsigned char raw[8];
        if (!reader_->read(box.payload + 8 + i * 8, raw, 8))
            return false;
        const std::uint32_t count = be32(raw);
        const std::uint32_t delta = be32(raw + 4);
        for (std::uint32_t k = 0; k < count; ++k)
        {
            if (track.samples.size() >= kMaxExpandedSamples)
                return true;
            SampleRef s{};
            s.duration = delta;
            track.samples.push_back(s);
        }
    }
    return true;
}

bool Mp4Stream::read_sample(std::size_t track_i, std::size_t sample_i, void *dst, std::size_t n)
{
    if (track_i >= info_.video.size())
        return false;
    const VideoTrack &track = info_.video[track_i];
    if (sample_i >= track.samples.size())
        return false;
    const SampleRef &s = track.samples[sample_i];
    if (n > s.size)
        return false;
    return reader_->read(s.offset, dst, n);
}

} // namespace alquran::media