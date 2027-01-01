// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "preprocess.hpp"
#include "msvc.hpp"
#include "process.hpp"
#include "scan.hpp"
#include "scratch.hpp"
#include "system.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <system_error>
#include <thread>

namespace fs = std::filesystem;

namespace {

bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

void mark(Lines& l, size_t n)
{
    if (n > 20000000) // #line 2147483647, no file is that long
        return;
    if (l.size() <= n)
        l.resize(n + 64);
    l[n] = true;
}

std::mutex scans_lock;
std::map<std::string, Scan> scans;

const Scan& scan_of(const std::string& file)
{
    std::lock_guard l(scans_lock);
    const auto it = scans.find(file);
    if (it != scans.end())
        return it->second;
    std::string text;
    read_file(file, text);
    return scans.emplace(file, scan_source(text)).first->second;
}

// Follows the line markers in preprocessed text and notes which project lines came through.
class OutputReader {
public:
    OutputReader(const Command& c, std::string root, std::string build, bool definitions)
        : command_(&c), root_(std::move(root)), build_(std::move(build)), detailed_(definitions) {}

    std::map<std::string, Lines> files; // relative to root
    std::unordered_map<std::string, int> macros;
    std::map<std::string, Preprocessed::Definition> definitions;
    int markers = 0;
    size_t lines = 0;
    bool target_pragma = false; // a project file has #pragma GCC target or optimize

    void feed(std::string_view s)
    {
        for (;;) {
            size_t e = s.find('\n');
            if (e == s.npos) {
                rest_.append(s);
                return;
            }
            if (rest_.empty()) {
                line(s.substr(0, e));
            } else {
                rest_.append(s.substr(0, e));
                line(rest_);
                rest_.clear();
            }
            s.remove_prefix(e + 1);
        }
    }

    void finish()
    {
        if (!rest_.empty())
            line(rest_);
        rest_.clear();
        mark_undecided(false);
    }

private:
    struct Place {
        Lines* lines = nullptr;
        int origin = FromOutside;
        std::string file;
    };

    const Command* command_;
    std::string root_, build_, rest_;
    bool detailed_;
    std::unordered_map<std::string, Place> places_;
    Place now_;
    size_t n_ = 0;
    bool comment_ = false; // the line starts in a /* comment, compilers leave those in

    std::string raw_;      // what ends the R"x( that the line starts in
    size_t raw_lines_ = 0; // line ends in it so far, and in those that closed on its first line

    // Clang 18 counts the line ends in R"(...)" twice: it writes them, and then as many empty lines.
    // Other versions do not, so the lines behind the literal are compared with the source.
    enum class Twice { Unknown, Yes, No } twice_ = Twice::Unknown;
    size_t excess_ = 0;             // too many, if this compiler does so
    std::vector<std::pair<size_t, size_t>> undecided_; // lines since then that fit both, and excess_ there
    std::string source_of_;
    std::vector<std::string> source_; // its lines without spaces and comments

    // Without comments too, Clang leaves most of them out.
    static std::string without_spaces(std::string_view l)
    {
        std::string out;
        char quote = 0;
        for (size_t i = 0; i < l.size(); ++i) {
            if (quote) {
                out += l[i];
                if (l[i] == '\\' && i + 1 < l.size())
                    out += l[++i];
                else if (l[i] == quote)
                    quote = 0;
            } else if (l.substr(i, 2) == "//") {
                break;
            } else if (l.substr(i, 2) == "/*") {
                i = l.find("*/", i + 2);
                if (i == l.npos)
                    break;
                ++i;
                out += ' ';
            } else {
                out += l[i];
                if (l[i] == '"' || (l[i] == '\'' && starts_character(l, i)))
                    quote = l[i];
            }
        }
        std::string_view rest;
        if (directive(out, &rest) == "define") { // printed in another way
            size_t e = 0;
            while (e < rest.size() && is_word(rest[e]))
                ++e;
            return "#define " + std::string(rest.substr(0, e));
        }
        std::erase_if(out, [](unsigned char c) { return std::isspace(c); });
        return out;
    }

    void mark_undecided(bool twice)
    {
        for (auto& [n, excess] : undecided_)
            mark(*now_.lines, twice && n > excess ? n - excess : n);
        undecided_.clear();
    }

