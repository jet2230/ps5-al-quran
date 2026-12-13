// Al-Quran - Version parsing and the small param.json/release scanners the
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// update checker needs. Pure strings only: host-testable, no console deps.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/update_info.hpp"

namespace alquran::update
{

bool parse_version(std::string_view text, int *major, int *minor, int *patch)
{
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V'))
        text.remove_prefix(1);
    int parts[3] = {0, 0, 0};
    std::size_t pos = 0;
    for (int i = 0; i < 3; ++i)
    {
        const std::size_t start = pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9')
            ++pos;
        const std::size_t length = pos - start;
        if (length == 0 || length > 3)
            return false;
        int value = 0;
        for (std::size_t k = start; k < pos; ++k)
            value = value * 10 + static_cast<int>(text[k] - '0');
        parts[i] = value;
        if (i < 2)
        {
            if (pos >= text.size() || text[pos] != '.')
                return false;
            ++pos;
        }
        else if (pos != text.size())
        {
            // Trailing garbage ("01.000.001-beta") is not a version.
            return false;
        }
    }
    *major = parts[0];
    *minor = parts[1];
    *patch = parts[2];
    return true;
}

bool is_newer_release(std::string_view candidate, std::string_view installed)
{
    int candidate_parts[3] = {0, 0, 0};
    int installed_parts[3] = {0, 0, 0};
    if (!parse_version(candidate, &candidate_parts[0], &candidate_parts[1], &candidate_parts[2]))
        return false;
    if (!parse_version(installed, &installed_parts[0], &installed_parts[1], &installed_parts[2]))
        return false;
    for (int i = 0; i < 3; ++i)
    {
        if (candidate_parts[i] != installed_parts[i])
            return candidate_parts[i] > installed_parts[i];
    }
    return false;
}

bool find_json_string(std::string_view json, std::string_view key, std::string *out)
{
    std::string needle;
    needle.reserve(key.size() + 2);
    needle += '"';
    needle += key;
    needle += '"';
    std::size_t pos = json.find(needle);
    if (pos == std::string_view::npos)
        return false;
    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n' ||
                                 json[pos] == '\r' || json[pos] == ':'))
        ++pos;
    if (pos >= json.size() || json[pos] != '"')
        return false;
    ++pos;
    std::string value;
    while (pos < json.size() && json[pos] != '"')
    {
        if (json[pos] == '\\' && pos + 1 < json.size())
        {
            const char escape = json[pos + 1];
            switch (escape)
            {
            case 'n':
                value += '\n';
                break;
            case 't':
                value += '\t';
                break;
            case 'r':
                value += '\r';
                break;
            case '"':
                value += '"';
                break;
            case '\\':
                value += '\\';
                break;
            case '/':
                value += '/';
                break;
            case 'u':
                // \uXXXX passes through verbatim: every value this app reads
                // from param.json or the release JSON is ASCII.
                value += "\\u";
                for (int k = 0; k < 4 && pos + 2 + static_cast<std::size_t>(k) < json.size(); ++k)
                    value += json[pos + 2 + static_cast<std::size_t>(k)];
                pos += 4;
                break;
            default:
                value += escape;
                break;
            }
            pos += 2;
        }
        else
        {
            value += json[pos];
            ++pos;
        }
    }
    if (pos >= json.size())
        return false; // unterminated string
    *out = std::move(value);
    return true;
}

} // namespace alquran::update