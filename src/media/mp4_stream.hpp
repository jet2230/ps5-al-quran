// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Showcase clip demuxer: a pure MP4/MOV box walker over any byte source,
// so the title can stream a screensaver-style clip over HTTP range requests
// without downloading it first. The screensaver catalogs carry the moov box
// at the tail of the file, so the walker must not assume the index sits at
// the head — it scans the top level, parses moov wherever it lands, and then
// hands out sample offsets for sequential streaming of mdat.
//
// No PS5 headers and no network here: the app implements ByteReader over its
// HTTP stack, the host tests over a memory buffer. Hardware decode happens
// elsewhere (the ported sceVideodec2 layer); this module only turns bytes
// into (offset, size, duration) sample refs plus codec/resolution facts.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace alquran::media
{

// The byte source the demuxer reads through.
class ByteReader
{
  public:
    virtual ~ByteReader() = default;
    // Copies n bytes at pos into dst; false on a short or failed read.
    virtual bool read(std::uint64_t pos, void *dst, std::size_t n) = 0;
    virtual std::uint64_t size() const = 0;
};

enum class VideoCodec : std::uint8_t
{
    kNone,
    kH264,
    kHevc,
    kVp9
};

struct SampleRef
{
    std::uint64_t offset = 0;   // absolute position of the sample in the file
    std::uint32_t size = 0;     // bytes
    std::uint32_t duration = 0; // in the track's timescale ticks
};

struct VideoTrack
{
    VideoCodec codec = VideoCodec::kNone;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t timescale = 1;
    std::uint64_t duration_ticks = 0;
    std::vector<SampleRef> samples;
    // The raw avcC (H.264) or hvcC (HEVC) box payload from the sample entry:
    // NAL length size plus the parameter sets the Annex-B rewrite injects.
    // Empty for files that carry no config box (or VP9, which has none).
    std::vector<std::uint8_t> extradata;

    double duration_seconds() const
    {
        return timescale != 0 ? static_cast<double>(duration_ticks) / static_cast<double>(timescale)
                              : 0.0;
    }
};

struct Mp4Info
{
    bool ok = false;
    std::uint64_t mdat_offset = 0;
    std::uint64_t mdat_size = 0;
    std::vector<VideoTrack> video;
};

class Mp4Stream
{
  public:
    // Walks the file's top-level boxes and parses the first moov that carries
    // a video track. False when the file is not an MP4/MOV or the index is
    // unreadable.
    bool open(ByteReader &reader);

    const Mp4Info &info() const
    {
        return info_;
    }

    // Copies sample i of track t through the reader; false when short.
    bool read_sample(std::size_t track, std::size_t sample, void *dst, std::size_t n);

  private:
    struct BoxHeader
    {
        std::uint64_t offset = 0;  // position of the size field
        std::uint64_t payload = 0; // position of the payload
        std::uint64_t size = 0;    // full box size incl. the header
        char type[5] = {0, 0, 0, 0, 0};
    };

    bool read_header(BoxHeader &out, std::uint64_t pos);
    bool parse_moov(const BoxHeader &box);
    bool parse_trak(const BoxHeader &box, VideoTrack &track);
    bool parse_mdia(const BoxHeader &box, VideoTrack &track);
    bool parse_stbl(const BoxHeader &box, VideoTrack &track);
    bool parse_stsd(const BoxHeader &box, VideoTrack &track);
    bool parse_stts(const BoxHeader &box, VideoTrack &track);

    ByteReader *reader_ = nullptr;
    Mp4Info info_;
};

} // namespace alquran::media