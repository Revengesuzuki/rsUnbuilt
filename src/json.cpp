// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "json.hpp"

#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace {

struct Reader {
    std::string_view s;
    size_t i = 0;

    [[noreturn]] void fail(const char* what) const
    {
        throw std::runtime_error(std::string(what) + " at byte " + std::to_string(i));
    }

    void space()
    {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
            ++i;
    }

    char peek()
    {
        space();
        if (i >= s.size())
            fail("unexpected end of JSON");
        return s[i];
    }

    void word(std::string_view w)
    {
        if (s.substr(i, w.size()) != w)
            fail("bad JSON value");
        i += w.size();
    }

    unsigned hex4()
    {
        if (i + 4 > s.size())
            fail("bad \\u escape");
        unsigned v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= unsigned(c - '0');
            else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
            else fail("bad \\u escape");
        }
        return v;
    }

    static void utf8(std::string& out, unsigned c)
    {
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | (c >> 6));
            out += char(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += char(0xE0 | (c >> 12));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        } else {
            out += char(0xF0 | (c >> 18));
            out += char(0x80 | ((c >> 12) & 0x3F));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        }
    }

    std::string string()
    {
        ++i;
        std::string out;
        for (;;) {
            if (i >= s.size())
                fail("unterminated string");
            char c = s[i++];
            if (c == '"')
                return out;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i >= s.size())
                fail("unterminated string");
            switch (c = s[i++]) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                unsigned v = hex4();
                if (v >= 0xD800 && v < 0xDC00 && s.substr(i, 2) == "\\u") {
                    i += 2;
                    const unsigned low = hex4();
                    if (low < 0xDC00 || low > 0xDFFF)
                        fail("bad \\u escape");
                    v = 0x10000 + ((v - 0xD800) << 10) + (low - 0xDC00);
                }
                utf8(out, v);
                break;
            }
            case '"': case '\\': case '/': out += c; break;
            default: fail("bad escape");
            }
        }
    }

    Json value(int depth)
    {
        if (depth > 200)
            fail("JSON nested too deeply");
        Json j;
        char c = peek();
        if (c == '{') {
            j.type = Json::Object;
            ++i;
            if (peek() == '}') { ++i; return j; }
            for (;;) {
                if (peek() != '"')
                    fail("expected a key");
                std::string k = string();
                if (peek() != ':')
                    fail("expected ':'");
                ++i;
                j.fields[k] = value(depth + 1);
                c = peek();
                ++i;
                if (c == '}') return j;
                if (c != ',') fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            j.type = Json::Array;
            ++i;
            if (peek() == ']') { ++i; return j; }
            for (;;) {
                j.items.push_back(value(depth + 1));
                c = peek();
                ++i;
                if (c == ']') return j;
                if (c != ',') fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            j.type = Json::String;
            j.str = string();
        } else if (c == 't') {
            word("true");
            j.type = Json::Bool;
            j.boolean = true;
        } else if (c == 'f') {
            word("false");
            j.type = Json::Bool;
        } else if (c == 'n') {
            word("null");
        } else {
            size_t b = i;
            while (i < s.size() && std::string_view("+-.eE0123456789").find(s[i]) != std::string_view::npos)
                ++i;
            if (b == i)
                fail("bad JSON value");
            j.type = Json::Number;
            j.number = std::strtod(std::string(s.substr(b, i - b)).c_str(), nullptr);
        }
        return j;
    }
};

} // namespace

const Json& Json::operator[](const std::string& key) const
{
    static const Json none;
    auto it = fields.find(key);
    return it == fields.end() ? none : it->second;
}

Json Json::parse(std::string_view text)
{
    Reader r{text};
    Json j = r.value(0);
    r.space();
    if (r.i != text.size())
        r.fail("text after the JSON value");
    return j;
}

std::string json_quote(std::string_view s)
{
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        case '\r': out += "\\r"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", unsigned(static_cast<unsigned char>(c)));
                out += b;
            } else {
                out += c;
            }
        }
    }
    return out + '"';
}
