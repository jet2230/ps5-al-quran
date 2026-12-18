// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Host tests for the Showcase backdrop video's pure modules (owner
// 2026-12-17: "yes of course, thats the whole of this feature"): the avcC/
// hvcC parsers, the Annex-B rewrite, the VCL scanner, the clip catalog
// reader and the NV12 -> RGBA cover converter. Synthetic bitstreams and
// frames only — no console, no network.

#include "media/annexb.hpp"
#include "media/clip_catalog.hpp"
#include "media/mp4_stream.hpp"
#include "media/nv12_convert.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

namespace
{

using alquran::media::annexb_first_vcl_type;
using alquran::media::BitstreamConfig;
using alquran::media::ByteReader;
using alquran::media::ClipEntry;
using alquran::media::hevc_profile_idc;
using alquran::media::Mp4Stream;
using alquran::media::nv12_to_rgba_cover;
using alquran::media::parse_avcc;
using alquran::media::parse_clip_catalog;
using alquran::media::parse_codec_config;
using alquran::media::parse_hvcc;
using alquran::media::select_clip_variants;
using alquran::media::to_annexb;
using alquran::media::VideoCodec;

// ---------------------------------------------------------------- avcC/hvcC

std::vector<std::uint8_t> synthetic_avcc()
{
    // version 1, High profile, level 31, 4-byte lengths, one SPS + one PPS.
    std::vector<std::uint8_t> b = {1,    100,  0,    31,   0xFF, 0xE1, 0x00, 0x04, 0x67, 0x64,
                                   0x00, 0x1F, 0x01, 0x00, 0x04, 0x68, 0xCE, 0x38, 0x80};
    return b;
}

TEST(AnnexbTest, ParsesAvcC)
{
    const std::vector<std::uint8_t> box = synthetic_avcc();
    BitstreamConfig cfg{};
    ASSERT_TRUE(parse_avcc(box.data(), box.size(), &cfg));
    EXPECT_FALSE(cfg.hevc);
    EXPECT_EQ(cfg.nal_length_size, 4);
    ASSERT_EQ(cfg.param_sets.size(), 2u);
    const std::vector<std::uint8_t> sps = {0x67, 0x64, 0x00, 0x1F};
    const std::vector<std::uint8_t> pps = {0x68, 0xCE, 0x38, 0x80};
    EXPECT_EQ(cfg.param_sets[0], sps);
    EXPECT_EQ(cfg.param_sets[1], pps);
}

TEST(AnnexbTest, ReadsHevcProfileFromSps)
{
    // The SPS NAL's PTL byte sits at nal[3]: profile_space(2)/tier(1)/
    // profile_idc(5) — the low five bits (ISO/IEC 14496-15, verified against
    // the real 10-bit TrouDeFer and 8-bit FireOS clips on 2026-12-18: the
    // 10-bit files were the frozen bar and the "just shapes").
    BitstreamConfig cfg{};
    cfg.hevc = true;
    std::vector<std::uint8_t> sps = {0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00, 0x03};
    cfg.param_sets = {sps};
    EXPECT_EQ(hevc_profile_idc(cfg), 2); // Main 10
    cfg.param_sets[0][3] = 0x01;         // rewrite the stored copy: Main, 8-bit
    EXPECT_EQ(hevc_profile_idc(cfg), 1);
    // A VPS ahead of the SPS must not confuse the scan.
    const std::vector<std::uint8_t> vps = {0x40, 0x01, 0x0C, 0x00};
    cfg.param_sets.insert(cfg.param_sets.begin(), vps);
    EXPECT_EQ(hevc_profile_idc(cfg), 1);
    // Not HEVC, or no SPS: unknown, never a guess.
    cfg.hevc = false;
    EXPECT_EQ(hevc_profile_idc(cfg), -1);
    cfg.hevc = true;
    cfg.param_sets = {vps};
    EXPECT_EQ(hevc_profile_idc(cfg), -1);
}

TEST(AnnexbTest, RejectsBadAvcC)
{
    BitstreamConfig cfg{};
    EXPECT_FALSE(parse_avcc(nullptr, 0, &cfg));
    const std::vector<std::uint8_t> short_box = {1, 100};
    EXPECT_FALSE(parse_avcc(short_box.data(), short_box.size(), &cfg));
    // A length that runs past the box is refused, not read wild.
    const std::vector<std::uint8_t> overrun = {1, 100, 0, 31, 0xFF, 0xE1, 0x00, 0x40, 0x67};
    EXPECT_FALSE(parse_avcc(overrun.data(), overrun.size(), &cfg));
}

std::vector<std::uint8_t> synthetic_hvcc()
{
    // 23-byte fixed header (ISO/IEC 14496-15 8.3.3.1): byte 21's LOW two
    // bits carry lengthSizeMinusOne = 3 (4-byte NAL lengths) — mirroring the
    // real FireOS/Jetson encoders, whose byte 21 is 0x0F — numOfArrays at
    // byte 22, then three arrays: VPS(32), SPS(33), PPS(34), one NAL each.
    std::vector<std::uint8_t> b(23, 0);
    b[0] = 1;     // configurationVersion
    b[21] = 0x0F; // CFR=0, NTL=1, TIN=1, lengthSizeMinusOne=3 -> 4
    b[22] = 3;    // three arrays
    // VPS
    b.insert(b.end(), {static_cast<std::uint8_t>(0x80 | 32), 0x00, 0x01, 0x00, 0x04, 0x40, 0x01,
                       0x0C, 0x01});
    // SPS
    b.insert(b.end(), {static_cast<std::uint8_t>(0x80 | 33), 0x00, 0x01, 0x00, 0x05, 0x42, 0x01,
                       0x01, 0x02, 0x02});
    // PPS
    b.insert(b.end(),
             {static_cast<std::uint8_t>(0x80 | 34), 0x00, 0x01, 0x00, 0x03, 0x44, 0x01, 0xC0});
    return b;
}

TEST(AnnexbTest, ParsesHvcC)
{
    const std::vector<std::uint8_t> box = synthetic_hvcc();
    BitstreamConfig cfg{};
    ASSERT_TRUE(parse_hvcc(box.data(), box.size(), &cfg));
    EXPECT_TRUE(cfg.hevc);
    EXPECT_EQ(cfg.nal_length_size, 4);
    ASSERT_EQ(cfg.param_sets.size(), 3u);
    EXPECT_EQ(cfg.param_sets[0][0], 0x40); // VPS
    EXPECT_EQ(cfg.param_sets[1][0], 0x42); // SPS
    EXPECT_EQ(cfg.param_sets[2][0], 0x44); // PPS
}

TEST(AnnexbTest, DispatchesOnCodec)
{
    const std::vector<std::uint8_t> avcc = synthetic_avcc();
    const std::vector<std::uint8_t> hvcc = synthetic_hvcc();
    BitstreamConfig a{};
    BitstreamConfig h{};
    ASSERT_TRUE(parse_codec_config(VideoCodec::kH264, avcc.data(), avcc.size(), &a));
    ASSERT_TRUE(parse_codec_config(VideoCodec::kHevc, hvcc.data(), hvcc.size(), &h));
    EXPECT_FALSE(a.hevc);
    EXPECT_TRUE(h.hevc);
    EXPECT_FALSE(parse_codec_config(VideoCodec::kVp9, avcc.data(), avcc.size(), &a));
    EXPECT_FALSE(parse_codec_config(VideoCodec::kNone, avcc.data(), avcc.size(), &a));
}

// ---------------------------------------------------------------- to_annexb

TEST(AnnexbTest, RewritesH264WithParamInjection)
{
    // Three length-prefixed NALs: IDR (type 5), an in-band SPS (7), a slice
    // (type 1). The config carries its own SPS, so the in-band one must go.
    std::vector<std::uint8_t> sample = {0x00, 0x00, 0x00, 0x03, 0x65, 0x88, 0x84, // IDR
                                        0x00, 0x00, 0x00, 0x03, 0x67, 0x64, 0x00, // in-band SPS
                                        0x00, 0x00, 0x00, 0x02, 0x61, 0x01};      // non-IDR slice
    const std::vector<std::uint8_t> box = synthetic_avcc();
    BitstreamConfig cfg{};
    ASSERT_TRUE(parse_avcc(box.data(), box.size(), &cfg));

    std::vector<std::uint8_t> out(256, 0xAB);
    const std::size_t n = to_annexb(sample.data(), sample.size(), cfg, out.data(), out.size());
    const std::vector<std::uint8_t> expect = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x1F, // injected SPS
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x38, 0x80, // injected PPS
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84,       // IDR
        0x00, 0x00, 0x00, 0x01, 0x61, 0x01};            // slice
    ASSERT_EQ(n, expect.size());
    EXPECT_EQ(std::memcmp(out.data(), expect.data(), expect.size()), 0);
}

