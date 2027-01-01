// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "names.hpp"
#include "preprocess.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>
#include <string_view>
#include <utility>

namespace fs = std::filesystem;

Missing missing_names(const std::string& error)
{
    Missing m;
    // suggestions name things that do exist
    std::string t = error.substr(0, std::min(error.find("; did you mean"), error.find("; have ")));
    std::vector<std::string> quoted;
    for (size_t b = t.find('\''); b != t.npos; b = t.find('\'', b)) {
        size_t e = t.find('\'', b + 1);
        if (e == t.npos)
            break;
        std::string w = t.substr(b + 1, e - b - 1);
        for (const char* p : {"const ", "volatile ", "struct ", "union ", "class ", "enum "})
            if (w.rfind(p, 0) == 0)
                w = w.substr(std::string_view(p).size());
        if (w.size() > 2 && w.rfind("::", 0) == 0)
            w = w.substr(2);
        while (!w.empty() && (w.back() == '*' || w.back() == ' '))
            w.pop_back();
        quoted.push_back(w);
        b = e + 1;
    }
    auto says = [&](const char* p) { return t.find(p) != t.npos; };
    if (says("in the global namespace") || says("no type named") || says("no template named")) { // clang: no type named 'string' in the global namespace
        if (!quoted.empty())
            m.names = {quoted.front()};
    } else if (says("no member named")) {
        // gcc: 'T' {aka 'struct S'} has no member named 'm'    clang: no member named 'm' in 'struct S'
        if (quoted.size() > 1) {
            const bool gcc = says("has no member named");
            m.names = {gcc ? quoted.back() : quoted.front()};
            m.owner = gcc ? quoted[quoted.size() - 2] : says("in namespace") ? std::string() : quoted[1];
            // shop::Item is written as Item where it is declared
            if (m.owner.rfind("std::", 0) != 0 && m.owner.find_first_of("<(") == m.owner.npos && m.owner.rfind("::") != m.owner.npos)
                m.owner.erase(0, m.owner.rfind("::") + 2);
        }
    } else if (says("undeclared") || says("unknown type name") || says("not declared") || says("not been declared") || says("does not name a type") || says("is not a member of")
               || says("implicit declaration") || says("use of unknown builtin") || says("incomplete type") || says("undefined type") || says("incomplete definition of type") || says("must use") || says("incomplete typedef") || says("incomplete element type")) {
        m.names = quoted;
        if ((says("is not a member of") || says("has not been declared in") || says("in namespace")) && !quoted.empty())
            m.names = {quoted.front()};
    }
    return m;
}

