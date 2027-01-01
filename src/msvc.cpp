// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "msvc.hpp"
#include "scan.hpp"
#include "system.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>

namespace {

bool starts(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

} // namespace

Style style_of(const std::string& program)
{
    std::string name = lower(program.substr(program.find_last_of("/\\") + 1)); // npos + 1 is 0
    if (name.ends_with(".exe"))
        name.resize(name.size() - 4);
    return name == "cl" ? Style::Cl : starts(name, "clang-cl") ? Style::ClangCl : Style::Gnu;
}

std::vector<std::string> split_windows(const std::string& s)
{
    std::vector<std::string> out;
    std::string cur;
    bool any = false, quote = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\\') {
            size_t n = i;
            while (n < s.size() && s[n] == '\\')
                ++n;
            const size_t count = n - i;
            if (n < s.size() && s[n] == '"') { // only in front of a quote they are special
                cur.append(count / 2, '\\');
                if (count % 2)
                    cur += '"', i = n;
                else
                    i = n - 1;
            } else {
                cur.append(count, '\\');
                i = n - 1;
            }
            any = true;
        } else if (c == '"') {
            if (quote && i + 1 < s.size() && s[i + 1] == '"')
                cur += '"', ++i;
            else
                quote = !quote;
            any = true;
        } else if (!quote && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
            if (any)
                out.push_back(cur);
            cur.clear();
            any = false;
        } else {
            cur += c;
            any = true;
        }
    }
    if (any)
        out.push_back(cur);
    return out;
}

std::vector<std::string> plain_cl_args(const std::vector<std::string>& in, std::vector<std::string>& warnings)
{
    std::vector<std::string> out;
    for (size_t i = 0; i < in.size(); ++i) {
        std::string a = in[i];
        if (i == 0) {
            out.push_back(a);
            continue;
        }
        if (a.size() > 1 && a[0] == '/' && a.find('/', 1) == a.npos)
            a[0] = '-';
        else if (a.size() > 1 && a[0] == '/') // -I/usr/include, and a file only on other systems
            for (const char* p : {"/I", "/D", "/U", "/F", "/external:", "/imsvc", "/std:", "/Tc", "/Tp", "/AI", "/clang:", "/sourceDependencies", "/showIncludes", "/doc", "/winsysroot", "/vctoolsdir", "/Yc", "/Yu", "/analyze:"})
                if (starts(a, p)) {
                    a[0] = '-';
                    break;
                }
        if (a.empty() || a[0] != '-') {
            out.push_back(a);
            continue;
        }
        if (a == "-link" || a == "--") // what follows is for the linker, or files
        {
            if (a == "-link")
                break;
            continue;
        }
        if (a == "-mllvm") {
            ++i;
            continue;
        }
        if (a == "-Xclang" && i + 1 < in.size()) { // the two belong together
            const std::string& p = in[++i];
            if (writes_next(p))
                i += 2;
            else if (!writes(p) && p != "-S" && !starts(p, "-W"))
                out.push_back(a), out.push_back(p);
            continue;
        }
        if (a == "-W4" || a == "-Wall" || a == "-w" || starts(a, "-WX") || (starts(a, "-W") && a.size() > 2 && a != "-WL" && !starts(a, "-Wp")) || (starts(a, "-w") && a.size() > 3 && std::isdigit(static_cast<unsigned char>(a.back())))) {
            warnings.push_back(a);
            continue;
        }
        // these write a file, also with /E or /Zs, or make another program do it
        bool drop = false;
        for (const char* p : {"-Fo", "-Fd", "-Fe", "-FA", "-Fa", "-FR", "-Fr", "-Fm", "-Fi", "-Fp", "-Yc", "-Yu", "-Yd", "-Yl", "-YX", "-Y-", "-MP", "-sourceDependencies", "-scanDependencies",
                              "-showIncludes", "-doc", "-analyze", "-experimental:log", "-ifcOutput", "-ifcOnly", "-sarifOutput", "-headerUnit:", "-diagnostics:", "-errorReport", "-Bt", "-d1reportTime", "-d1templateStats"})
            if (starts(a, p)) {
                // the name can be the next argument
                const bool next = a == p && (starts(a, "-sourceDep") || starts(a, "-scanDep") || starts(a, "-ifcOutput") || starts(a, "-sarifOutput") || a == "-Fo" || a == "-Fd" || a == "-Fe" || a == "-Fp" || a == "-experimental:log")
                    && i + 1 < in.size() && !in[i + 1].empty() && in[i + 1][0] != '-' && in[i + 1][0] != '/';
                if ((a == "-sourceDependencies:directives" || a == "-Fo:" || a == "-Fd:" || a == "-Fe:" || a == "-Fp:" || a == "-analyze:log") || next)
                    ++i;
                drop = true;
                break;
            }
        for (const char* p : {"-c", "-E", "-EP", "-P", "-PD", "-C", "-Zi", "-ZI", "-Z7", "-FS", "-FC", "-FX", "-Zs", "-WL", "-nologo", "-Brepro", "-o"})
            drop |= a == p;
        if (a == "-o")
            ++i;
        drop |= starts(a, "-MJ");
        if (starts(a, "-clang:")) { // these go together: /clang:-MF /clang:x.d /clang:-Xclang /clang:-S
            std::vector<std::string> all = {"clang"};
            for (; i < in.size() && (starts(in[i], "/clang:") || starts(in[i], "-clang:")); ++i)
                all.push_back(in[i].substr(7));
            --i;
            all = plain_args(all, ".");
            for (size_t k = 1; k < all.size(); ++k)
                out.push_back("-clang:" + all[k]);
            continue;
        }
        if (!drop)
            out.push_back(a);
    }
    return out;
}

