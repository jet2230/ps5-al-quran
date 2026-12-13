// Al-Quran - Minimal ZIP reader for the update packages: deflate/stored
// entries, zip32 limits, every anomaly refused loudly. The central directory
// is parsed once and shared by the listing and the extraction, so the two
// can never disagree about what is in the archive.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/zip_extract.hpp"

#include <zlib.h>

#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace alquran::update
{
namespace
{

constexpr std::uint32_t kSigLocal = 0x04034b50u;   // "PK\x03\x04"
constexpr std::uint32_t kSigCentral = 0x02014b50u; // "PK\x01\x02"
constexpr std::uint32_t kSigEocd = 0x06054b50u;    // "PK\x05\x06"
// The install image is ~55 MB; the store zip compresses to a little less.
// The cap keeps a corrupt size field from allocating the machine.
constexpr std::size_t kMaxZipBytes = 256ull << 20;
constexpr std::uint32_t kMaxEntryBytes = 256u << 20;
constexpr std::size_t kMaxComment = 65535u;

std::uint16_t read_u16(const unsigned char *p)
{
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                      static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t read_u32(const unsigned char *p)
{
    return static_cast<std::uint32_t>(
        static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
        static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24);
}

std::string errno_text(const std::string &what, int code)
{
    return what + ": " + std::strerror(code);
}

bool mkdir_p(const std::string &path)
{
    for (std::size_t i = 1; i <= path.size(); ++i)
    {
        if (i == path.size() || path[i] == '/')
        {
            if (::mkdir(path.substr(0, i).c_str(), 0755) != 0 && errno != EEXIST)
                return false;
        }
    }
    return true;
}

// RAII close for the extraction's output files. unique_ptr runs this on every
// scope exit, and a failed fopen must leave nothing for fclose to touch.
void close_file(std::FILE *handle)
{
    if (handle != nullptr)
        std::fclose(handle);
}

// Rejects the entry names that could write outside the destination: absolute
// paths, ".." components, backslashes (Windows separators, and the kit's
// volume treats them as ordinary characters) and embedded NULs.
bool safe_name(const std::string &name)
{
    if (name.empty() || name.front() == '/' || name.find('\\') != std::string::npos ||
        name.find('\0') != std::string::npos)
        return false;
    std::size_t start = 0;
    while (start < name.size())
    {
        const std::size_t slash = name.find('/', start);
        const std::string part =
            name.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..")
            return false;
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    return true;
}

struct CentralEntry
{
    std::uint16_t method = 0;
    std::uint32_t crc = 0;
    std::uint32_t comp_size = 0;
    std::uint32_t uncomp_size = 0;
    std::uint32_t external_attrs = 0;
    std::uint32_t local_offset = 0;
    std::string name;
};

// The whole archive in memory: the store zips are tens of megabytes and the
// console's app volume is fast, so one read beats per-entry seeks.
bool load_zip(const std::string &zip_path, std::vector<unsigned char> *data, std::string *error)
{
    std::FILE *handle = std::fopen(zip_path.c_str(), "rb");
    if (handle == nullptr)
    {
        *error = errno_text("open zip", errno);
        return false;
    }
    std::fseek(handle, 0, SEEK_END);
    const long size_long = std::ftell(handle);
    std::fseek(handle, 0, SEEK_SET);
    if (size_long < 0 || static_cast<std::size_t>(size_long) > kMaxZipBytes)
    {
        std::fclose(handle);
        *error = "zip larger than 256 MB or unreadable";
        return false;
    }
    const std::size_t size = static_cast<std::size_t>(size_long);
    data->assign(size, 0);
    const std::size_t read = size == 0 ? 0 : std::fread(data->data(), 1, size, handle);
    std::fclose(handle);
    if (read != size)
    {
        *error = "short read on the zip";
        return false;
    }
    return true;
}

// End of central directory, then every entry, with the name rules applied
// once so listing and extraction cannot disagree.
bool parse_central_directory(const std::vector<unsigned char> &data,
                             std::vector<CentralEntry> *entries, std::string *error)
{
    const std::size_t size = data.size();
    if (size < 22)
    {
        *error = "file shorter than an end-of-central-directory record";
        return false;
    }
    // Scan backwards over a possible comment for the EOCD signature.
    std::size_t eocd = size + 1;
    const std::size_t highest = size - 22;
    const std::size_t lowest = size >= 22 + kMaxComment ? size - 22 - kMaxComment : 0;
    const std::size_t span = highest - lowest + 1;
    for (std::size_t k = 0; k < span; ++k)
    {
        const std::size_t pos = highest - k;
        if (read_u32(&data[pos]) == kSigEocd)
        {
            eocd = pos;
            break;
        }
    }
    if (eocd > highest)
    {
        *error = "no end-of-central-directory record (not a zip?)";
        return false;
    }
    const std::uint16_t entries_wanted = read_u16(&data[eocd + 10]);
    const std::uint32_t cd_size = read_u32(&data[eocd + 12]);
    const std::uint32_t cd_offset = read_u32(&data[eocd + 16]);
    if (entries_wanted == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_offset == 0xFFFFFFFFu)
    {
        *error = "zip64 archives are not supported";
        return false;
    }
    if (static_cast<std::uint64_t>(cd_offset) + cd_size > size)
    {
        *error = "central directory runs past the end of the file";
        return false;
    }

    std::uint32_t pos = cd_offset;
    const std::uint32_t cd_end = cd_offset + cd_size;
    for (std::uint16_t i = 0; i < entries_wanted; ++i)
    {
        if (pos + 46 > cd_end || read_u32(&data[pos]) != kSigCentral)
        {
            *error = "corrupt central directory";
            return false;
        }
        CentralEntry entry;
        entry.method = read_u16(&data[pos + 10]);
        entry.crc = read_u32(&data[pos + 16]);
        entry.comp_size = read_u32(&data[pos + 20]);
        entry.uncomp_size = read_u32(&data[pos + 24]);
        entry.external_attrs = read_u32(&data[pos + 38]);
        entry.local_offset = read_u32(&data[pos + 42]);
        const std::uint16_t name_len = read_u16(&data[pos + 28]);
        const std::uint16_t extra_len = read_u16(&data[pos + 30]);
        const std::uint16_t comment_len = read_u16(&data[pos + 32]);
        if (pos + 46 + name_len > cd_end)
        {
            *error = "central directory entry runs past the end";
            return false;
        }
        entry.name.assign(reinterpret_cast<const char *>(&data[pos + 46]), name_len);
        pos += 46 + name_len + extra_len + comment_len;

        if (!safe_name(entry.name))
        {
            *error = "unsafe entry name: " + entry.name;
            return false;
        }
        // Unix mode lives in the high half of the external attributes; a
        // symlink entry must never become a file on the install volume.
        if (((entry.external_attrs >> 16) & 0xF000u) == 0xA000u)
        {
            *error = "symlink entry refused: " + entry.name;
            return false;
        }
        if (entry.uncomp_size > kMaxEntryBytes)
        {
            *error = "entry exceeds the size limit: " + entry.name;
            return false;
        }
        entries->push_back(entry);
    }
    return true;
}

// Inflates one raw-deflate entry straight into the open output file, in 64 KB
// units, chaining the CRC and counting the bytes as it goes. Streaming to the
// file instead of building the whole entry in a string is what keeps a 55 MB
// member from doubling the title's memory use while the archive is resident.
bool inflate_entry(const unsigned char *src, std::uint32_t comp_size, std::FILE *out,
                   std::uint32_t *crc, std::size_t *written, std::string *error)
{
    z_stream strm{};
    if (inflateInit2(&strm, -15) != Z_OK)
    {
        *error = "inflate init failed";
        return false;
    }
    bool ok = false;
    strm.next_in = const_cast<Bytef *>(src);
    strm.avail_in = comp_size;
    std::vector<char> chunk(65536);
    for (;;)
    {
        strm.next_out = reinterpret_cast<Bytef *>(chunk.data());
        strm.avail_out = static_cast<uInt>(chunk.size());
        const int ret = inflate(&strm, Z_NO_FLUSH);
        if (ret == Z_STREAM_ERROR || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR)
        {
            *error = "corrupt deflate stream";
            break;
        }
        const std::size_t produced = chunk.size() - strm.avail_out;
        if (produced > 0)
        {
            if (std::fwrite(chunk.data(), 1, produced, out) != produced)
            {
                *error = "write to the staging folder failed";
                break;
            }
            *crc = ::crc32(*crc, reinterpret_cast<const Bytef *>(chunk.data()),
                           static_cast<uInt>(produced));
            *written += produced;
            if (*written > kMaxEntryBytes)
            {
                *error = "entry exceeds the size limit";
                break;
            }
        }
        if (ret == Z_STREAM_END)
        {
            ok = true;
            break;
        }
        if (strm.avail_in == 0 && strm.avail_out == chunk.size() && ret == Z_OK)
        {
            // No progress is possible: the stream ended mid-entry.
            *error = "truncated deflate stream";
            break;
        }
    }
    inflateEnd(&strm);
    return ok;
}

} // namespace

bool zip_list(const std::string &zip_path, std::vector<std::string> *entries, std::string *error)
{
    *error = "unknown error";
    std::vector<unsigned char> data;
    if (!load_zip(zip_path, &data, error))
        return false;
    std::vector<CentralEntry> parsed;
    if (!parse_central_directory(data, &parsed, error))
        return false;
    entries->clear();
    entries->reserve(parsed.size());
    for (const CentralEntry &entry : parsed)
        entries->push_back(entry.name);
    return true;
}

std::string single_top_directory(const std::vector<std::string> &entries)
{
    std::string top;
    for (const std::string &name : entries)
    {
        const std::size_t slash = name.find('/');
        if (slash == std::string::npos)
            return ""; // an entry at the archive root: no single top folder
        const std::string head = name.substr(0, slash);
        if (top.empty())
            top = head;
        else if (head != top)
            return ""; // mixed tops: refuse to guess
    }
    return top;
}

bool zip_extract(const std::string &zip_path, const std::string &dest_dir, std::string *error)
{
    *error = "unknown error";
    std::vector<unsigned char> data;
    if (!load_zip(zip_path, &data, error))
        return false;
    std::vector<CentralEntry> entries;
    if (!parse_central_directory(data, &entries, error))
        return false;
    if (!mkdir_p(dest_dir))
    {
        *error = errno_text("mkdir " + dest_dir, errno);
        return false;
    }

    for (const CentralEntry &entry : entries)
    {
        const bool is_dir = !entry.name.empty() && entry.name.back() == '/';
        const std::string target =
            dest_dir + "/" + (is_dir ? entry.name.substr(0, entry.name.size() - 1) : entry.name);
        if (is_dir)
        {
            if (!mkdir_p(target))
            {
                *error = errno_text("mkdir " + entry.name, errno);
                return false;
            }
            continue;
        }

        // The local header carries its own name/extra lengths; the data
        // starts after them.
        if (entry.local_offset + 30 > data.size() ||
            read_u32(&data[entry.local_offset]) != kSigLocal)
        {
            *error = "corrupt local header for " + entry.name;
            return false;
        }
        const std::uint16_t local_name_len = read_u16(&data[entry.local_offset + 26]);
        const std::uint16_t local_extra_len = read_u16(&data[entry.local_offset + 28]);
        const std::uint64_t data_start =
            static_cast<std::uint64_t>(entry.local_offset) + 30 + local_name_len + local_extra_len;
        if (data_start + entry.comp_size > data.size())
        {
            *error = "entry data runs past the end of the file: " + entry.name;
            return false;
        }
        const unsigned char *src = &data[static_cast<std::size_t>(data_start)];

        // Open the destination first and stream the decoded bytes straight to
        // it. Buffering a whole entry in memory -- the eboot alone is 55 MB --
        // on top of the already-resident archive is what ran the title out of
        // memory the first time this path executed on hardware.
        const std::size_t slash = target.find_last_of('/');
        if (slash != std::string::npos && !mkdir_p(target.substr(0, slash)))
        {
            *error = errno_text("mkdir for " + entry.name, errno);
            return false;
        }
        std::unique_ptr<std::FILE, void (*)(std::FILE *)> out(std::fopen(target.c_str(), "wb"),
                                                              close_file);
        if (out == nullptr)
        {
            *error = errno_text("open " + target, errno);
            return false;
        }

        std::uint32_t crc = ::crc32(0L, Z_NULL, 0);
        std::size_t written = 0;
        std::string decode_error;
        if (entry.method == 0)
        {
            if (entry.comp_size != entry.uncomp_size)
            {
                *error = "stored entry size mismatch: " + entry.name;
                return false;
            }
            // Stored: the bytes are already in the archive buffer, so write
            // them out without a second copy and CRC the source directly.
            if (entry.comp_size > 0 &&
                std::fwrite(src, 1, entry.comp_size, out.get()) != entry.comp_size)
            {
                *error = errno_text("write " + target, errno);
                return false;
            }
            crc = ::crc32(crc, src, static_cast<uInt>(entry.comp_size));
            written = entry.comp_size;
        }
        else if (entry.method == 8)
        {
            if (!inflate_entry(src, entry.comp_size, out.get(), &crc, &written, &decode_error))
            {
                *error = decode_error + " (" + entry.name + ")";
                return false;
            }
        }
        else
        {
            *error = "unsupported compression method for " + entry.name;
            return false;
        }

        if (std::fflush(out.get()) != 0)
        {
            *error = errno_text("write " + target, errno);
            return false;
        }
        if (written != entry.uncomp_size)
        {
            *error = "size mismatch after decode: " + entry.name;
            return false;
        }
        if (crc != entry.crc)
        {
            *error = "CRC mismatch: " + entry.name;
            return false;
        }
    }
    *error = {};
    return true;
}

} // namespace alquran::update