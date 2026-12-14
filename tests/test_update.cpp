// Al-Quran - Host-native tests for the update feature's pure modules: the
// version parser, the release-JSON scanner and the ZIP reader. No console
// deps: everything here runs on the build host under `make test-unit`.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/languages.hpp"
#include "app/release_info.hpp"
#include "app/sync_pack.hpp"
#include "app/update_info.hpp"
#include "app/zip_extract.hpp"

#include <zlib.h>
#include <gtest/gtest.h>

#include <dirent.h>
#include <sys/stat.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{

using alquran::parse_language_registry;
using alquran::update::find_json_string;
using alquran::update::is_newer_release;
using alquran::update::parse_latest_release;
using alquran::update::parse_version;
using alquran::update::ReleaseInfo;
using alquran::update::single_top_directory;
using alquran::update::zip_extract;
using alquran::update::zip_list;

// ---- version parsing ----

TEST(ParseVersion, AcceptsTheStoreShape)
{
    struct Case
    {
        const char *text;
        int major;
        int minor;
        int patch;
    };
    const Case cases[] = {
        {"01.000.001", 1, 0, 1}, // the param.json / tag shape
        {"v1.0.0", 1, 0, 0},     {"V2.3.4", 2, 3, 4},
        {"0.0.0", 0, 0, 0},      {"123.456.789", 123, 456, 789},
    };
    for (const Case &c : cases)
    {
        int major = -1;
        int minor = -1;
        int patch = -1;
        ASSERT_TRUE(parse_version(c.text, &major, &minor, &patch)) << c.text;
        EXPECT_EQ(major, c.major) << c.text;
        EXPECT_EQ(minor, c.minor) << c.text;
        EXPECT_EQ(patch, c.patch) << c.text;
    }
}

TEST(ParseVersion, RefusesAnythingElse)
{
    const char *bad[] = {"",         "1.0",    "1.0.0.0", "1.2.3-beta",
                         "v",        ".1.2.3", "1..3",    "1.2.",
                         "0000.1.1", // four digits
                         "1.2.x",    " 1.2.3", "1.2.3 ",  "1,2,3"};
    int major = 0;
    int minor = 0;
    int patch = 0;
    for (const char *text : bad)
        EXPECT_FALSE(parse_version(text, &major, &minor, &patch)) << "\"" << text << "\"";
}

TEST(IsNewerRelease, ComparesComponentWise)
{
    EXPECT_TRUE(is_newer_release("01.000.002", "01.000.001"));
    EXPECT_TRUE(is_newer_release("1.0.10", "1.0.9"));
    EXPECT_TRUE(is_newer_release("2.0.0", "1.9.9"));
    EXPECT_TRUE(is_newer_release("v1.0.1", "1.0.0"));
    EXPECT_FALSE(is_newer_release("01.000.001", "01.000.001"));
    EXPECT_FALSE(is_newer_release("01.000.000", "01.000.001"));
}

TEST(IsNewerRelease, FailsClosedOnMalformedInput)
{
    // An unreadable param.json or a strange tag must never trigger an
    // update: both sides have to parse.
    EXPECT_FALSE(is_newer_release("", "01.000.001"));
    EXPECT_FALSE(is_newer_release("1.0.0", ""));
    EXPECT_FALSE(is_newer_release("garbage", "1.0.0"));
    EXPECT_FALSE(is_newer_release("1.0.0", "garbage"));
}

// ---- the small JSON scanners ----

TEST(FindJsonString, ReadsValuesAndEscapes)
{
    std::string value;
    EXPECT_TRUE(find_json_string(R"({"titleId":"PPSA99040"})", "titleId", &value));
    EXPECT_EQ(value, "PPSA99040");
    EXPECT_TRUE(find_json_string(R"({"a":"b \"quoted\" c"})", "a", &value));
    EXPECT_EQ(value, "b \"quoted\" c");
    EXPECT_TRUE(find_json_string(R"({"a":"line\nnext"})", "a", &value));
    EXPECT_EQ(value, "line\nnext");
    EXPECT_TRUE(find_json_string(R"({"a":"back\\slash"})", "a", &value));
    EXPECT_EQ(value, "back\\slash");
}