TEST(AnnexbTest, StripsHevcRpuAndInjectsParams)
{
    // VPS-like in-band NAL (type 32), IDR (type 19), RPU (type 62), trailing
    // (type 1). The RPU must go; the in-band VPS must go (the config's is
    // injected); the slices stay.
    std::vector<std::uint8_t> sample = {
        0x00, 0x00, 0x00, 0x02, 0x40, 0xC0, // type 32 (VPS), 2 payload bytes
        0x00, 0x00, 0x00, 0x01, 0x26,       // type 19 (IDR), 1 payload byte
        0x00, 0x00, 0x00, 0x01, 0x7C,       // type 62 (RPU), 1 payload byte
        0x00, 0x00, 0x00, 0x01, 0x02,       // type 1 (trailing), 1 payload byte
    };
    BitstreamConfig cfg{};
    cfg.hevc = true;
    cfg.nal_length_size = 4;
    cfg.param_sets = {std::vector<std::uint8_t>{0x40, 0x01, 0x0C, 0x01}};

    std::vector<std::uint8_t> out(128, 0xAB);
    const std::size_t n = to_annexb(sample.data(), sample.size(), cfg, out.data(), out.size());
    const std::vector<std::uint8_t> expect = {0x00, 0x00, 0x00, 0x01, 0x40,
                                              0x01, 0x0C, 0x01,              // injected VPS
                                              0x00, 0x00, 0x00, 0x01, 0x26,  // IDR
                                              0x00, 0x00, 0x00, 0x01, 0x02}; // trailing
    ASSERT_EQ(n, expect.size());
    EXPECT_EQ(std::memcmp(out.data(), expect.data(), expect.size()), 0);
}