    void decide(bool twice)
    {
        twice_ = twice ? Twice::Yes : Twice::No;
        mark_undecided(twice);
        if (twice)
            n_ -= excess_;
        excess_ = 0;
    }

    // The line has text. Does its number have to be corrected?
    void compare(std::string_view l)
    {
        if (source_of_ != now_.file) {
            source_of_ = now_.file;
            source_.assign(1, {});
            std::string text;
            read_file(now_.file, text);
            for (size_t b = 0; b < text.size();) {
                const size_t e = std::min(text.find('\n', b), text.size());
                source_.push_back(without_spaces(std::string_view(text).substr(b, e - b)));
                b = e + 1;
            }
        }
        const std::string is = without_spaces(l);
        const bool plain = n_ < source_.size() && source_[n_] == is;
        const bool twice = n_ > excess_ && n_ - excess_ < source_.size() && source_[n_ - excess_] == is;
        if (plain != twice && !is.empty())
            decide(twice);
    }

    // What is open at the end of the line, a comment or a raw literal?
    void read_state(std::string_view l)
    {
        size_t i = 0;
        char quote = 0;
        for (;;) {
            if (!raw_.empty()) {
                const size_t e = l.find(raw_, i);
                if (e == l.npos) {
                    ++raw_lines_;
                    break;
                }
                i = e + raw_.size();
                raw_.clear();
            } else if (comment_) {
                const size_t e = l.find("*/", i);
                if (e == l.npos)
                    break;
                i = e + 2;
                comment_ = false;
            } else if (i >= l.size()) {
                break;
            } else if (quote) {
                if (l[i] == '\\')
                    ++i;
                else if (l[i] == quote)
                    quote = 0;
                ++i;
            } else if (const size_t open = l[i] == '"' ? raw_literal(l, i) : 0; open != 0) {
                raw_ = ")" + std::string(l.substr(i + 1, open - i - 1)) + "\"";
                i = open + 1;
            } else if (l[i] == '"' || (l[i] == '\'' && starts_character(l, i))) {
                quote = l[i++];
            } else if (l.substr(i, 2) == "//") {
                break;
            } else if (l.substr(i, 2) == "/*") {
                comment_ = true;
                i += 2;
            } else {
                ++i;
            }
        }
        if (!raw_.empty())
            return;
        if (now_.lines && twice_ == Twice::Yes)
            n_ -= std::min(n_, raw_lines_);
        else if (now_.lines && twice_ == Twice::Unknown)
            excess_ += raw_lines_;
        raw_lines_ = 0;
    }

    // R"x( gives where its ( is, and 0 if the " starts something else
    static size_t raw_literal(std::string_view l, size_t quote)
    {
        size_t b = quote;
        while (b > 0 && is_word(l[b - 1]))
            --b;
        const std::string_view w = l.substr(b, quote - b);
        if (w != "R" && w != "LR" && w != "uR" && w != "UR" && w != "u8R")
            return 0;
        const size_t open = l.find_first_of("( )\\\"\t", quote + 1);
        return open != l.npos && l[open] == '(' && open - quote <= 17 ? open : 0;
    }

    // cl.exe: #line 12 "path", and the marks that the copy of the project has.
    // Only the marks say which file it is, a #line of the project looks the same.
    bool from_cl(std::string_view l)
    {
        std::string file;
        int branch = 0;
        if (read_mark(l, file, branch)) {
            const std::string path = root_ + "/" + file;
            const Scan& s = scan_of(path);
            for (const Branch& b : s.branches)
                if (b.line == branch)
                    for (int own : b.own)
                        mark(files[file], size_t(own));
            files[file];
            return true; // a #line follows
        }
        if (l.size() < 9 || l.substr(0, 6) != "#line ")
            return false;
        const std::string as_gcc = "# " + std::string(l.substr(6));
        return marker(as_gcc);
    }