TEST(FindJsonString, RefusesNonStringsAndGarbage)
{
    std::string value = "unchanged";
    EXPECT_FALSE(find_json_string(R"({"other":1})", "titleId", &value));
    EXPECT_FALSE(find_json_string(R"({"a":123})", "a", &value));
    EXPECT_FALSE(find_json_string(R"({"a":"unterminated)", "a", &value));
    EXPECT_EQ(value, "unchanged");
}

TEST(ParseLatestRelease, ReadsTheStoreAssetOutOfARealShape)
{
    // The live response shape, verified against the API on 2026-12-13.
    const std::string release = R"({
  "url": "https://api.github.com/repos/jet2230/ps5-al-quran/releases/1",
  "tag_name": "01.000.002",
  "name": "Al-Quran 01.000.002",
  "assets": [
    {
      "id": 1,
      "name": "PPSA99040_source.zip",
      "size": 12345,
      "digest": "sha256:aaaabbbbccccdddd",
      "browser_download_url": "https://github.com/example/source.zip"
    },
    {
      "id": 2,
      "name": "PPSA99040.zip",
      "size": 52428800,
      "digest": "sha256:ABCDEF0123456789",
      "browser_download_url": "https://github.com/example/store.zip"
    }
  ]
})";
    ReleaseInfo info;
    ASSERT_TRUE(parse_latest_release(release, "PPSA99040.zip", &info));
    EXPECT_TRUE(info.found);
    EXPECT_EQ(info.tag_name, "01.000.002");
    EXPECT_EQ(info.asset_url, "https://github.com/example/store.zip");
    EXPECT_EQ(info.asset_size, 52428800);
    // The sha256: prefix is stripped and the hex lowercased for the compare.
    EXPECT_EQ(info.asset_digest, "abcdef0123456789");

    // The other asset is findable too (first match wins per name).
    ASSERT_TRUE(parse_latest_release(release, "PPSA99040_source.zip", &info));
    EXPECT_TRUE(info.found);
    EXPECT_EQ(info.asset_size, 12345);
    EXPECT_EQ(info.asset_digest, "aaaabbbbccccdddd");
}

TEST(ParseLatestRelease, AReleaseWithoutTheAssetIsParsedButNotFound)
{
    const std::string release = R"({"tag_name":"01.000.002","assets":[]})";
    ReleaseInfo info;
    ASSERT_TRUE(parse_latest_release(release, "PPSA99040.zip", &info));
    EXPECT_FALSE(info.found);
    EXPECT_EQ(info.tag_name, "01.000.002");
}

TEST(ParseLatestRelease, RefusesEverythingThatIsNotARelease)
{
    ReleaseInfo info;
    EXPECT_FALSE(parse_latest_release("not json at all", "PPSA99040.zip", &info));
    EXPECT_FALSE(parse_latest_release("{", "PPSA99040.zip", &info));
    EXPECT_FALSE(parse_latest_release(R"({"message":"Not Found"})", "PPSA99040.zip", &info));
    // An HTML error page from a captive portal or a proxy.
    EXPECT_FALSE(parse_latest_release("<html><body>403</body></html>", "PPSA99040.zip", &info));
}

// ---- the language registry ----

TEST(ParseLanguageRegistry, ReadsThePickerShape)
{
    const std::string json = R"({
  "version": 1,
  "entries": [
    {"id": "en.sahih", "lang": "en", "name": "Saheeh International",
     "file": "en.sahih.txt", "url": "https://example.invalid/en.sahih.txt",
     "size": 1048576, "sha256": "ABCDEF0123456789", "lines": 6236, "bundled": true},
    {"id": "ur.jalandhry", "lang": "ur", "name": "Jalandhry",
     "file": "ur.jalandhry.txt", "url": "https://example.invalid/ur.jalandhry.txt",
     "size": 2097152, "sha256": "0011223344556677", "lines": 6236}
  ]
})";
    std::vector<alquran::LangEntry> entries;
    std::string error = "unchanged";
    ASSERT_TRUE(parse_language_registry(json, &entries, &error)) << error;
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].id, "en.sahih");
    EXPECT_EQ(entries[0].lang, "en");
    EXPECT_EQ(entries[0].name, "Saheeh International");
    EXPECT_EQ(entries[0].file, "en.sahih.txt");
    EXPECT_EQ(entries[0].size, 1048576LL);
    EXPECT_EQ(entries[0].sha256, "abcdef0123456789"); // normalised to lower case
    EXPECT_EQ(entries[0].lines, 6236);
    EXPECT_TRUE(entries[0].bundled);
    // The second entry omits `bundled`: absent means false, and the optional
    // fields fall back to the id when missing.
    EXPECT_FALSE(entries[1].bundled);
    EXPECT_EQ(entries[1].size, 2097152LL);
}

