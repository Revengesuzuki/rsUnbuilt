// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "preprocess.hpp"
#include "process.hpp"
#include "scan.hpp"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace {

void mark(Lines& l, size_t n)
{
    if (l.size() <= n)
        l.resize(n + 64);
    l[n] = true;
}

// Follows the line markers in preprocessed text and notes which project lines came through.
class OutputReader {
public:
    OutputReader(const Command& c, std::string root, std::string build, bool definitions)
        : command_(c), root_(std::move(root)), build_(std::move(build)), detailed_(definitions) {}

    std::map<std::string, Lines> files; // relative to root
    std::unordered_map<std::string, int> macros;
    std::map<std::string, Preprocessed::Definition> definitions;
    int markers = 0;
    size_t lines = 0;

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
    }

private:
    struct Place {
        Lines* lines = nullptr;
        int origin = FromOutside;
        std::string file;
    };

    const Command& command_;
    std::string root_, build_, rest_;
    bool detailed_;
    std::unordered_map<std::string, Place> places_;
    Place now_;
    size_t n_ = 0;

    // # 12 "path" 2 3
    bool marker(std::string_view l)
    {
        // gcc leaves the indentation of a skipped directive in front of it
        l.remove_prefix(std::min(l.find_first_not_of(" \t"), l.size()));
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
        auto [it, fresh] = places_.try_emplace(path);
        if (fresh)
            it->second = place(path);
        now_ = it->second;
        n_ = n;
        ++markers;
        // flag 2: back from an include, so the line above was an active #include
        if (now_.lines && n > 1 && l.find(" 2", i) != l.npos)
            mark(*now_.lines, n - 1);
        return true;
    }

    Place place(const std::string& path)
    {
        if (!path.empty() && path[0] == '<')
            return {nullptr, path.rfind("<command", 0) == 0 ? FromCommand : FromCompiler, {}};
        std::error_code ec;
        std::string s = real_path(command_, path);
        if (s.rfind(root_ + "/", 0) != 0 || !fs::is_regular_file(s, ec))
            return {nullptr, FromOutside, s};
        if (!build_.empty() && s.rfind(build_ + "/", 0) == 0)
            return {nullptr, FromProject, s}; // generated
        return {&files[s.substr(root_.size() + 1)], FromProject, s};
    }

    void line(std::string_view l)
    {
        if (marker(l))
            return;
        size_t i = 0;
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t' || l[i] == '\r'))
            ++i;
        if (i < l.size()) {
            if (now_.lines)
                mark(*now_.lines, n_);
            if (l[i] == '#') {
                std::string_view rest;
                std::string_view d = directive(l, &rest);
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
        ++n_;
        ++lines;
    }
};

std::string first_error(const std::string& text)
{
    std::string any;
    for (size_t b = 0; b < text.size();) {
        size_t e = std::min(text.find('\n', b), text.size());
        std::string l = text.substr(b, e - b);
        if (l.find("error:") != l.npos)
            return l.substr(0, 300);
        if (any.empty())
            any = l.substr(0, 300);
        b = e + 1;
    }
    return any.empty() ? "no message" : any;
}

} // namespace

Preprocessed preprocess(const Command& c, const std::string& root, const std::string& build,
                        const std::vector<std::string>& extra, bool definitions)
{
    Preprocessed r;
    r.problem = c.problem;
    if (!r.problem.empty())
        return r;
    std::vector<std::string> args = c.args;
    args.insert(args.end(), extra.begin(), extra.end());
    for (const char* a : {"-E", "-fdirectives-only", "-dD", "-dI", "-w"})
        args.push_back(a);
    OutputReader reader(c, root, build, definitions);
    ProcessResult p = run_process(args, c.dir, [&](std::string_view s) { reader.feed(s); });
    reader.finish();
    if (p.status != 0)
        r.problem = first_error(p.errors);
    else if (reader.markers == 0)
        r.problem = "the compiler printed no line markers";
    r.lines = reader.lines;
    r.files = std::move(reader.files);
    r.macros = std::move(reader.macros);
    r.definitions = std::move(reader.definitions);
    return r;
}

std::string real_path(const Command& c, const std::string& file)
{
    std::error_code ec;
    std::string s = fs::weakly_canonical(fs::path(c.dir) / file, ec).string();
    for (auto& [original, copy] : c.copied)
        if (s.rfind(copy + "/", 0) == 0)
            return original + s.substr(copy.size());
    return ec ? std::string() : s;
}

std::string build_folder(const std::string& database, const std::string& root)
{
    std::string build = fs::weakly_canonical(fs::absolute(database)).parent_path().string();
    return build == root || (root + "/").rfind(build + "/", 0) == 0 ? std::string() : build;
}

void parallel(size_t count, unsigned threads, const std::function<void(size_t)>& work)
{
    std::atomic<size_t> next{0};
    auto loop = [&] {
        for (size_t i; (i = next++) < count;)
            work(i);
    };
    unsigned n = threads ? threads : std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < n && t < count; ++t)
        pool.emplace_back(loop);
    loop();
    for (auto& t : pool)
        t.join();
}
