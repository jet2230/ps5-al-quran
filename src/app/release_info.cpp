// Al-Quran - Reads the two things the update checker needs out of a GitHub
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// "releases/latest" response: the tag and the store zip's download URL,
// size and sha256 digest.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/release_info.hpp"
#include "app/update_info.hpp"

namespace alquran::update
{
namespace
{

constexpr std::size_t kMaxResponse = 4u << 20; // a release JSON is ~30 KB; bound the scan

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',';
}

// The substring of the object starting at the '{' at *pos (which moves past
// the matching '}'), quotes and escapes honoured. Empty when unbalanced.
std::string_view next_object(std::string_view text, std::size_t *pos)
{
    while (*pos < text.size() && !is_space(text[*pos]) && text[*pos] != '{')
        ++(*pos);
    if (*pos >= text.size())
        return {};
    const std::size_t start = *pos;
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (; *pos < text.size(); ++(*pos))
    {
        const char c = text[*pos];
        if (in_string)
        {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                in_string = false;
            continue;
        }
        if (c == '"')
            in_string = true;
        else if (c == '{')
            ++depth;
        else if (c == '}')
        {
            --depth;
            if (depth == 0)
            {
                ++(*pos);
                return text.substr(start, *pos - start);
            }
        }
    }
    return {};
}

bool find_number(std::string_view object, std::string_view key, long long *out)
{
    std::string field;
    field.reserve(key.size() + 2);
    field += '"';
    field += key;
    field += '"';
    std::size_t pos = object.find(field);
    if (pos == std::string_view::npos)
        return false;
    pos += field.size();
    while (pos < object.size() &&
           (object[pos] == ' ' || object[pos] == '\t' || object[pos] == '\n' ||
            object[pos] == '\r' || object[pos] == ':'))
        ++pos;
    std::size_t end = pos;
    if (end < object.size() && object[end] == '-')
        ++end;
    const std::size_t digits_start = end;
    while (end < object.size() && object[end] >= '0' && object[end] <= '9')
        ++end;
    if (end == digits_start)
        return false;
    long long value = 0;
    for (std::size_t k = digits_start; k < end; ++k)
        value = value * 10 + static_cast<long long>(object[k] - '0');
    *out = value;
    return true;
}

std::string lower_hex(std::string_view digest)
{
    // The API sends "sha256:<hex>"; older shapes sent bare hex. Normalise to
    // lowercase hex without the prefix so the comparison is one memcmp.
    std::string_view body = digest;
    if (body.substr(0, 7) == "sha256:")
        body.remove_prefix(7);
    std::string out;
    out.reserve(body.size());
    for (const char c : body)
        out += static_cast<char>((c >= 'A' && c <= 'F') ? (c + 32) : c);
    return out;
}

} // namespace

bool parse_latest_release(std::string_view json, std::string_view asset_name, ReleaseInfo *out)
{
    *out = ReleaseInfo{};
    if (json.size() > kMaxResponse)
        return false;
    if (!find_json_string(json, "tag_name", &out->tag_name) || out->tag_name.empty())
        return false;

    // Walk the "assets" array one object at a time; the first object whose
    // "name" matches is the store zip.
    const std::string assets_key = "\"assets\"";
    std::size_t pos = json.find(assets_key);
    if (pos == std::string_view::npos)
        return true; // a release without assets: parsed, but nothing to find
    pos = json.find('[', pos);
    if (pos == std::string_view::npos)
        return true;
    ++pos;
    while (pos < json.size())
    {
        while (pos < json.size() && (is_space(json[pos]) || json[pos] == '['))
            ++pos;
        if (pos >= json.size())
            break;
        if (json[pos] == ']')
            break;
        const std::size_t object_start = pos;
        const std::string_view object = next_object(json, &pos);
        if (object.empty())
        {
            if (pos <= object_start)
                break;
            continue;
        }
        std::string name;
        if (find_json_string(object, "name", &name) && name == asset_name)
        {
            out->found = true;
            find_json_string(object, "browser_download_url", &out->asset_url);
            find_number(object, "size", &out->asset_size);
            std::string digest;
            if (find_json_string(object, "digest", &digest))
                out->asset_digest = lower_hex(digest);
            break;
        }
    }
    return true;
}

} // namespace alquran::update