TEST(ParseLanguageRegistry, FallsBackForOptionalFields)
{
    const std::string json = R"({"entries":[
      {"id":"fr.hamidullah","file":"fr.txt","url":"https://example.invalid/fr.txt",
       "sha256":"aa bb"}]})";
    std::vector<alquran::LangEntry> entries;
    std::string error;
    ASSERT_TRUE(parse_language_registry(json, &entries, &error)) << error;
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].lang, "fr.hamidullah"); // falls back to the id
    EXPECT_EQ(entries[0].name, "fr.hamidullah");
    EXPECT_EQ(entries[0].size, 0LL);
    EXPECT_EQ(entries[0].lines, 0);
    EXPECT_FALSE(entries[0].bundled);
}

TEST(ParseLanguageRegistry, RefusesRegistriesThatCouldInstallBadPacks)
{
    std::vector<alquran::LangEntry> entries;
    std::string error;
    const std::string bad[] = {
        "",                                                  // nothing at all
        "{}",                                                // no entries key
        R"({"entries":[]})",                                 // an empty list
        R"({"entries":"nope"})",                             // entries is not an array
        R"({"entries":[{"lang":"en"}]})",                    // no id
        R"({"entries":[{"id":"en.sahih"}]})",                // no file
        R"({"entries":[{"id":"en.sahih","file":"f.txt"}]})", // no url
        // No sha256: an unverifiable pack must never install.
        R"({"entries":[{"id":"en.sahih","file":"f.txt","url":"u"}]})",
    };
    for (const std::string &json : bad)
    {
        entries.clear();
        EXPECT_FALSE(parse_language_registry(json, &entries, &error)) << json;
        EXPECT_TRUE(entries.empty());
        EXPECT_FALSE(error.empty()) << json;
    }
}

// ---- the ZIP reader ----

void put_u16(std::string *out, std::uint16_t value)
{
    out->push_back(static_cast<char>(value & 0xFF));
    out->push_back(static_cast<char>((value >> 8) & 0xFF));
}

void put_u32(std::string *out, std::uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        out->push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
}

