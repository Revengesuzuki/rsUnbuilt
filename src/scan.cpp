// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "scan.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

bool is_word(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool read_file(const std::string& path, std::string& out)
{
    std::error_code ec;
    out.clear();
    if (path == "/dev/null" || path == "NUL") // --baseline /dev/null
        return true;
    if (const auto t = std::filesystem::status(path, ec).type(); t == std::filesystem::file_type::character || t == std::filesystem::file_type::block)
        return false; // /dev/zero never ends
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !f.bad();
}

bool may_replace(const std::string& path, std::string_view start)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) // new, or /dev/stdout
        return true;
    std::ifstream f(path, std::ios::binary);
    std::string there(start.size(), '\0');
    f.read(there.data(), std::streamsize(there.size()));
    return f.gcount() == 0 ? f.eof() : there == start;
}

std::string source_hash(std::string_view text)
{
    // FNV-1a, without carriage returns so a CRLF checkout still matches
    uint64_t h = 14695981039346656037ull;
    for (char c : text)
        if (c != '\r')
            h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
    return b;
}

namespace {

// Blanks comments and the inside of literals, keeps every newline.
std::string clean(std::string_view s, std::vector<int>& inside)
{
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    int line = 1;
    auto blank = [&](size_t to, char fill) {
        for (; i < to && i < s.size(); ++i) {
            out += s[i] == '\n' ? '\n' : fill;
            if (s[i] == '\n')
                inside.push_back(++line);
        }
    };
    while (i < s.size()) {
        char c = s[i];
        char n = i + 1 < s.size() ? s[i + 1] : '\0';
        if (c == '\r') {
            ++i;
        } else if (c == '/' && n == '/') {
            while (i < s.size() && s[i] != '\n') {
                const size_t end = s[i] == '\\' ? i + 1 + (i + 1 < s.size() && s[i + 1] == '\r') : s.size();
                if (end < s.size() && s[end] == '\n') {
                    out += " \n"; // the comment goes on
                    inside.push_back(++line);
                    i = end + 1;
                } else {
                    out += ' ';
                    ++i;
                }
            }
        } else if (c == '/' && n == '*') {
            size_t e = s.find("*/", i + 2);
            blank(e == s.npos ? s.size() : e + 2, ' ');
        } else if (c == 'R' && n == '"' && (i == 0 || !is_word(s[i - 1]) || s[i - 1] == 'u' || s[i - 1] == 'U' || s[i - 1] == 'L' || s[i - 1] == '8')) {
            size_t p = s.find('(', i + 2);
            if (p == s.npos || p - i > 18) {
                out += c;
                ++i;
                continue;
            }
            std::string close = ")" + std::string(s.substr(i + 2, p - i - 2)) + "\"";
            size_t e = s.find(close, p);
            blank(e == s.npos ? s.size() : e + close.size(), '"');
        } else if (c == '"' || (c == '\'' && (i == 0 || !is_word(s[i - 1])))) {
            size_t e = i + 1;
            while (e < s.size() && s[e] != c && s[e] != '\n')
                e += s[e] != '\\' || e + 1 >= s.size() ? 1 : s[e + 1] == '\r' && e + 2 < s.size() && s[e + 2] == '\n' ? 3 : 2;
            if (e < s.size() && s[e] == c) {
                blank(e + 1, '"');
            } else { // a lone quote, for example in #error text
                out += c;
                ++i;
            }
        } else {
            line += c == '\n';
            out += c;
            ++i;
        }
    }
    return out;
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::string squeeze(std::string_view s)
{
    std::string out;
    for (char c : trim(s)) {
        bool sp = std::isspace(static_cast<unsigned char>(c));
        if (sp && !out.empty() && out.back() == ' ')
            continue;
        out += sp ? ' ' : c;
    }
    return out;
}

// The preprocessor acts on these itself and does not print them back.
bool silent_pragma(std::string_view rest)
{
    size_t n = 0;
    auto word = [&] {
        while (n < rest.size() && !is_word(rest[n])) ++n;
        size_t b = n;
        while (n < rest.size() && is_word(rest[n])) ++n;
        return rest.substr(b, n - b);
    };
    std::string_view w = word();
    if (w == "GCC" || w == "clang")
        w = word();
    return w == "once" || w == "system_header" || w == "poison" || w == "push_macro" || w == "pop_macro"
        || w == "warning" || w == "error" || w == "dependency" || w == "include_alias";
}

} // namespace

std::string_view directive(std::string_view line, std::string_view* rest)
{
    line = trim(line);
    if (line.empty() || line[0] != '#')
        return {};
    line = trim(line.substr(1));
    size_t n = 0;
    while (n < line.size() && is_word(line[n]))
        ++n;
    if (rest)
        *rest = trim(line.substr(n));
    return line.substr(0, n);
}

std::vector<std::string> identifiers(std::string_view s)
{
    std::vector<std::string> out;
    for (size_t i = 0; i < s.size();) {
        if (!is_word(s[i])) {
            ++i;
            continue;
        }
        size_t b = i;
        while (i < s.size() && is_word(s[i]))
            ++i;
        std::string w(s.substr(b, i - b));
        if (std::isdigit(static_cast<unsigned char>(w[0])) || w == "defined" || w == "true" || w == "false")
            continue;
        if (std::find(out.begin(), out.end(), w) == out.end())
            out.push_back(w);
    }
    return out;
}

Scan scan_source(std::string_view text)
{
    Scan r;
    std::string c = clean(text, r.inside);
    for (size_t b = 0;;) {
        size_t e = c.find('\n', b);
        r.lines.emplace_back(c.substr(b, e == c.npos ? c.npos : e - b));
        if (e == c.npos)
            break;
        b = e + 1;
    }

    const int total = int(r.lines.size());
    std::vector<int> open;
    auto close = [&](int last) {
        r.branches[size_t(open.back())].end = last;
        open.pop_back();
    };
    auto add_own = [&](int line, bool define) {
        if (open.empty())
            return;
        Branch& b = r.branches[size_t(open.back())];
        b.own.push_back(line);
        b.defines_only &= define;
    };

    for (int i = 0; i < total; ++i) {
        const int first = i;
        std::string joined = r.lines[size_t(i)];
        std::string_view d = directive(joined);
        if (d.empty()) {
            // a bare "#" is legal and prints nothing
            if (auto t = trim(joined); !t.empty() && t[0] != '#')
                add_own(i + 1, false);
            continue;
        }
        auto continued = [](const std::string& l) { return !trim(l).empty() && trim(l).back() == '\\'; };
        while (continued(joined) && i + 1 < total) {
            joined.erase(joined.find_last_of('\\'));
            joined += ' ' + r.lines[size_t(++i)];
        }
        std::string_view rest;
        d = directive(joined, &rest);

        const bool starts = d == "if" || d == "ifdef" || d == "ifndef";
        const bool next = d == "elif" || d == "elifdef" || d == "elifndef" || d == "else";
        if (starts || (next && !open.empty())) {
            Branch b;
            b.line = first + 1;
            b.body = i + 2;
            b.kind = d;
            b.cond = d == "else" ? "" : squeeze(rest);
            b.chain = b.line;
            if (next) {
                b.chain = r.branches[size_t(open.back())].chain;
                b.parent = r.branches[size_t(open.back())].parent;
                close(first);
            } else if (!open.empty()) {
                b.parent = open.back();
            }
            open.push_back(int(r.branches.size()));
            r.branches.push_back(std::move(b));
        } else if (d == "endif") {
            if (!open.empty())
                close(first);
        } else if (d == "define" || d == "undef" || d == "include" || d == "include_next" || d == "import") {
            add_own(first + 1, true);
        } else if (d == "pragma") {
            if (!silent_pragma(rest))
                add_own(first + 1, false);
        } else if (d == "line" && r.line_directive == 0) {
            r.line_directive = first + 1;
        }
        // #error and #warning are never printed back, so they prove nothing
    }
    while (!open.empty())
        close(total);
    return r;
}

void mark_entered(Scan& scan, const std::vector<bool>& seen)
{
    for (auto it = scan.branches.rbegin(); it != scan.branches.rend(); ++it) {
        for (int l : it->own)
            if (size_t(l) < seen.size() && seen[size_t(l)])
                it->entered = true;
        if (it->entered && it->parent >= 0)
            scan.branches[size_t(it->parent)].entered = true;
    }
}