    // # 12 "path" 2 3
    bool marker(std::string_view l)
    {
        if (l.size() < 5 || l[0] != '#' || l[1] != ' ' || l[2] < '0' || l[2] > '9')
            return false;
        size_t i = 2, n = 0;
        while (i < l.size() && l[i] >= '0' && l[i] <= '9')
            n = n * 10 + size_t(l[i++] - '0');
        if (i + 1 >= l.size() || l[i] != ' ' || l[i + 1] != '"')
            return false;
        i += 2;
        std::string path;
        while (i < l.size() && l[i] != '"') {
            if (l[i] == '\\' && i + 1 < l.size()) {
                ++i;
                if (l[i] >= '0' && l[i] <= '7' && i + 2 < l.size()) {
                    path += char((l[i] - '0') * 64 + (l[i + 1] - '0') * 8 + (l[i + 2] - '0'));
                    i += 3;
                    continue;
                }
            }
            path += l[i++];
        }
        mark_undecided(false);
        excess_ = 0;
        const std::string_view flags = l.substr(std::min(i + 1, l.size()));
        if (command_->style == Style::Cl || really_in(path, flags.starts_with(" 1"), flags.starts_with(" 2"))) {
            auto [it, fresh] = places_.try_emplace(path);
            if (fresh)
                it->second = place(path);
            now_ = it->second;
        } else {
            now_ = {nullptr, now_.origin, {}};
        }
        n_ = n;
        comment_ = false;
        raw_.clear();
        raw_lines_ = 0;
        ++markers;
        // flag 2: back from an include, so the line above was an active #include
        if (now_.lines && n > 1 && l.find(" 2", i) != l.npos)
            mark(*now_.lines, n - 1);
        return true;
    }

    // A header can be made of others and say so with #line 1 "other.h". The text
    // is not that of other.h then, and its lines may be numbered in another way.
    // Only the markers for a real #include carry a flag.
    std::vector<std::string> open_; // files, the innermost at the end
    bool really_in(const std::string& path, bool enter, bool back)
    {
        if (path.empty() || path[0] == '<') {
            if (!enter)
                open_.resize(std::min<size_t>(1, open_.size()));
            return true;
        }
        if (enter || open_.empty()) {
            open_.push_back(path);
            return true;
        }
        if (back) {
            const auto at = std::find(open_.rbegin(), open_.rend(), path);
            open_.resize(at != open_.rend() ? size_t(open_.rend() - at) : std::max<size_t>(1, open_.size() - 1));
        }
        return path == open_.back() || real_path(*command_, path) == real_path(*command_, open_.back());
    }

    Place place(const std::string& path)
    {
        if (!path.empty() && path[0] == '<')
            return {nullptr, path.rfind("<command", 0) == 0 ? FromCommand : FromCompiler, {}};
        std::error_code ec;
        std::string s = real_path(*command_, path);
        if (!fs::is_regular_file(s, ec))
            return {nullptr, FromOutside, s};
        if (s == command_->empty)
            return {nullptr, FromCompiler, {}};
        if (!build_.empty() && s.rfind(build_ + "/", 0) == 0)
            return {nullptr, FromProject, s}; // generated, the folder can stand next to the project
        if (s.rfind(root_ + "/", 0) != 0)
            return {nullptr, FromOutside, s};
        return {&files[s.substr(root_.size() + 1)], FromProject, s};
    }

    // GCC leaves what stands in front of a skipped directive, spaces and comments, in front of the marker
    std::string_view behind_comments(std::string_view l) const
    {
        if (!raw_.empty()) // a marker ends it, whatever it was
            return l;
        for (bool open = comment_;;) {
            if (open) {
                const size_t e = l.find("*/");
                if (e == l.npos)
                    return {};
                l.remove_prefix(e + 2);
            }
            l.remove_prefix(std::min(l.find_first_not_of(" \t\r"), l.size()));
            open = l.starts_with("/*");
            if (!open)
                return l;
            l.remove_prefix(2);
        }
    }

