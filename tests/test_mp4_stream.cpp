// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Host tests for the Showcase clip demuxer: synthetic MP4/MOV byte streams
// built in memory, so the box walker, sample tables and moov-at-tail handling
// are verified without a console or a network.

#include "media/mp4_stream.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

namespace
{

using alquran::media::ByteReader;
using alquran::media::Mp4Stream;
using alquran::media::VideoCodec;

class MemoryReader : public ByteReader
{
  public:
    explicit MemoryReader(std::vector<unsigned char> bytes) : bytes_(std::move(bytes))
    {
    }
    bool read(std::uint64_t pos, void *dst, std::size_t n) override
    {
        if (pos + n > bytes_.size())
            return false;
        std::memcpy(dst, bytes_.data() + pos, n);
        return true;
    }
    std::uint64_t size() const override
    {
        return bytes_.size();
    }

  private:
    std::vector<unsigned char> bytes_;
};

void put32(std::vector<unsigned char> &v, std::uint32_t x)
{
    v.push_back(static_cast<unsigned char>(x >> 24));
    v.push_back(static_cast<unsigned char>(x >> 16));
    v.push_back(static_cast<unsigned char>(x >> 8));
    v.push_back(static_cast<unsigned char>(x));
}

void putcc(std::vector<unsigned char> &v, const char *s)
{
    for (int i = 0; i < 4; ++i)
        v.push_back(static_cast<unsigned char>(s[i]));
}

// A full box: size field, type, payload.
void box(std::vector<unsigned char> &v, const char *type, const std::vector<unsigned char> &payload)
{
    put32(v, static_cast<std::uint32_t>(payload.size() + 8));
    putcc(v, type);
    v.insert(v.end(), payload.begin(), payload.end());
}

// The stsd visual entry: reserved(6) + data_ref_index(2) + pre_defined(16),
// then width/height.
std::vector<unsigned char> visual_entry(const char *fourcc, std::uint16_t w, std::uint16_t h)
{
    std::vector<unsigned char> p;
    put32(p, 8 + 24 + 4);
    putcc(p, fourcc);
    for (int i = 0; i < 24; ++i)
        p.push_back(0);
    put32(p, static_cast<std::uint32_t>(w) << 16 | h);
    return p;
}

struct BuildArgs
{
    const char *codec = "avc1";
    bool moov_first = true;
    bool multi_chunk = false;
};

// One video trak with `samples` samples, timescale 90000, durations 1024.
std::vector<unsigned char> build_moov(std::uint64_t mdat_payload_pos, const BuildArgs &args,
                                      std::size_t samples)
{
    std::vector<unsigned char> stsd;
    put32(stsd, 0); // version + flags
    put32(stsd, 1); // entry count
    std::vector<unsigned char> entry = visual_entry(args.codec, 3840, 2160);
    stsd.insert(stsd.end(), entry.begin(), entry.end());

    std::vector<unsigned char> stts;
    put32(stts, 0);
    put32(stts, 1);
    put32(stts, static_cast<std::uint32_t>(samples));
    put32(stts, 1024);

    std::vector<unsigned char> stsc;
    put32(stsc, 0);
    if (args.multi_chunk)
    {
        put32(stsc, 2);
        put32(stsc, 1);
        put32(stsc, static_cast<std::uint32_t>(samples / 2));
        put32(stsc, 0);
        put32(stsc, static_cast<std::uint32_t>(samples / 2 + 1));
        put32(stsc, static_cast<std::uint32_t>(samples - samples / 2));
        put32(stsc, 0);
    }
    else
    {
        put32(stsc, 1);
        put32(stsc, 1);
        put32(stsc, static_cast<std::uint32_t>(samples));
        put32(stsc, 0);
    }

    std::vector<unsigned char> stsz;
    put32(stsz, 0);
    put32(stsz, 0); // no fixed size
    put32(stsz, static_cast<std::uint32_t>(samples));
    for (std::size_t i = 0; i < samples; ++i)
        put32(stsz, static_cast<std::uint32_t>(16 + i));

    std::vector<unsigned char> stco;
    put32(stco, 0);
    if (args.multi_chunk)
    {
        put32(stco, 2);
        put32(stco, static_cast<std::uint32_t>(mdat_payload_pos));
        // Chunk 2 starts after the first chunk's samples (sizes 16 + i);
        // mdat_payload_pos is already past the mdat header.
        std::uint32_t cum = 0;
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(samples / 2); ++i)
            cum += 16 + i;
        put32(stco, static_cast<std::uint32_t>(mdat_payload_pos + cum));
    }
    else
    {
        put32(stco, 1);
        put32(stco, static_cast<std::uint32_t>(mdat_payload_pos));
    }

    std::vector<unsigned char> stbl;
    box(stbl, "stsd", stsd);
    box(stbl, "stts", stts);
    box(stbl, "stsc", stsc);
    box(stbl, "stsz", stsz);
    box(stbl, "stco", stco);

    std::vector<unsigned char> minf;
    box(minf, "stbl", stbl);

    std::vector<unsigned char> hdlr;
    put32(hdlr, 0);
    put32(hdlr, 0);
    putcc(hdlr, "vide");
    putcc(hdlr, "name");

    std::vector<unsigned char> mdhd;
    put32(mdhd, 0);
    put32(mdhd, 0);
    put32(mdhd, 0);
    put32(mdhd, 90000);
    put32(mdhd, static_cast<std::uint32_t>(samples * 1024));