TEST(AnnexbTest, KeepsInBandParamsWhenConfigIsEmpty)
{
    // No avcC in the file: the in-band SPS/PPS are all the decoder gets, so
    // they must survive the rewrite.
    std::vector<std::uint8_t> sample = {0x00, 0x00, 0x00, 0x03, 0x67, 0x64, 0x00,
                                        0x00, 0x00, 0x00, 0x02, 0x68, 0xCE};
    BitstreamConfig cfg{};
    cfg.nal_length_size = 4;
    std::vector<std::uint8_t> out(64, 0xAB);
    const std::size_t n = to_annexb(sample.data(), sample.size(), cfg, out.data(), out.size());
    ASSERT_EQ(n, 13u);
    EXPECT_EQ(out[4], 0x67);
    EXPECT_EQ(out[11], 0x68);
}

TEST(AnnexbTest, RefusesTruncatedAndTightBuffers)
{
    BitstreamConfig cfg{};
    cfg.nal_length_size = 4;
    std::vector<std::uint8_t> out(64, 0);
    // A length prefix that claims bytes past the end.
    const std::vector<std::uint8_t> truncated = {0x00, 0x00, 0x00, 0x10, 0x65};
    EXPECT_EQ(to_annexb(truncated.data(), truncated.size(), cfg, out.data(), out.size()), 0u);
    // A zero length is malformed.
    const std::vector<std::uint8_t> zero = {0x00, 0x00, 0x00, 0x00, 0x65};
    EXPECT_EQ(to_annexb(zero.data(), zero.size(), cfg, out.data(), out.size()), 0u);
    // A valid sample into a buffer too small for the start codes.
    const std::vector<std::uint8_t> ok = {0x00, 0x00, 0x00, 0x02, 0x65, 0x88};
    EXPECT_EQ(to_annexb(ok.data(), ok.size(), cfg, out.data(), 5), 0u);
}