std::string raw_deflate(const std::string &input)
{
    z_stream strm{};
    if (deflateInit2(&strm, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return {};
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const unsigned char *>(input.data()));
    strm.avail_in = static_cast<uInt>(input.size());
    std::string output;
    std::vector<char> buffer(65536);
    int ret = Z_OK;
    do
    {
        strm.next_out = reinterpret_cast<Bytef *>(buffer.data());
        strm.avail_out = static_cast<uInt>(buffer.size());
        ret = deflate(&strm, Z_FINISH);
        output.append(buffer.data(), buffer.size() - strm.avail_out);
    } while (ret == Z_OK);
    deflateEnd(&strm);
    return ret == Z_STREAM_END ? output : std::string();
}

std::uint32_t content_crc(const std::string &content)
{
    return content.empty() ? 0
                           : ::crc32(0L, reinterpret_cast<const Bytef *>(content.data()),
                                     static_cast<uInt>(content.size()));
}

// Builds an ordinary zip32 in memory: the shape the store zips have.
struct ZipFixture
{
    struct Entry
    {
        std::string name;
        std::string content;
        std::uint16_t method = 8;         // 8 = deflate, 0 = stored
        std::uint32_t external_attrs = 0; // unix mode in the high half
        bool directory = false;           // content stays empty
    };
    std::vector<Entry> entries;

    std::string build() const
    {
        std::string data;
        std::vector<std::uint32_t> offsets;
        for (const Entry &entry : entries)
        {
            offsets.push_back(static_cast<std::uint32_t>(data.size()));
            const std::string stored =
                entry.method == 8 ? raw_deflate(entry.content) : entry.content;
            const std::uint32_t crc = entry.directory ? 0 : content_crc(entry.content);
            put_u32(&data, 0x04034b50);
            put_u16(&data, 20); // version needed
            put_u16(&data, 0);  // flags
            put_u16(&data, entry.method);
            put_u16(&data, 0); // mod time
            put_u16(&data, 0); // mod date
            put_u32(&data, crc);
            put_u32(&data, static_cast<std::uint32_t>(stored.size()));
            put_u32(&data, entry.directory ? 0 : static_cast<std::uint32_t>(entry.content.size()));
            put_u16(&data, static_cast<std::uint16_t>(entry.name.size()));
            put_u16(&data, 0); // extra length
            data += entry.name;
            data += stored;
        }
        const std::uint32_t cd_offset = static_cast<std::uint32_t>(data.size());
        for (std::size_t i = 0; i < entries.size(); ++i)
        {
            const Entry &entry = entries[i];
            const std::string stored =
                entry.method == 8 ? raw_deflate(entry.content) : entry.content;
            const std::uint32_t crc = entry.directory ? 0 : content_crc(entry.content);
            put_u32(&data, 0x02014b50);
            put_u16(&data, 0x031E); // version made by: unix
            put_u16(&data, 20);
            put_u16(&data, 0);
            put_u16(&data, entry.method);
            put_u16(&data, 0);
            put_u16(&data, 0);
            put_u32(&data, crc);
            put_u32(&data, static_cast<std::uint32_t>(stored.size()));
            put_u32(&data, entry.directory ? 0 : static_cast<std::uint32_t>(entry.content.size()));
            put_u16(&data, static_cast<std::uint16_t>(entry.name.size()));
            put_u16(&data, 0); // extra
            put_u16(&data, 0); // comment
            put_u16(&data, 0); // disk number
            put_u16(&data, 0); // internal attrs
            put_u32(&data, entry.external_attrs);
            put_u32(&data, offsets[i]);
            data += entry.name;
        }
        put_u32(&data, 0x06054b50);
        put_u16(&data, 0);
        put_u16(&data, 0);
        put_u16(&data, static_cast<std::uint16_t>(entries.size()));
        put_u16(&data, static_cast<std::uint16_t>(entries.size()));
        put_u32(&data, static_cast<std::uint32_t>(data.size()) - cd_offset);
        put_u32(&data, cd_offset);
        put_u16(&data, 0); // comment length
        return data;
    }
};

bool write_file(const std::string &path, const std::string &data)
{
    std::FILE *out = std::fopen(path.c_str(), "wb");
    if (out == nullptr)
        return false;
    const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), out) == data.size();
    std::fclose(out);
    return ok;
}

bool read_file(const std::string &path, std::string *out)
{
    std::FILE *in = std::fopen(path.c_str(), "rb");
    if (in == nullptr)
        return false;
    out->clear();
    char buffer[65536];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), in)) > 0)
        out->append(buffer, got);
    const bool ok = std::ferror(in) == 0;
    std::fclose(in);
    return ok;
}

void remove_tree(const std::string &path)
{
    if (DIR *dir = ::opendir(path.c_str()))
    {
        while (const dirent *entry = ::readdir(dir))
        {
            const std::string name(entry->d_name);
            if (name != "." && name != "..")
                remove_tree(path + "/" + name);
        }
        ::closedir(dir);
        ::rmdir(path.c_str());
        return;
    }
    std::remove(path.c_str());
}

class ZipTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        char pattern[] = "/tmp/alquran_zip_test_XXXXXX";
        const char *made = ::mkdtemp(pattern);
        ASSERT_NE(made, nullptr);
        root_ = made;
    }
    void TearDown() override
    {
        if (!root_.empty())
            remove_tree(root_);
    }
    std::string write_zip(const std::string &data, const std::string &name = "package.zip")
    {
        const std::string path = root_ + "/" + name;
        EXPECT_TRUE(write_file(path, data));
        return path;
    }
    std::string root_;
};