    void line(std::string_view l)
    {
        const std::string_view text = behind_comments(l);
        if (command_->style == Style::Cl ? from_cl(l) : marker(text))
            return;
        size_t i = 0;
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t' || l[i] == '\r'))
            ++i;
        if (i < l.size()) {
            if (excess_ > 0 && now_.lines)
                compare(l);
            if (excess_ > 0 && now_.lines)
                undecided_.emplace_back(n_, excess_);
            else if (now_.lines)
                mark(*now_.lines, n_);
            if (raw_.empty() && text.starts_with("#")) {
                std::string_view rest;
                std::string_view d = directive(text, &rest);
                if (d == "pragma" && now_.lines)
                    if (const auto ids = identifiers(rest); ids.size() > 1 && ids[0] == "GCC" && (ids[1] == "target" || ids[1] == "optimize"))
                        target_pragma = true;
                if (d == "undef" && detailed_)
                    definitions[std::string(rest.substr(0, rest.find_first_of(" \t/")))] = {{}, now_.file, int(n_), true};
                if (d == "define") {
                    size_t k = 0;
                    while (k < rest.size() && is_word(rest[k]))
                        ++k;
                    const std::string name(rest.substr(0, k));
                    macros[name] |= now_.origin;
                    if (detailed_) {
                        while (k < rest.size() && rest[k] == ' ')
                            ++k;
                        std::string_view body = rest.substr(k);
                        body = body.substr(0, std::min(body.find("/*"), body.find("//")));
                        definitions[name] = {std::string(body), now_.file, int(n_), false};
                    }
                }
            }
        }
        read_state(l);
        ++n_;
        ++lines;
    }
};

// Clang does not print what -D and -U say.
void add_command_line(const std::vector<std::string>& args, OutputReader& r, bool definitions)
{
    std::map<std::string, std::optional<std::string>> last;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a.size() < 2 || a[0] != '-' || (a[1] != 'D' && a[1] != 'U'))
            continue;
        const std::string x = a.size() > 2 ? a.substr(2) : i + 1 < args.size() ? args[++i] : std::string();
        const size_t e = x.find('=');
        const std::string name = x.substr(0, std::min(e, x.find('(')));
        last[name] = a[1] == 'U' ? std::nullopt : std::optional<std::string>(e == x.npos ? "1" : x.substr(e + 1));
    }
    for (auto& [name, value] : last) {
        if (!value)
            continue;
        r.macros[name] |= FromCommand;
        if (definitions)
            r.definitions.try_emplace(name, Preprocessed::Definition{*value, {}, 0, false});
    }
}

// Clang leaves its own macros out with -fdirectives-only. They are the same for
// every file with the same switches, so few extra runs are needed.
// cl.exe names its own only when it is asked with /PD, at the end of the text.
void add_builtin(const Command& c, OutputReader& r, bool definitions)
{
    if (std::any_of(r.macros.begin(), r.macros.end(), [](auto& m) { return m.second & FromCompiler; }))
        return;
    std::vector<std::string> args;
    bool language = false;
    for (size_t i = 0; i < c.args.size(); ++i) {
        const std::string& a = c.args[i];
        if (c.style == Style::Cl && (starts(a, "-FI") || starts(a, "-Tc") || starts(a, "-Tp") || starts(a, "-external:I") || starts(a, "-AI") || starts(a, "-FU")))
            continue;
        if (a == "-D" || a == "-include" || a == "-imacros" || a == "-include-pch" || a == "-I" || a == "-isystem" || a == "-iquote" || a == "-MF")
            ++i;
        else if (a.rfind("-D", 0) != 0 && a.rfind("-I", 0) != 0 && real_path(c, a) != real_path(c, c.file))
            args.push_back(a);
        language |= a.rfind("-x", 0) == 0;
    }
    const std::string ext = fs::path(c.file).extension().string();
    if (c.style == Style::Cl) {
        std::erase_if(args, [](auto& a) { return a == "-TC" || a == "-TP" || a == "-Zc:preprocessor-"; });
        const bool plain = ext == ".c" ? std::find(c.args.begin(), c.args.end(), "-TP") == c.args.end() : std::find(c.args.begin(), c.args.end(), "-TC") != c.args.end();
        for (const std::string& a : {std::string("-nologo"), std::string("-E"), std::string("-PD"), std::string("-Zc:preprocessor"), std::string("-w"), (plain ? "-Tc" : "-Tp") + c.empty})
            args.push_back(a);
    } else if (!language)
        for (const char* a : {"-x", ext == ".c" ? "c" : ext == ".m" ? "objective-c" : ext == ".mm" ? "objective-c++" : ext == ".S" ? "assembler-with-cpp" : "c++"})
            args.push_back(a);
    if (c.style == Style::ClangCl)
        for (const char* a : {"-E", "-clang:-dM", "-w", "--", "NUL"})
            args.push_back(a);
    else if (c.style == Style::Gnu)
        for (const char* a : {"-E", "-dM", "-w", on_windows ? "NUL" : "/dev/null"})
            args.push_back(a);
    std::string key = c.dir;
    for (auto& a : args)
        key += '\n' + a;

    using Macros = std::map<std::string, std::string>;
    static std::mutex lock;
    static std::map<std::string, Macros> all;
    Macros found;
    bool known = false;
    {
        std::lock_guard l(lock);
        if (auto x = all.find(key); x != all.end())
            found = x->second, known = true;
    }
    if (!known) {
        std::string text;
        run_process(args, c.dir, [&](std::string_view s) { text += s; });
        std::istringstream in(text);
        for (std::string l; std::getline(in, l);)
            if (std::string_view rest; directive(l, &rest) == "define") {
                const size_t n = std::min(rest.find_first_of(" ("), rest.size());
                found.emplace(rest.substr(0, n), rest.substr(std::min(rest.find(' '), rest.size() - 1) + 1));
            }
        std::lock_guard l(lock);
        all[key] = found;
    }
    for (auto& [name, body] : found) {
        r.macros[name] |= FromCompiler;
        if (definitions)
            r.definitions.try_emplace(name, Preprocessed::Definition{body, {}, 0, false});
    }
}