std::string family(std::string_view n)
{
    while (!n.empty() && n[0] == '_')
        n.remove_prefix(1);
    auto upper = [&](size_t i) { return i < n.size() && std::isupper(static_cast<unsigned char>(n[i])); };
    auto lower = [&](size_t i) { return i < n.size() && std::islower(static_cast<unsigned char>(n[i])); };
    size_t e = 1;
    while (e < n.size() && n[e] != '_' && !(upper(e) && (lower(e - 1) || lower(e + 1))))
        ++e;
    if (e < 2 || e + 1 >= n.size())
        return {};
    std::string w(n.substr(0, e));
    std::transform(w.begin(), w.end(), w.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    static const std::set<std::string> everywhere = {
        "add", "alloc", "buf", "buffer", "check", "clear", "close", "config", "copy", "create", "current", "data", "debug", "default", "del", "delete",
        "destroy", "disable", "do", "dump", "enable", "err", "error", "file", "find", "first", "flag", "flags", "free", "get", "has", "have", "in", "init",
        "is", "last", "len", "list", "log", "make", "max", "mem", "min", "my", "need", "new", "next", "no", "num", "old", "on", "open", "out", "prev",
        "print", "ptr", "put", "read", "release", "remove", "reset", "run", "set", "size", "start", "stop", "str", "string", "sys", "test", "tmp", "to",
        "total", "trace", "update", "use", "user", "with", "write"};
    return everywhere.count(w) ? std::string() : w;
}

int Names::branch_at(const Scan& s, int line)
{
    int at = -1;
    for (size_t i = 0; i < s.branches.size(); ++i)
        if (s.branches[i].body <= line && line <= s.branches[i].end)
            at = int(i); // children come later
    return at;
}

namespace {

// _wopen, __int64: only a compiler or its library may use these
bool reserved(const std::string& n) { return !n.empty() && n[0] == '_'; }

// __m128i, _mm256_set1_epi8, whatever a cast in the project looks like
bool vector_type(const std::string& n) { return n.rfind("_mm", 0) == 0 || (n.rfind("__m", 0) == 0 && n.size() > 4 && std::isdigit(static_cast<unsigned char>(n[3]))); }

// Nobody calls something of their own HINSTANCE. BYTE or HANDLE could be. The
// last line has types of shader languages.
bool well_known(const std::string& n)
{
    static const std::set<std::string> all = {
        "DWORD", "FILETIME", "HBITMAP", "HBRUSH", "HCURSOR", "HDC", "HGLRC", "HICON", "HINSTANCE", "HKEY", "HMENU", "HMODULE", "HRESULT", "HWND", "LARGE_INTEGER",
        "LPARAM", "LPCSTR", "LPCTSTR", "LPCVOID", "LPCWSTR", "LPDWORD", "LPOVERLAPPED", "LPSTR", "LPTSTR", "LPVOID", "LPWSTR", "LRESULT", "SECURITY_ATTRIBUTES",
        "SYSTEMTIME", "ULARGE_INTEGER", "WINAPI", "WPARAM", "WSADATA",
        "GetLastError", "OutputDebugString", "OutputDebugStringA", "OutputDebugStringW", "QueryPerformanceCounter", "QueryPerformanceFrequency",
        "WSACleanup", "WSAGetLastError", "WSAStartup", "closesocket", "ioctlsocket",
        "errno_t", "rsize_t", // the optional part of C11
        "os_unfair_lock",
        "ConstantBuffer", "RWStructuredBuffer", "StructuredBuffer", "cbuffer", "float2", "float3", "float4", "float4x4", "sampler2D"};
    return all.count(n) != 0 || n.rfind("vDSP_", 0) == 0; // Apple's Accelerate
}

// depth: parentheses that are open at the start of the line
// above, below: the lines around it
bool looks_like_definition(const std::string& l, size_t at, std::string_view name, int depth, std::string_view above, std::string_view below)
{
    std::string_view rest;
    if (std::string_view d = directive(l, &rest); !d.empty())
        return d == "define" && rest.rfind(name, 0) == 0 && (rest.size() == name.size() || !is_word(rest[name.size()]));
    size_t b = at, e = at + name.size();
    while (b > 0 && std::isspace(static_cast<unsigned char>(l[b - 1])))
        --b;
    while (e < l.size() && std::isspace(static_cast<unsigned char>(l[e])))
        ++e;
    const char next = e < l.size() ? l[e] : '\0';
    if (at == 0 && next == '(' && depth == 0) { // static int, and the name of the function in the next line
        while (!above.empty() && std::isspace(static_cast<unsigned char>(above.back())))
            above.remove_suffix(1);
        return !above.empty() && is_word(above[0]) && (is_word(above.back()) || above.back() == '*') && above != "else" && above != "do";
    }
    if (b == 0) // a list of enum constants, but not the type in the line above a function's name
        return depth == 0 && (next == ',' || next == '=' || next == '}' || (next == '\0' && (at > 0 || below.empty() || !is_word(below[0]))));
    const char prev = l[b - 1];
    if (is_word(prev)) {
        size_t w = b;
        while (w > 0 && is_word(l[w - 1]))
            --w;
        const std::string before = l.substr(w, b - w);
        if (next == ':' && e + 1 < l.size() && l[e + 1] == ':') // const Lib::Type&
            return false;
        if (before == "struct" || before == "union" || before == "class" || before == "enum")
            return next == '{' || next == '\0' || (next == ':' && before != "enum");
        static const std::set<std::string> verbs = {"return", "goto", "case", "sizeof", "else", "delete", "throw", "new", "typename", "using", "namespace"};
        return !verbs.count(before) && !std::isdigit(static_cast<unsigned char>(before[0])) && next != '\0' && std::string_view(";,=[){:(").find(next) != std::string_view::npos;
    }
    if (prev == '}') // } name;
        return next == ';' || next == ',';
    if (prev == '{' && l.find("enum") != l.npos)
        return next == ',' || next == '=' || next == '}';
    if (prev == '*' || prev == '&') { // type *name, not a * name
        size_t w = b - 1;
        while (w > 0 && (l[w - 1] == '*' || std::isspace(static_cast<unsigned char>(l[w - 1]))))
            --w;
        size_t first = l.find_first_not_of(" \t");
        return w > 0 && is_word(l[w - 1]) && (next == ';' || next == '=' || next == ',' || next == ')' || next == '(' || next == '[')
            && l.substr(first, w - first).find_first_of("=+/") == std::string::npos;
    }
    if (prev == ')' && next == '(') // typedef void (*x)(...) has the name inside
        return false;
    return false;
}

} // namespace

// One pass over the text of the project, for every name in it.
void Names::read_all()
{
    for (auto& [f, s] : a_.project.sources)
        files_.push_back({&f, &s});
    std::vector<std::unordered_map<std::string_view, Found>> parts(files_.size());
    parallel(files_.size(), 0, [&](size_t k) {
        const Scan& s = *files_[k].second;
        auto& part = parts[k];
        // is a line in a branch that was not entered and asks for a platform
        std::vector<char> foreign(s.branches.size());
        std::vector<int> owner(s.lines.size() + 2, -1);
        for (size_t b = 0; b < s.branches.size(); ++b) { // children come later
            const Branch& x = s.branches[b];
            foreign[b] = x.parent >= 0 && foreign[size_t(x.parent)];
            if (!x.entered && !foreign[b])
                for (auto& m : identifiers(x.cond))
                    foreign[b] |= a_.project.macro_kind(m, a_.origins, false) == Kind::Platform;
            for (int l = x.body; l <= x.end && size_t(l) < owner.size(); ++l)
                owner[size_t(l)] = int(b);
        }
        int depth = 0;
        for (size_t i = 0; i < s.lines.size(); ++i) {
            const std::string& l = s.lines[i];
            const bool code = directive(l).empty() && !std::binary_search(s.conditions.begin(), s.conditions.end(), int(i) + 1);
            if (code && !l.empty() && !std::isspace(static_cast<unsigned char>(l[0])) && l[0] != ')')
                depth = 0; // a new declaration, whatever an #if did to the count
            const int b = owner[i + 1];
            for (size_t at = 0; at < l.size();) {
                if (!is_word(l[at])) {
                    ++at;
                    continue;
                }
                size_t e = at;
                while (e < l.size() && is_word(l[e]))
                    ++e;
                if (!std::isdigit(static_cast<unsigned char>(l[at]))) {
                    const std::string_view name(l.data() + at, e - at);
                    Found& found = part[name];
                    found.elsewhere |= b >= 0 && foreign[size_t(b)];
                    found.used |= code && (b < 0 || s.branches[size_t(b)].entered);
                    const int line = int(i) + 1;
                    if ((found.lines.empty() || found.lines.back().second != line) && looks_like_definition(l, at, name, depth, i > 0 ? std::string_view(s.lines[i - 1]) : std::string_view(), i + 1 < s.lines.size() ? std::string_view(s.lines[i + 1]) : std::string_view()))
                        found.lines.push_back({int(k), line});
                }
                at = e;
            }
            if (code)
                for (char c : l)
                    depth += c == '(' ? 1 : c == ')' ? -1 : 0;
        }
    });
    for (auto& part : parts) {
        for (auto& [name, x] : part) {
            Found& all = all_[name];
            all.elsewhere |= x.elsewhere;
            all.used |= x.used;
            all.lines.insert(all.lines.end(), x.lines.begin(), x.lines.end());
        }
        part.clear();
    }
    for (auto& [name, x] : all_)
        if (!x.lines.empty() || x.elsewhere)
            if (const std::string f = family(name); !f.empty())
                ++(x.lines.empty() ? families_[f].second : families_[f].first);
}

std::string Names::generated(const std::string& name)
{
    std::call_once(read_names_, [&] { read_all(); });
    std::lock_guard l(lock_);
    for (size_t u = name.find('_', 3); u != name.npos; u = name.find('_', u + 1)) {
        const std::string prefix = name.substr(0, u + 1);
        auto [it, fresh] = generated_.try_emplace(prefix);
        if (fresh) {
            int without = 0, with = 0;
            std::map<int, int> in; // by file
            for (auto& [n, x] : all_)
                if (n.size() > prefix.size() && n.starts_with(prefix)) {
                    without += x.used && x.lines.empty(), with += !x.lines.empty();
                    if (!x.lines.empty())
                        ++in[x.lines[0].first];
                }
            if (without >= 40 && without > 2 * with)
                it->second = prefix;
            for (auto& [file, n] : in)
                if (n >= 200 && n * 10 > with * 9 && bare_list(*files_[size_t(file)].first))
                    it->second = prefix;
        }
        if (!it->second.empty())
            return it->second;
    }
    return {};
}

// No person writes hundreds of names without a comment.
bool Names::bare_list(const std::string& file) const
{
    std::string text;
    return read_file(a_.root + "/" + file, text) && text.find("/*") == text.npos && text.find("//") == text.npos;
}

int Names::family_size(const std::string& f)
{
    std::call_once(read_names_, [&] { read_all(); });
    auto it = families_.find(f);
    return it == families_.end() ? 0 : it->second.first;
}

int Names::foreign_family_size(const std::string& f)
{
    std::call_once(read_names_, [&] { read_all(); });
    auto it = families_.find(f);
    return it == families_.end() ? 0 : it->second.second;
}

const Names::Entry& Names::look_up(const std::string& name)
{
    std::call_once(read_names_, [&] { read_all(); });
    std::lock_guard l(lock_);
    auto [it, fresh] = known_.try_emplace(name);
    Entry& e = it->second;
    if (!fresh)
        return e;
    bool elsewhere = false;
    if (auto x = all_.find(name); x != all_.end()) {
        for (auto& [file, line] : x->second.lines)
            e.definitions.push_back({*files_[size_t(file)].first, line});
        elsewhere = x->second.elsewhere;
    }
    if (vector_type(name))
        e.definitions.clear();
    e.foreign = e.definitions.empty() && (elsewhere || reserved(name) || well_known(name));
    return e;
}

const std::vector<Site>& Names::definitions(const std::string& name) { return look_up(name).definitions; }
bool Names::foreign(const std::string& name) { return look_up(name).foreign; }

const Site& Names::documented(const std::string& name)
{
    {
        std::lock_guard l(lock_);
        if (auto it = documented_.find(name); it != documented_.end())
            return it->second;
    }
    Site found;
    for (auto& [f, s] : a_.project.sources) {
        std::string text;
        if (found.line || name.find('_') == name.npos || !read_file(a_.root + "/" + f, text)) // a word like "reply" is in many comments
            continue;
        size_t b = 0;
        int line = 1;
        for (size_t at = text.find(name); at != text.npos && !found.line; at = text.find(name, at + 1)) {
            for (size_t e; (e = text.find('\n', b)) < at; ++line)
                b = e + 1;
            const size_t end = at + name.size();
            const bool whole = (at == 0 || !is_word(text[at - 1])) && (end >= text.size() || !is_word(text[end]));
            const std::string_view code = size_t(line) <= s.lines.size() ? std::string_view(s.lines[size_t(line) - 1]) : std::string_view();
            if (!whole || code.find_first_not_of(" \t\r") != code.npos)
                continue; // not a comment
            std::string l = text.substr(b, std::min(text.find('\n', at), text.size()) - b);
            const size_t star = l.find_first_not_of(" \t"), last = l.find_last_not_of(" \t\r");
            const bool prototype = l[star] == '*' && l[last] == ';' && end < text.size() && text[end] == '(';
            // "define two locks, taken by A(n) and" may go on in the next line
            const size_t before = b > 1 && size_t(line) > 1 && size_t(line) <= s.lines.size() + 1 && directive(s.lines[size_t(line) - 2]).empty() ? text.rfind('\n', b - 2) : text.npos;
            const bool above = before != text.npos && text.substr(before, b - before).find("define") != text.npos;
            if (prototype || above || l.find("define") != l.npos)
                found = {f, line};
        }
    }
    std::lock_guard l(lock_);
    return documented_.emplace(name, found).first->second;
}

void Names::read_defines()
{
    for (auto& [f, s] : a_.project.sources)
        for (size_t i = 0; i < s.lines.size(); ++i) {
            std::string_view rest;
            const std::string_view d = directive(s.lines[i], &rest);
            if (d != "define" && d != "undef")
                continue;
            size_t n = 0;
            while (n < rest.size() && is_word(rest[n]))
                ++n;
            (d == "define" ? defines_ : undefs_)[std::string(rest.substr(0, n))].push_back({f, int(i) + 1});
        }
}

const std::vector<Site>& Names::defines(const std::string& macro)
{
    std::call_once(read_defines_, [&] { read_defines(); });
    static const std::vector<Site> none;
    auto it = defines_.find(macro);
    return it == defines_.end() ? none : it->second;
}

const std::vector<Site>& Names::undefs(const std::string& macro)
{
    std::call_once(read_defines_, [&] { read_defines(); });
    static const std::vector<Site> none;
    auto it = undefs_.find(macro);
    return it == undefs_.end() ? none : it->second;
}

bool Names::guards(const std::string& macro)
{
    const auto& all = defines(macro);
    return !a_.project.has_default(macro) && std::any_of(all.begin(), all.end(), [&](const Site& d) {
        const Scan& s = a_.project.sources.at(d.file);
        const int b = branch_at(s, d.line);
        return b >= 0 && s.branches[size_t(b)].parent < 0 && header_guard(s, s.branches[size_t(b)]);
    });
}

const std::vector<Names::Arm>& Names::tests(const std::string& macro)
{
    std::call_once(read_tests_, [&] {
        for (auto& [f, s] : a_.project.sources)
            for (const Branch& b : s.branches)
                for (auto& w : identifiers(b.cond))
                    tests_[w].push_back({&f, &s, &b});
    });
    static const std::vector<Arm> none;
    auto it = tests_.find(macro);
    return it == tests_.end() ? none : it->second;
}

void Names::read_includes()
{
    std::set<std::string> ours;
    for (auto& [f, s] : a_.project.sources)
        ours.insert(fs::path(f).filename().string());
    for (auto& [f, s] : a_.project.sources) {
        std::string text;
        if (!read_file(a_.root + "/" + f, text))
            continue;
        size_t b = 0;
        for (size_t i = 0; i < s.lines.size() && b <= text.size(); ++i) {
            const size_t e = std::min(text.find('\n', b), text.size());
            if (directive(s.lines[i]) == "include") { // the scan has no string contents
                const std::string l = text.substr(b, e - b);
                const size_t q = l.find_first_of("\"<", l.find("include"));
                const size_t z = q == l.npos ? q : l.find_first_of("\">", q + 1);
                if (z != l.npos) {
                    const fs::path path = l.substr(q + 1, z - q - 1);
                    const std::string name = path.filename().string();
                    includes_[name].push_back({f, int(i) + 1});
                    if (!ours.count(name)) {
                        std::string word;
                        for (char c : path.string() + "/")
                            if (std::isalnum(static_cast<unsigned char>(c)))
                                word += char(std::tolower(static_cast<unsigned char>(c)));
                            else
                                libraries_.insert(std::exchange(word, {}));
                    }
                }
            }
            b = e + 1;
        }
    }
}

bool Names::library(const std::string& word)
{
    std::call_once(read_includes_, [&] { read_includes(); });
    return libraries_.count(word) != 0;
}

const std::vector<Site>& Names::includes(const std::string& file)
{
    std::call_once(read_includes_, [&] { read_includes(); });
    static const std::vector<Site> none;
    auto it = includes_.find(fs::path(file).filename().string());
    return it == includes_.end() ? none : it->second;
}
