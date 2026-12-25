// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "names.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>
#include <string_view>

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
        while (!w.empty() && (w.back() == '*' || w.back() == ' '))
            w.pop_back();
        quoted.push_back(w);
        b = e + 1;
    }
    auto says = [&](const char* p) { return t.find(p) != t.npos; };
    if (says("no member named")) {
        // gcc: 'T' {aka 'struct S'} has no member named 'm'    clang: no member named 'm' in 'struct S'
        if (quoted.size() > 1) {
            const bool gcc = says("has no member named");
            m.names = {gcc ? quoted.back() : quoted.front()};
            m.owner = gcc ? quoted[quoted.size() - 2] : quoted[1];
        }
    } else if (says("undeclared") || says("unknown type name") || says("not declared") || says("does not name a type") || says("is not a member of")
               || says("implicit declaration") || says("incomplete type") || says("must use") || says("incomplete typedef") || says("incomplete element type")) {
        m.names = quoted;
        if (says("is not a member of") && !quoted.empty())
            m.names = {quoted.front()};
    }
    return m;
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

// depth: parentheses that are open at the start of the line
bool looks_like_definition(const std::string& l, size_t at, const std::string& name, int depth)
{
    std::string_view rest;
    if (std::string_view d = directive(l, &rest); !d.empty())
        return d == "define" && rest.rfind(name, 0) == 0;
    size_t b = at, e = at + name.size();
    while (b > 0 && std::isspace(static_cast<unsigned char>(l[b - 1])))
        --b;
    while (e < l.size() && std::isspace(static_cast<unsigned char>(l[e])))
        ++e;
    const char next = e < l.size() ? l[e] : '\0';
    if (b == 0) // a list of enum constants
        return depth == 0 && (next == ',' || next == '=' || next == '}' || next == '\0');
    const char prev = l[b - 1];
    if (is_word(prev)) {
        size_t w = b;
        while (w > 0 && is_word(l[w - 1]))
            --w;
        const std::string before = l.substr(w, b - w);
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

const Names::Entry& Names::look_up(const std::string& name)
{
    {
        std::lock_guard l(lock_);
        if (auto it = known_.find(name); it != known_.end())
            return it->second;
    }
    Entry e;
    bool elsewhere = false;
    if (!name.empty() && std::all_of(name.begin(), name.end(), is_word))
        for (auto& [f, s] : a_.project.sources) {
            int depth = 0;
            for (size_t i = 0; i < s.lines.size(); ++i) {
                const std::string& l = s.lines[i];
                const bool code = directive(l).empty();
                if (code && !l.empty() && !std::isspace(static_cast<unsigned char>(l[0])) && l[0] != ')')
                    depth = 0; // a new declaration, whatever an #if did to the count
                bool used = false;
                for (size_t at = l.find(name); at != l.npos; at = l.find(name, at + 1)) {
                    if ((at > 0 && is_word(l[at - 1])) || (at + name.size() < l.size() && is_word(l[at + name.size()])))
                        continue;
                    used = true;
                    if (looks_like_definition(l, at, name, depth)) {
                        e.definitions.push_back({f, int(i) + 1});
                        break;
                    }
                }
                if (code)
                    for (char c : l)
                        depth += c == '(' ? 1 : c == ')' ? -1 : 0;
                if (used && !elsewhere)
                    for (int b = branch_at(s, int(i) + 1); b >= 0 && !elsewhere; b = s.branches[size_t(b)].parent)
                        if (!s.branches[size_t(b)].entered)
                            for (auto& m : identifiers(s.branches[size_t(b)].cond))
                                elsewhere |= a_.project.macro_kind(m, a_.origins, false) == Kind::Platform;
            }
        }
    e.foreign = e.definitions.empty() && (elsewhere || reserved(name));
    std::lock_guard l(lock_);
    return known_.emplace(name, std::move(e)).first->second;
}

const std::vector<Site>& Names::definitions(const std::string& name) { return look_up(name).definitions; }
bool Names::foreign(const std::string& name) { return look_up(name).foreign; }

const std::vector<Site>& Names::defines(const std::string& macro)
{
    std::call_once(read_defines_, [&] {
        for (auto& [f, s] : a_.project.sources)
            for (size_t i = 0; i < s.lines.size(); ++i) {
                std::string_view rest;
                if (directive(s.lines[i], &rest) != "define")
                    continue;
                size_t n = 0;
                while (n < rest.size() && is_word(rest[n]))
                    ++n;
                defines_[std::string(rest.substr(0, n))].push_back({f, int(i) + 1});
            }
    });
    static const std::vector<Site> none;
    auto it = defines_.find(macro);
    return it == defines_.end() ? none : it->second;
}

const std::vector<Site>& Names::includes(const std::string& file)
{
    std::call_once(read_includes_, [&] {
        for (auto& [f, s] : a_.project.sources) {
            std::string text;
            if (!read_file(a_.root + "/" + f, text))
                continue;
            size_t b = 0;
            for (size_t i = 0; i < s.lines.size() && b <= text.size(); ++i) {
                const size_t e = std::min(text.find('\n', b), text.size());
                if (directive(s.lines[i]) == "include") { // the scan has no string contents
                    const std::string l = text.substr(b, e - b);
                    size_t q = l.find_first_of("\"<", l.find("include"));
                    size_t z = q == l.npos ? q : l.find_first_of("\">", q + 1);
                    if (z != l.npos)
                        includes_[fs::path(l.substr(q + 1, z - q - 1)).filename().string()].push_back({f, int(i) + 1});
                }
                b = e + 1;
            }
        }
    });
    static const std::vector<Site> none;
    auto it = includes_.find(fs::path(file).filename().string());
    return it == includes_.end() ? none : it->second;
}