// ------------------------------------------------------- VCL type scanner

TEST(AnnexbTest, ScansFirstVclType)
{
    // H.264: SPS then IDR -> 5.
    const std::uint8_t h264[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x00, 0x01, 0x65, 0x88};
    EXPECT_EQ(annexb_first_vcl_type(h264, sizeof(h264), false), 5);
    // HEVC: VPS then CRA (type 21) -> 21.
    const std::uint8_t hevc[] = {0x00, 0x00, 0x00, 0x01, 0x40, 0xC0,
                                 0x00, 0x00, 0x00, 0x01, 0x2A, 0x01};
    EXPECT_EQ(annexb_first_vcl_type(hevc, sizeof(hevc), true), 21);
    // Parameter sets only -> -1.
    const std::uint8_t ps_only[] = {0x00, 0x00, 0x00, 0x01, 0x42, 0x01};
    EXPECT_EQ(annexb_first_vcl_type(ps_only, sizeof(ps_only), true), -1);
    // Empty -> -1.
    EXPECT_EQ(annexb_first_vcl_type(h264, 0, false), -1);
}

// ------------------------------------------------------------ clip catalog

TEST(ClipCatalogTest, ParsesEntriesAndDropsUrlLessOnes)
{
    const std::string json = R"([
      {"id":"aaa","name":"Seal Pod","source":"Apple Aerials","category":"Underwater",
       "subcategory":"Seals","timeOfDay":"day","duration":232,
       "urls":{"url-4K-SDR":"https://x/4k","url-1080-SDR":"https://x/sdr",
               "url-1080-H264":"https://x/h264","url-4K-HDR":"https://x/hdr"}},
      {"id":"bbb","name":"No urls","urls":{}},
      {"id":"ccc","name":"Extra fields","duration":40,
       "obj":{"k":"v"},"arr":[1,2,{"z":null}],
       "urls":{"url-4K-SDR":"https://x/only4k"}}
    ])";
    std::vector<ClipEntry> clips;
    ASSERT_TRUE(parse_clip_catalog(json, &clips));
    ASSERT_EQ(clips.size(), 2u); // "bbb" has no URL and is dropped
    EXPECT_EQ(clips[0].id, "aaa");
    EXPECT_EQ(clips[0].name, "Seal Pod");
    EXPECT_EQ(clips[0].source, "Apple Aerials");
    EXPECT_EQ(clips[0].duration_seconds, 232);
    ASSERT_EQ(clips[0].urls.size(), 4u);
    EXPECT_EQ(clips[1].duration_seconds, 40);
}

TEST(ClipCatalogTest, VariantPreferenceOrder)
{
    ClipEntry clip;
    clip.urls = {{"url-4K-HDR", "h"},
                 {"url-4K-SDR", "4k"},
                 {"url-1080-H264", "h264"},
                 {"url-1080-SDR", "sdr"},
                 {"url-4K-SDR-240FPS", "240"}};
    const std::vector<std::string> picked = select_clip_variants(clip);
    const std::vector<std::string> expect = {"url-1080-SDR", "url-1080-H264", "url-4K-SDR"};
    EXPECT_EQ(picked, expect);

    ClipEntry only_4k;
    only_4k.urls = {{"url-4K-SDR", "4k"}, {"url-4K-SDR-240FPS", "240"}};
    const std::vector<std::string> picked2 = select_clip_variants(only_4k);
    EXPECT_EQ(picked2, std::vector<std::string>{"url-4K-SDR"});
}