TEST_F(ZipTest, RoundTripsDeflateAndStoredEntries)
{
    ZipFixture fixture;
    fixture.entries.push_back({"store/", "", 0, 0, true});
    fixture.entries.push_back({"app/", "", 8, 0, true});
    fixture.entries.push_back({"app/eboot.bin", std::string(300000, 'E'), 0, 0, false});
    fixture.entries.push_back(
        {"app/sce_sys/param.json", R"({"contentVersion":"01.000.002"})", 8, 0, false});
    fixture.entries.push_back({"app/assets/deep/nested.txt", "hello update", 8, 0, false});
    const std::string path = write_zip(fixture.build());

    std::vector<std::string> entries;
    std::string error;
    ASSERT_TRUE(zip_list(path, &entries, &error)) << error;
    ASSERT_EQ(entries.size(), 5u);
    EXPECT_EQ(entries[0], "store/");
    EXPECT_EQ(entries[4], "app/assets/deep/nested.txt");

    ASSERT_TRUE(zip_extract(path, root_ + "/staging", &error)) << error;
    std::string content;
    ASSERT_TRUE(read_file(root_ + "/staging/app/eboot.bin", &content));
    EXPECT_EQ(content.size(), 300000u);
    ASSERT_TRUE(read_file(root_ + "/staging/app/sce_sys/param.json", &content));
    EXPECT_EQ(content, R"({"contentVersion":"01.000.002"})");
    ASSERT_TRUE(read_file(root_ + "/staging/app/assets/deep/nested.txt", &content));
    EXPECT_EQ(content, "hello update");
    struct stat info
    {
    };
    EXPECT_EQ(::stat((root_ + "/staging/app/sce_sys").c_str(), &info), 0);
    EXPECT_TRUE(S_ISDIR(info.st_mode));
}

TEST_F(ZipTest, SingleTopDirectoryNeedsOneSharedFolder)
{
    EXPECT_EQ(single_top_directory({"app/eboot.bin", "app/sce_sys/param.json"}), "app");
    EXPECT_EQ(single_top_directory({"app/", "app/eboot.bin"}), "app");
    EXPECT_EQ(single_top_directory({"eboot.bin"}), "");
    EXPECT_EQ(single_top_directory({"a/x", "b/y"}), "");
    EXPECT_EQ(single_top_directory({}), "");
}

TEST_F(ZipTest, RefusesUnsafeNames)
{
    const char *bad[] = {"../evil.txt", "/absolute.txt", "app/../../evil.txt", "back\\slash.txt"};
    std::string error;
    for (const char *name : bad)
    {
        ZipFixture fixture;
        fixture.entries.push_back({name, "x", 0, 0, false});
        const std::string path = write_zip(fixture.build(), "bad.zip");
        std::vector<std::string> entries;
        EXPECT_FALSE(zip_list(path, &entries, &error)) << name;
        EXPECT_FALSE(zip_extract(path, root_ + "/staging", &error)) << name;
    }
}

TEST_F(ZipTest, RefusesSymlinkEntries)
{
    ZipFixture fixture;
    // Unix mode 0o120777 (symlink) in the high half of the external attrs.
    fixture.entries.push_back({"app/link", "/etc/passwd", 0, 0xA1FFu << 16, false});
    const std::string path = write_zip(fixture.build());
    std::vector<std::string> entries;
    std::string error;
    EXPECT_FALSE(zip_list(path, &entries, &error));
    EXPECT_NE(error.find("symlink"), std::string::npos) << error;
}

TEST_F(ZipTest, RefusesCorruptArchives)
{
    std::string error;
    std::vector<std::string> entries;

    // Not a zip at all.
    {
        const std::string path = write_zip("this is not a zip archive", "garbage.zip");
        EXPECT_FALSE(zip_list(path, &entries, &error));
    }
    // Truncated: the end-of-central-directory record is gone.
    {
        ZipFixture fixture;
        fixture.entries.push_back({"app/eboot.bin", "blob", 0, 0, false});
        std::string data = fixture.build();
        data.resize(data.size() - 10);
        const std::string path = write_zip(data, "truncated.zip");
        EXPECT_FALSE(zip_list(path, &entries, &error));
    }
    // CRC mismatch: one content byte flipped after the CRC was recorded.
    {
        ZipFixture fixture;
        fixture.entries.push_back({"app/eboot.bin", "payload-bytes", 0, 0, false});
        std::string data = fixture.build();
        const std::size_t at = data.find("payload-bytes");
        ASSERT_NE(at, std::string::npos);
        data[at] = 'X';
        const std::string path = write_zip(data, "corrupt.zip");
        ASSERT_TRUE(zip_list(path, &entries, &error)) << error; // names are intact
        EXPECT_FALSE(zip_extract(path, root_ + "/staging", &error));
        EXPECT_NE(error.find("CRC"), std::string::npos) << error;
    }
}