std::vector<std::string> output_to(const std::string& dir, const std::vector<std::string>& args)
{
    std::string folder = dir + "/";
    std::replace(folder.begin(), folder.end(), '/', on_windows ? '\\' : '/');
    std::vector<std::string> out = {"-Fo" + folder};
    if (std::any_of(args.begin(), args.end(), [](const std::string& a) {
            return a == "-interface" || a == "-internalPartition" || starts(a, "-exportHeader") || lower(a).ends_with(".ixx");
        }))
        out.insert(out.end(), {"-ifcOutput", folder});
    return out;
}

namespace {

std::mutex lock;
std::vector<std::string> names; // of the files with marks in them
std::map<std::string, size_t> numbers;

constexpr std::string_view mark_name = "rsunbuilt_";

} // namespace

std::string with_marks(const std::string& text, const std::string& file)
{
    if (text.find('#') == text.npos || text.find('\0') != text.npos)
        return text;
    const Scan s = scan_source(text);
    if (s.branches.empty())
        return text;
    size_t number = 0;
    {
        std::lock_guard l(lock);
        const auto [it, fresh] = numbers.emplace(file, names.size());
        if (fresh)
            names.push_back(file);
        number = it->second;
    }
    std::multimap<int, int> marks; // in front of which line, for which branch
    auto after_comment = [&](int at) { // that is still open there
        while (std::binary_search(s.inside.begin(), s.inside.end(), at))
            ++at;
        return at;
    };
    for (const Branch& b : s.branches) {
        if (const int at = after_comment(b.body); at <= b.end + 1)
            marks.emplace(at, b.line);
        // the #line in a branch that is skipped counts for nothing
        if (size_t(b.end) < s.lines.size() && directive(s.lines[size_t(b.end)]) == "endif")
            marks.emplace(after_comment(b.end + 2), 0);
    }
    std::string out;
    out.reserve(text.size() + marks.size() * 40);
    size_t from = 0;
    int line = 1;
    for (auto it = marks.begin(); it != marks.end(); ++it) {
        while (line < it->first && from < text.size()) {
            const size_t e = std::min(text.find('\n', from), text.size() - 1) + 1;
            out.append(text, from, e - from);
            from = e;
            ++line;
        }
        if (!out.empty() && out.back() != '\n')
            out += '\n';
        if (it->second)
            out += "#pragma " + std::string(mark_name) + std::to_string(number) + "_" + std::to_string(it->second) + "\n";
        if (std::next(it) == marks.end() || std::next(it)->first != it->first)
            out += "#line " + std::to_string(it->first) + "\n";
    }
    out.append(text, from, text.npos);
    return out;
}

bool read_mark(std::string_view line, std::string& file, int& branch)
{
    std::string_view rest;
    if (directive(line, &rest) != "pragma" || !starts(rest, mark_name))
        return false;
    rest.remove_prefix(mark_name.size());
    size_t n[2] = {};
    int k = 0;
    for (char c : rest) {
        if (c == '_' && k == 0)
            k = 1;
        else if (c >= '0' && c <= '9' && n[k] < 100000000)
            n[k] = n[k] * 10 + size_t(c - '0');
        else
            return false;
    }
    std::lock_guard l(lock);
    if (k == 0 || n[0] >= names.size())
        return false;
    file = names[n[0]];
    branch = int(n[1]);
    return true;
}

std::string gnu_place(const std::string& line)
{
    for (const char* what : {"fatal error ", "error ", "warning ", "note: "}) {
        const size_t at = line.find(std::string("): ") + what);
        if (at == line.npos)
            continue;
        const size_t open = line.rfind('(', at);
        if (open == line.npos || open == 0 || open + 1 == at)
            continue;
        std::string n = line.substr(open + 1, at - open - 1);
        if (n.find_first_not_of("0123456789,") != n.npos)
            continue;
        const size_t comma = n.find(',');
        n = comma == n.npos ? n + ":1" : n.substr(0, comma) + ":" + n.substr(comma + 1);
        const std::string rest = line.substr(at + 3 + std::string_view(what).size());
        const std::string_view kind(what);
        return line.substr(0, open) + ":" + n + ": " + (kind == "note: " ? "note: " : std::string(kind.substr(0, kind.size() - 1)) + ": ") + rest;
    }
    return line;
}