TEST(ClipCatalogTest, HandlesEscapesAndRejectsGarbage)
{
    std::vector<ClipEntry> clips;
    ASSERT_TRUE(
        parse_clip_catalog(R"([{"id":"a\"b","name":"caf\u00e9","urls":{"k":"v"}}])", &clips));
    ASSERT_EQ(clips.size(), 1u);
    EXPECT_EQ(clips[0].id, "a\"b");
    EXPECT_EQ(clips[0].name, std::string("caf\xC3\xA9")); // UTF-8 for "café"

    EXPECT_FALSE(parse_clip_catalog("", &clips));
    EXPECT_FALSE(parse_clip_catalog("{\"not\":\"an array\"}", &clips));
    EXPECT_FALSE(parse_clip_catalog(R"([{"id":)", &clips));
    EXPECT_FALSE(parse_clip_catalog(R"([{"id":"a"])", &clips)); // unterminated object
    EXPECT_TRUE(parse_clip_catalog("[]", &clips));
    EXPECT_EQ(clips.size(), 0u);
}

// --------------------------------------------------------- NV12 conversion

TEST(Nv12ConvertTest, NeutralGrayBlackWhite)
{
    // 2x2 frame: Y plane (4 bytes) then the interleaved UV plane (4 bytes).
    // Y = 128 / 16 / 235 / 128, UV neutral.
    const std::uint32_t w = 2;
    std::vector<std::uint8_t> frame(8, 128);
    frame[0] = 128;
    frame[1] = 16;
    frame[2] = 235;
    frame[3] = 128;
    std::vector<std::uint8_t> dst(2 * 2 * 4, 0);
    nv12_to_rgba_cover(frame.data(), w, 2, 2, w, dst.data(), 2, 2);
    // Neutral 128 -> ~130 gray on every channel; 16 -> black; 235 -> ~254.
    EXPECT_EQ(dst[0], dst[1]);
    EXPECT_EQ(dst[1], dst[2]);
    EXPECT_GT(dst[0], 125);
    EXPECT_LT(dst[0], 135);
    EXPECT_EQ(dst[4 + 0], 0); // Y=16 pixel clamps to black
    EXPECT_EQ(dst[4 + 1], 0);
    EXPECT_GT(dst[w * 4 + 0], 250); // row 1, Y=235 clamps near white
}

TEST(Nv12ConvertTest, CoverCropsCentre)
{
    // 4x2 source -> 2x2 destination: the centre columns (1,2) must be the
    // ones sampled, not the edges. Column 1 is dark, column 2 bright.
    const std::uint32_t w = 4;
    std::vector<std::uint8_t> frame(w * 2 + w, 128);
    // Y plane rows: col0=16, col1=64, col2=192, col3=235 (same in both rows).
    for (std::uint32_t row = 0; row < 2; ++row)
    {
        std::uint8_t *y = frame.data() + row * w;
        y[0] = 16;
        y[1] = 64;
        y[2] = 192;
        y[3] = 235;
    }
    std::vector<std::uint8_t> dst(2 * 2 * 4, 0);
    nv12_to_rgba_cover(frame.data(), w, 2, 2, w, dst.data(), 2, 2);
    const int left = dst[0];
    const int right = dst[4];
    // Left samples column 1 (Y=64 -> ~55), right samples column 2 (Y=192 -> ~204).
    EXPECT_GT(left, 40);
    EXPECT_LT(left, 70);
    EXPECT_GT(right, 190);
    EXPECT_LT(right, 220);
}

TEST(Nv12ConvertTest, RefusesNulls)
{
    std::vector<std::uint8_t> dst(16, 0);
    nv12_to_rgba_cover(nullptr, 2, 2, 2, 2, dst.data(), 2, 2);
    std::vector<std::uint8_t> frame(16, 0);
    nv12_to_rgba_cover(frame.data(), 0, 2, 2, 2, dst.data(), 2, 2);
    nv12_to_rgba_cover(frame.data(), 2, 2, 2, 2, nullptr, 2, 2);
    SUCCEED(); // no crash is the assertion
}

// ------------------------------------------------- mp4 extradata extraction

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

void box(std::vector<unsigned char> &v, const char *type, const std::vector<unsigned char> &payload)
{
    put32(v, static_cast<std::uint32_t>(payload.size() + 8));
    putcc(v, type);
    v.insert(v.end(), payload.begin(), payload.end());
}