// ---- recitation sync packs ----

using alquran::estimate_word_spans;
using alquran::recited_word;
using alquran::SyncPack;
using alquran::SyncVerse;
using alquran::SyncWord;
using alquran::verse_key;

TEST(SyncPackTest, ParsesFlatLinesAndHeader)
{
    SyncPack pack;
    const std::string text = "# reciter=yasser rev=3 verses=2\n"
                             "001001 1.000 3299 55424 efc922e2 0 480 480 960 960 2140 2140 2900\n"
                             "001002 0.500 6191 100352 864a2965 0 500\n";
    std::string error;
    ASSERT_TRUE(pack.load(text, &error)) << error;
    EXPECT_EQ(pack.reciter, "yasser");
    EXPECT_EQ(pack.revision, 3);
    const SyncVerse *first = pack.find("001001");
    ASSERT_NE(first, nullptr);
    EXPECT_FLOAT_EQ(first->score, 1.0f);
    EXPECT_EQ(first->dur_ms, 3299);
    EXPECT_EQ(first->bytes, 55424);
    ASSERT_EQ(first->words.size(), 4u);
    EXPECT_EQ(first->words[1].end_ms, 960);
    const SyncVerse *weak = pack.find("001002");
    ASSERT_NE(weak, nullptr);
    EXPECT_EQ(weak->words.size(), 1u);
    EXPECT_EQ(pack.find("114023"), nullptr);
    EXPECT_EQ(verse_key(1, 23), "001023");
}

TEST(SyncPackTest, MalformedLineIsRejected)
{
    SyncPack pack;
    std::string error;
    EXPECT_FALSE(pack.load("# reciter=x rev=1\n001001 oops\n", &error));
    EXPECT_NE(error.find("malformed"), std::string::npos) << error;
    EXPECT_FALSE(pack.load("", &error));
}

TEST(SyncPackTest, EstimateWeightsWordsAndStaysInsideVerse)
{
    std::vector<SyncWord> spans;
    estimate_word_spans("aab c", 2.0f, &spans); // 3 + 1 code points
    ASSERT_EQ(spans.size(), 2u);
    EXPECT_EQ(spans[0].start_ms, 0);
    EXPECT_EQ(spans[0].end_ms, 1500);
    EXPECT_EQ(spans[1].start_ms, 1500);
    EXPECT_EQ(spans[1].end_ms, 2000);
}

TEST(SyncPackTest, RecitedWordPrefersMeasuredSpansAndRespectsTheDriftGuard)
{
    SyncVerse verse;
    verse.score = 1.0f;
    verse.dur_ms = 2000;
    verse.bytes = 100;
    verse.words = {SyncWord{0, 500}, SyncWord{500, 2000}};
    EXPECT_EQ(recited_word(&verse, "aa b", 0.2f, 100), 0);
    EXPECT_EQ(recited_word(&verse, "aa b", 1.0f, 100), 1);
    // Trailing silence keeps the last word lit until the verse changes.
    EXPECT_EQ(recited_word(&verse, "aa b", 2.5f, 100), 1);
    // A different file on the console: the measured spans are not the aligned
    // audio's, so the estimate takes over (3-of-4 code points -> word 0 at 1 s).
    EXPECT_EQ(recited_word(&verse, "aa b", 1.0f, 999), 0);
    // A low score falls back the same way.
    verse.score = 0.4f;
    EXPECT_EQ(recited_word(&verse, "aa b", 1.0f, 100), 0);
    // No verse at all: nothing highlights.
    EXPECT_EQ(recited_word(nullptr, "aa b", 0.2f, -1), -1);
}

} // namespace

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}