std::string gnu_words(const std::string& text, const std::string& source)
{
    if (text.size() < 7 || text[0] != 'C' || text[5] != ':')
        return text;
    const std::string code = text.substr(1, 4), t = text.substr(7);
    std::vector<std::string> q; // what stands between quotes
    for (size_t b = t.find('\''); b != t.npos;) {
        const size_t e = t.find('\'', b + 1);
        if (e == t.npos)
            break;
        q.push_back(t.substr(b + 1, e - b - 1));
        b = t.find('\'', e + 1);
    }
    const std::string first = q.empty() ? std::string() : "'" + q[0] + "'", last = q.empty() ? std::string() : "'" + q.back() + "'";
    // foo_t x;  cl.exe names x and not the type that nobody knows
    auto word_in_front = [&](const std::string& name) {
        const size_t at = source.find(name);
        if (name.empty() || at == source.npos)
            return std::string();
        size_t e = at;
        while (e > 0 && (source[e - 1] == ' ' || source[e - 1] == '*' || source[e - 1] == '&' || source[e - 1] == '\t'))
            --e;
        size_t b = e;
        while (b > 0 && is_word(source[b - 1]))
            --b;
        const std::string w = e == at && b != e ? std::string() : source.substr(b, e - b);
        static const std::set<std::string> known = {"static", "const", "struct", "union", "enum", "class", "extern", "volatile", "unsigned", "signed", "int", "char", "long", "short", "void",
                                                    "float", "double", "return", "sizeof", "inline", "register", "bool", "auto", "else", "typedef", "__int64"};
        return w.empty() || std::isdigit(static_cast<unsigned char>(w[0])) || known.count(w) ? std::string() : w;
    };
    if (code == "1083") { // Cannot open include file: 'x.h': No such file or directory
        if (t.find("include file") != t.npos && !q.empty())
            return q[0] + ": No such file or directory";
        return t;
    }
    if (code == "1189") { // #error:  text
        const size_t at = t.find_first_not_of(" :", 6);
        return "#error " + (at == t.npos ? std::string() : t.substr(at));
    }
    if (code == "1188") // #warning ends the compile without /std:clatest
        return "#error that is a #warning, " + t;
    if (q.empty())
        return code == "4430" ? "type specifier missing, defaults to 'int'" : code == "2338" || code == "7525" || code == "2607" ? "static assertion failed: " + t : t;
    if (code == "2065")
        return first + " undeclared";
    if (code == "3861")
        return first + " was not declared in this scope";
    if (code == "2039") {
        if (q.size() < 2 || q[1] == "std" || starts(q[1], "std::") || source == "namespace") // see compile in try.cpp
            return first + " is not a member of " + last;
        return last + " has no member named " + first;
    }
    if (code == "2061") { // syntax error: identifier 'x', in C the name behind the type
        const std::string w = word_in_front(q[0]);
        return "unknown type name " + (w.empty() ? first : "'" + w + "'");
    }
    if (code == "4013")
        return "implicit declaration of function " + first;
    if (code == "2146" || code == "2143") {
        if (code == "2146")
            if (const std::string w = word_in_front(q.back()); !w.empty())
                return "unknown type name '" + w + "'";
        return q.size() > 1 ? "expected " + first + " before " + last : t;
    }
    if (code == "2059")
        return "expected expression before " + first;
    if (code == "2371" || code == "2372" || code == "2373" || code == "2370" || code == "2040" || code == "2556")
        return "conflicting types for " + first;
    if (code == "2084" || code == "2086" || code == "2374" || code == "2369" || code == "2370" || code == "2766" || code == "2995")
        return "redefinition of " + first;
    if (code == "2011") // 'p': 'struct' type redefinition
        return "redefinition of '" + (q.size() > 1 ? q[1] + " " : "") + q[0] + "'";
    if (code == "2027")
        return "invalid use of incomplete type " + first;
    if (code == "2037" || code == "2079")
        return "invalid use of incomplete type " + last;
    if (code == "2036" || code == "2070")
        return "invalid application of 'sizeof' to incomplete type " + first;
    if (code == "2338" || code == "7525" || code == "2607")
        return "static assertion failed: " + t;
    if (code == "2660")
        return "too many arguments to function " + first;
    if (code == "2198")
        return "too few arguments to function " + first;
    if (code == "2653" || code == "2871" || code == "3083" || code == "2504")
        return first + " has not been declared";
    return t;
}