// The real 78-byte visual sample entry header, with `config` (an avcC/hvcC
// box, already framed) appended behind it.
std::vector<unsigned char> visual_entry_with_config(const char *fourcc,
                                                    const std::vector<unsigned char> &config)
{
    std::vector<unsigned char> body;
    body.insert(body.end(), 24, 0);     // reserved + data_ref + pre_defined
    put32(body, (3840u << 16) | 2160u); // width, height at 24/26
    body.insert(body.end(), 50, 0);     // on up to the 78-byte header
    body.insert(body.end(), config.begin(), config.end());
    std::vector<unsigned char> entry;
    put32(entry, static_cast<std::uint32_t>(body.size() + 8));
    putcc(entry, fourcc);
    entry.insert(entry.end(), body.begin(), body.end());
    return entry;
}

// A minimal moov carrying one video trak whose stsd entry has the config.
std::vector<unsigned char> build_file_with_config(const char *fourcc,
                                                  const std::vector<unsigned char> &config)
{
    std::vector<unsigned char> entry = visual_entry_with_config(fourcc, config);
    std::vector<unsigned char> stsd;
    put32(stsd, 0);
    put32(stsd, 1);
    stsd.insert(stsd.end(), entry.begin(), entry.end());
    std::vector<unsigned char> stts;
    put32(stts, 0);
    put32(stts, 1);
    put32(stts, 1);
    put32(stts, 1024);
    std::vector<unsigned char> stsc;
    put32(stsc, 0);
    put32(stsc, 1);
    put32(stsc, 1);
    put32(stsc, 1);
    put32(stsc, 0);
    std::vector<unsigned char> stsz;
    put32(stsz, 0);
    put32(stsz, 0);
    put32(stsz, 1);
    put32(stsz, 8);
    std::vector<unsigned char> stco;
    put32(stco, 0);
    put32(stco, 1);
    put32(stco, 0); // one sample at offset 0; content irrelevant here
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
    put32(mdhd, 1024);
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

TEST(Mp4ExtradataTest, ExtractsAvcCFromSampleEntry)
{
    // Frame the synthetic avcC payload as a real avcC box.
    std::vector<unsigned char> avcc_payload = synthetic_avcc();
    std::vector<unsigned char> avcc_box;
    box(avcc_box, "avcC", avcc_payload);
    const std::vector<unsigned char> file = build_file_with_config("avc1", avcc_box);
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    const auto &track = stream.info().video[0];
    EXPECT_EQ(track.extradata.size(), avcc_payload.size());
    EXPECT_EQ(std::memcmp(track.extradata.data(), avcc_payload.data(), avcc_payload.size()), 0);
    BitstreamConfig cfg{};
    ASSERT_TRUE(
        parse_codec_config(track.codec, track.extradata.data(), track.extradata.size(), &cfg));
    EXPECT_EQ(cfg.param_sets.size(), 2u);
}

TEST(Mp4ExtradataTest, ExtractsHvcCFromSampleEntry)
{
    std::vector<unsigned char> hvcc_payload = synthetic_hvcc();
    std::vector<unsigned char> hvcc_box;
    box(hvcc_box, "hvcC", hvcc_payload);
    const std::vector<unsigned char> file = build_file_with_config("hvc1", hvcc_box);
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    const auto &track = stream.info().video[0];
    EXPECT_EQ(track.extradata.size(), hvcc_payload.size());
    BitstreamConfig cfg{};
    ASSERT_TRUE(
        parse_codec_config(track.codec, track.extradata.data(), track.extradata.size(), &cfg));
    EXPECT_TRUE(cfg.hevc);
    EXPECT_EQ(cfg.param_sets.size(), 3u);
}

TEST(Mp4ExtradataTest, NoConfigBoxMeansEmptyExtradata)
{
    // The legacy 36-byte fixture entry (no child boxes) still demuxes; the
    // config walk simply finds nothing.
    const std::vector<unsigned char> file = build_file_with_config("avc1", {});
    MemoryReader reader(file);
    Mp4Stream stream;
    ASSERT_TRUE(stream.open(reader));
    EXPECT_TRUE(stream.info().video[0].extradata.empty());
}

} // namespace

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}