    std::vector<unsigned char> mdia;
    box(mdia, "hdlr", hdlr);
    box(mdia, "mdhd", mdhd);
    box(mdia, "minf", minf);

    std::vector<unsigned char> trak;
    box(trak, "mdia", mdia);

    std::vector<unsigned char> moov;
    box(moov, "trak", trak);
    std::vector<unsigned char> moov_box;
    box(moov_box, "moov", moov);
    return moov_box;
}

std::vector<unsigned char> build_mdat(std::size_t samples)
{
    std::vector<unsigned char> payload;
    for (std::size_t i = 0; i < samples; ++i)
    {
        // 16 + i bytes, tagged so read_sample can prove it landed right.
        payload.push_back(static_cast<unsigned char>('S' + i));
        for (std::size_t k = 1; k < 16 + i; ++k)
            payload.push_back(static_cast<unsigned char>(i));
    }
    std::vector<unsigned char> mdat;
    box(mdat, "mdat", payload);
    return mdat;
}

std::vector<unsigned char> build_file(const BuildArgs &args, std::size_t samples = 3)
{
    std::vector<unsigned char> ftyp;
    putcc(ftyp, "isom");
    put32(ftyp, 512);
    std::vector<unsigned char> ftyp_box;
    box(ftyp_box, "ftyp", ftyp);

    // Two passes: the moov's stco needs the mdat payload position, which
    // depends on the moov's own size when moov comes first.
    std::vector<unsigned char> moov = build_moov(0, args, samples);
    std::vector<unsigned char> mdat = build_mdat(samples);
    const std::uint64_t mdat_payload =
        (args.moov_first ? static_cast<std::uint64_t>(ftyp_box.size() + moov.size())
                         : static_cast<std::uint64_t>(ftyp_box.size()) +
                               static_cast<std::uint64_t>(mdat.size())) +
        8;
    moov = build_moov(mdat_payload, args, samples);

    std::vector<unsigned char> file = ftyp_box;
    if (args.moov_first)
    {
        file.insert(file.end(), moov.begin(), moov.end());
        file.insert(file.end(), mdat.begin(), mdat.end());
    }
    else
    {
        file.insert(file.end(), mdat.begin(), mdat.end());
        file.insert(file.end(), moov.begin(), moov.end());
    }
    return file;
}

} // namespace

TEST(Mp4StreamTest, ParsesHeadMoov)
{
    const std::vector<unsigned char> file = build_file({});
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    ASSERT_EQ(stream.info().video.size(), 1u);
    const auto &track = stream.info().video[0];
    EXPECT_EQ(track.codec, VideoCodec::kH264);
    EXPECT_EQ(track.width, 3840u);
    EXPECT_EQ(track.height, 2160u);
    EXPECT_EQ(track.timescale, 90000u);
    EXPECT_EQ(track.duration_ticks, 3u * 1024u);
    ASSERT_EQ(track.samples.size(), 3u);
    EXPECT_EQ(track.samples[0].size, 16u);
    EXPECT_EQ(track.samples[1].size, 17u);
    EXPECT_EQ(track.samples[1].offset, track.samples[0].offset + 16u);
    EXPECT_EQ(track.samples[2].duration, 1024u);
    EXPECT_GT(stream.info().mdat_size, 0u);
}

TEST(Mp4StreamTest, ParsesTailMoov)
{
    const std::vector<unsigned char> file = build_file({.moov_first = false});
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    ASSERT_EQ(stream.info().video.size(), 1u);
    EXPECT_EQ(stream.info().video[0].samples.size(), 3u);
}

TEST(Mp4StreamTest, ReadsHevcVariant)
{
    const std::vector<unsigned char> file = build_file({.codec = "hvc1"});
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    EXPECT_EQ(stream.info().video[0].codec, VideoCodec::kHevc);
}

TEST(Mp4StreamTest, MultiChunkOffsets)
{
    const std::vector<unsigned char> file = build_file({.multi_chunk = true}, 4);
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    const auto &track = stream.info().video[0];
    ASSERT_EQ(track.samples.size(), 4u);
    // Chunk 1 holds samples 0-1 (16 + 17 bytes), chunk 2 holds samples 2-3.
    EXPECT_EQ(track.samples[1].offset, track.samples[0].offset + 16u);
    EXPECT_EQ(track.samples[2].offset, track.samples[0].offset + 33u);
}

TEST(Mp4StreamTest, ReadSampleReturnsBytes)
{
    const std::vector<unsigned char> file = build_file({});
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    unsigned char buf[32];
    // Sample 1 is 17 bytes; asking for more than the sample is refused.
    ASSERT_TRUE(stream.read_sample(0, 1, buf, 17));
    EXPECT_EQ(buf[0], 'S' + 1);
    EXPECT_EQ(buf[1], 1);
    EXPECT_FALSE(stream.read_sample(0, 9, buf, sizeof(buf)));
    EXPECT_FALSE(stream.read_sample(0, 1, buf, 4096));
}

TEST(Mp4StreamTest, RejectsGarbage)
{
    const std::vector<unsigned char> file = {1, 2, 3, 4};
    MemoryReader reader(file);
    Mp4Stream stream;
    EXPECT_FALSE(stream.open(reader));
}

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}