// -fdirectives-only is not for every file. GCC does not expand __COUNTER__ in an
// #if then, takes the quotes in a comment with *\/ in it for the start of a
// string, and does not set the macros that #pragma GCC target brings. Such a
// file is read twice. The full preprocessor is always right about what it
// prints, but a branch with nothing in it but EMPTY_MACRO(x) leaves no trace.
// The second run has a wrong __COUNTER__ and shows those. It is believed where
// the first one is silent: no other arm of the chain was printed, and no
// condition of the chain asks for the counter.
void add_silent(Lines& printed, const Lines& other, const Scan& s)
{
    auto in = [](const Lines& l, int n) { return size_t(n) < l.size() && l[size_t(n)]; };
    std::vector<char> a(s.branches.size()), b(s.branches.size());
    std::map<int, bool> open; // by chain: nothing speaks against the second run
    for (size_t i = s.branches.size(); i-- > 0;) { // children come later
        const Branch& x = s.branches[i];
        for (int l : x.own) {
            a[i] |= char(in(printed, l));
            b[i] |= char(in(other, l));
        }
        if (x.parent >= 0) {
            a[size_t(x.parent)] |= a[i];
            b[size_t(x.parent)] |= b[i];
        }
        const bool fine = !a[i] && x.cond.find("__COUNTER__") == x.cond.npos;
        open.emplace(x.chain, true).first->second &= fine;
    }
    for (size_t i = 0; i < s.branches.size(); ++i) {
        const Branch& x = s.branches[i];
        if (a[i] || !b[i] || !open[x.chain] || (x.parent >= 0 && !a[size_t(x.parent)]))
            continue;
        a[i] = true;
        for (int l : x.own)
            if (in(other, l))
                mark(printed, size_t(l));
    }
}

std::string first_error(const std::string& text)
{
    std::string any;
    for (size_t b = 0; b < text.size();) {
        size_t e = std::min(text.find('\n', b), text.size());
        std::string l = text.substr(b, e - b);
        if (l.find("error:") != l.npos || l.find("error C") != l.npos || l.find("error D") != l.npos)
            return l.substr(0, 300);
        if (any.empty())
            any = l.substr(0, 300);
        b = e + 1;
    }
    return any.empty() ? "no message" : any;
}

} // namespace

void forget_sources()
{
    std::lock_guard l(scans_lock);
    scans.clear();
}

