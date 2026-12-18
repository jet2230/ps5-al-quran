// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/clip_catalog.hpp"

namespace alquran::media
{
namespace
{

// A cursor over the JSON text with the handful of skips the catalog schema
// needs. Structural violations return false; the catalog loader drops the
// entry rather than failing the whole file on one bad object.
class JsonCursor
{
  public:
    explicit JsonCursor(const std::string &text) : text_(text)
    {
    }

    bool at_end() const
    {
        return pos_ >= text_.size();
    }
    char peek() const
    {
        return at_end() ? '\0' : text_[pos_];
    }
    void bump()
    {
        ++pos_;
    }
    void skip_ws()
    {
        while (!at_end())
        {
            const char c = text_[pos_];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
                break;
            ++pos_;
        }
    }
    // Consumes `c` when the next non-space character is it.
    bool expect(char c)
    {
        skip_ws();
        if (peek() != c)
            return false;
        ++pos_;
        return true;
    }

    // A quoted string with the escapes the catalog actually carries. \u is
    // decoded for BMP code points; surrogates and the exotic escapes are not
    // in the catalog, and a bad escape fails the value.
    bool string(std::string *out)
    {
        skip_ws();
        if (peek() != '"')
            return false;
        ++pos_;
        out->clear();
        while (!at_end())
        {
            const char c = text_[pos_++];
            if (c == '"')
                return true;
            if (c != '\\')
            {
                out->push_back(c);
                continue;
            }
            if (at_end())
                return false;
            const char e = text_[pos_++];
            switch (e)
            {
            case '"':
                out->push_back('"');
                break;
            case '\\':
                out->push_back('\\');
                break;
            case '/':
                out->push_back('/');
                break;
            case 'b':
                out->push_back('\b');
                break;
            case 'f':
                out->push_back('\f');
                break;
            case 'n':
                out->push_back('\n');
                break;
            case 'r':
                out->push_back('\r');
                break;
            case 't':
                out->push_back('\t');
                break;
            case 'u':
            {
                if (pos_ + 4 > text_.size())
                    return false;
                unsigned cp = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char h = text_[pos_++];
                    unsigned digit;
                    if (h >= '0' && h <= '9')
                        digit = static_cast<unsigned>(h - '0');
                    else if (h >= 'a' && h <= 'f')
                        digit = static_cast<unsigned>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F')
                        digit = static_cast<unsigned>(h - 'A' + 10);
                    else
                        return false;
                    cp = (cp << 4) | digit;
                }
                if (cp < 0x80)
                {
                    out->push_back(static_cast<char>(cp));
                }
                else if (cp < 0x800)
                {
                    out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
                else
                {
                    out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
                    out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
                break;
            }
            default:
                return false;
            }
        }
        return false; // unterminated
    }

    // An integral number (duration). Resets the cursor on failure so the
    // caller can fall back to skip_value().
    bool number(std::int64_t *out)
    {
        skip_ws();
        const std::size_t start = pos_;
        std::size_t i = start;
        bool negative = false;
        if (i < text_.size() && (text_[i] == '-' || text_[i] == '+'))
        {
            negative = text_[i] == '-';
            ++i;
        }
        bool digits = false;
        std::int64_t v = 0;
        while (i < text_.size() && text_[i] >= '0' && text_[i] <= '9')
        {
            v = v * 10 + (text_[i] - '0');
            ++i;
            digits = true;
        }
        if (!digits)
        {
            pos_ = start;
            return false;
        }
        pos_ = i;
        *out = negative ? -v : v;
        return true;
    }

    // Skips one complete value of any shape so unknown fields cannot derail
    // the walk. False when there is no value to skip.
    bool skip_value()
    {
        skip_ws();
        const char c = peek();
        if (c == '\0')
            return false;
        if (c == '"')
        {
            std::string s;
            return string(&s);
        }
        if (c == '{')
            return skip_container('{', '}');
        if (c == '[')
            return skip_container('[', ']');
        const std::size_t start = pos_;
        while (!at_end())
        {
            const char v = text_[pos_];
            if (v == ' ' || v == '\t' || v == '\n' || v == '\r' || v == ',' || v == ']' || v == '}')
                break;
            ++pos_;
        }
        return pos_ > start;
    }

  private:
    bool skip_container(char open, char close)
    {
        if (!expect(open))
            return false;
        int depth = 1;
        while (depth > 0)
        {
            skip_ws();
            if (at_end())
                return false;
            if (peek() == close)
            {
                --depth;
                ++pos_;
                continue;
            }
            // skip_value() consumes nested containers whole, so one call
            // per value keeps the depth count honest.
            if (!skip_value())
                return false;
            skip_ws();
            if (peek() == ',')
                ++pos_; // the separator between values; the closing char
                        // stays for the loop top to match.
        }
        return true;
    }

    std::string text_;
    std::size_t pos_ = 0;
};

// One catalog object: known fields filled, unknown fields skipped.
bool parse_entry(JsonCursor &cur, ClipEntry *clip)
{
    if (!cur.expect('{'))
        return false;
    bool closed = false;
    while (!closed)
    {
        cur.skip_ws();
        if (cur.peek() == '}')
        {
            cur.bump();
            closed = true;
            break;
        }
        std::string key;
        if (!cur.string(&key))
            return false;
        if (!cur.expect(':'))
            return false;
        if (key == "urls")
        {
            // The variant map is string -> string and worth walking, not
            // skipping: these are the only URLs the player ever fetches.
            cur.skip_ws();
            if (cur.peek() == '{')
            {
                cur.bump();
                bool done = false;
                while (!done)
                {
                    cur.skip_ws();
                    if (cur.at_end())
                        return false;
                    if (cur.peek() == '}')
                    {
                        cur.bump();
                        done = true;
                        break;
                    }
                    std::string vk;
                    std::string vv;
                    if (!cur.string(&vk) || !cur.expect(':') || !cur.string(&vv))
                        return false;
                    if (!vv.empty())
                        clip->urls.emplace_back(std::move(vk), std::move(vv));
                    cur.skip_ws();
                    if (cur.peek() == ',')
                        cur.bump();
                    else if (cur.peek() == '}')
                    {
                        cur.bump();
                        done = true;
                    }
                    else
                        return false;
                }
            }
            else if (!cur.skip_value())
                return false;
        }
        else if (key == "id" || key == "name" || key == "source" || key == "category")
        {
            std::string *slot = key == "id"       ? &clip->id
                                : key == "name"   ? &clip->name
                                : key == "source" ? &clip->source
                                                  : &clip->category;
            cur.skip_ws();
            if (cur.peek() == '"')
            {
                if (!cur.string(slot))
                    return false;
            }
            else if (!cur.skip_value())
                return false;
        }
        else if (key == "duration")
        {
            std::int64_t d = 0;
            if (cur.number(&d))
                clip->duration_seconds = d;
            else if (!cur.skip_value())
                return false;
        }
        else if (!cur.skip_value())
            return false;
        cur.skip_ws();
        if (cur.peek() == ',')
            cur.bump();
        else if (cur.peek() == '}')
        {
            cur.bump();
            closed = true;
        }
        else
            return false;
    }
    return true;
}

} // namespace

bool parse_clip_catalog(const std::string &json, std::vector<ClipEntry> *out)
{
    out->clear();
    JsonCursor cur(json);
    cur.skip_ws();
    if (cur.peek() != '[')
        return false;
    cur.bump();
    bool done = false;
    while (!done)
    {
        cur.skip_ws();
        if (cur.at_end())
            return false;
        if (cur.peek() == ']')
        {
            cur.bump();
            done = true;
            break;
        }
        ClipEntry clip;
        if (!parse_entry(cur, &clip))
            return false;
        // An entry the player cannot fetch is dead weight: keep only clips
        // that carry at least one URL.
        if (!clip.urls.empty())
            out->push_back(std::move(clip));
        cur.skip_ws();
        if (cur.peek() == ',')
            cur.bump();
        else if (cur.peek() == ']')
        {
            cur.bump();
            done = true;
        }
        else
            return false;
    }
    return true;
}

std::vector<std::string> select_clip_variants(const ClipEntry &clip)
{
    static constexpr const char *kPreference[] = {"url-1080-SDR", "url-1080-H264", "url-4K-SDR"};
    std::vector<std::string> picked;
    for (const char *key : kPreference)
        if (clip.url(key) != nullptr)
            picked.emplace_back(key);
    return picked;
}

} // namespace alquran::media