Preprocessed preprocess(const Command& c, const std::string& root, const std::string& build,
                        const std::vector<std::string>& extra, bool definitions)
{
    Preprocessed r;
    r.problem = c.problem;
    if (!r.problem.empty())
        return r;
    std::vector<std::string> args = c.args;
    args.insert(args.end(), extra.begin(), extra.end());
    std::optional<Scratch> made; // the copy can have links to real folders in it
    if (c.style == Style::Cl) {
        args.insert(args.end(), {"-nologo", "-E", "-d1PP", "-w"});
        const auto to = output_to(made.emplace().dir(), args);
        args.insert(args.end(), to.begin(), to.end());
    } else if (c.style == Style::ClangCl)
        args.insert(args.begin() + 1, {"-E", "-clang:-fdirectives-only", "-clang:-dD", "-clang:-dI", "-clang:-fno-use-line-directives", "-w"});
    else
        args.insert(args.end(), {"-E", "-fdirectives-only", "-dD", "-dI", "-w"});
    // assembly for GCC's old preprocessor, which does not know the other mode
    if (std::any_of(args.begin(), args.end(), [](auto& a) { return a.rfind("-traditional", 0) == 0; }))
        std::erase(args, "-fdirectives-only");
    OutputReader reader(c, root, build, definitions);
    ProcessResult p = run_process(args, c.dir, [&](std::string_view s) { reader.feed(s); });
    reader.finish();
    if ((p.status != 0 || reader.target_pragma) && std::find(args.begin(), args.end(), "-fdirectives-only") != args.end()) {
        std::vector<std::string> full = args;
        std::erase(full, "-fdirectives-only");
        OutputReader printed(c, root, build, definitions);
        ProcessResult q = run_process(full, c.dir, [&](std::string_view s) { printed.feed(s); });
        printed.finish();
        if (q.status == 0) {
            args.push_back("-D__COUNTER__=0");
            OutputReader other(c, root, build, false);
            const bool whole = run_process(args, c.dir, [&](std::string_view s) { other.feed(s); }).status == 0;
            other.finish();
            args.pop_back();
            for (auto& [f, l] : printed.files) // after an error the rest of a file can be taken for text
                if (auto x = other.files.find(f); whole && x != other.files.end())
                    add_silent(l, x->second, scan_of(root + "/" + f));
            reader = std::move(printed);
            p = std::move(q);
        }
    }
    if (p.status != 0)
        r.problem = first_error(p.errors);
    else if (reader.markers == 0)
        r.problem = "the compiler printed no line markers";
    for (auto& [original, copy] : c.copied) // nobody finds the copy later
        for (size_t at = 0; (at = r.problem.find(copy, at)) != r.problem.npos; at += original.size())
            r.problem.replace(at, copy.size(), original);
    add_command_line(args, reader, definitions);
    if (r.problem.empty())
        add_builtin(c, reader, definitions);
    r.lines = reader.lines;
    r.files = std::move(reader.files);
    r.macros = std::move(reader.macros);
    r.definitions = std::move(reader.definitions);
    return r;
}

std::string real_path(const Command& c, const std::string& file)
{
    std::error_code ec;
    std::string s = weakly_canonical_path(fs::path(c.dir) / file, ec);
    for (auto& [original, copy] : c.copied)
        if (s.rfind(copy + "/", 0) == 0)
            return original + s.substr(copy.size());
    return ec ? std::string() : s;
}

std::string build_folder(const std::string& database, const std::string& root)
{
    std::error_code ec;
    std::string build = weakly_canonical_path(fs::absolute(database), ec);
    build.resize(std::min(build.rfind('/'), build.size()));
    return build == root || (root + "/").rfind(build + "/", 0) == 0 ? std::string() : build;
}

void parallel(size_t count, unsigned threads, const std::function<void(size_t)>& work)
{
    std::atomic<size_t> next{0};
    std::exception_ptr wrong;
    std::mutex lock;
    auto loop = [&] {
        try {
            for (size_t i; (i = next++) < count;)
                work(i);
        } catch (...) { // for the caller, a thread has nobody above it
            std::lock_guard l(lock);
            wrong = std::current_exception();
            next = count;
        }
    };
    unsigned n = threads ? threads : std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> pool;
    try {
        for (unsigned t = 1; t < n && t < count; ++t)
            pool.emplace_back(loop);
    } catch (const std::system_error&) {
        // the system has no more of them, those that are there do the work
    }
    loop();
    for (auto& t : pool)
        t.join();
    if (wrong)
        std::rethrow_exception(wrong);
}
