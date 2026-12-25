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
    OutputReader(std::string dir, std::string root, std::string build)
        : dir_(std::move(dir)), root_(std::move(root)), build_(std::move(build)) {}

    std::map<std::string, Lines> files; // relative to root
    std::unordered_map<std::string, int> macros;
    int markers = 0;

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
    };

    std::string dir_, root_, build_, rest_;
    std::unordered_map<std::string, Place> places_;
    Place now_;
    size_t n_ = 0;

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
            return {nullptr, path.rfind("<command", 0) == 0 ? FromCommand : FromCompiler};
        std::error_code ec;
        fs::path p = fs::weakly_canonical(fs::path(dir_) / path, ec);
        std::string s = p.string();
        if (ec || s.rfind(root_ + "/", 0) != 0 || !fs::is_regular_file(p, ec))
            return {nullptr, FromOutside};
        if (!build_.empty() && s.rfind(build_ + "/", 0) == 0)
            return {nullptr, FromProject}; // generated
        return {&files[s.substr(root_.size() + 1)], FromProject};
    }

    void line(std::string_view l)
    {
        if (!l.empty() && l[0] == '#' && marker(l))
            return;
        size_t i = 0;
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t' || l[i] == '\r'))
            ++i;
        if (i < l.size()) {
            if (now_.lines)
                mark(*now_.lines, n_);
            if (l[i] == '#') {
                std::string_view rest;
                if (directive(l, &rest) == "define") {
                    size_t k = 0;
                    while (k < rest.size() && is_word(rest[k]))
                        ++k;
                    macros[std::string(rest.substr(0, k))] |= now_.origin;
                }
            }
        }
        ++n_;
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
                        const std::vector<std::string>& extra)
{
    Preprocessed r;
    r.problem = c.problem;
    if (!r.problem.empty())
        return r;
    std::vector<std::string> args = c.args;
    args.insert(args.end(), extra.begin(), extra.end());
    for (const char* a : {"-E", "-fdirectives-only", "-dD", "-dI", "-w"})
        args.push_back(a);
    OutputReader reader(c.dir, root, build);
    ProcessResult p = run_process(args, c.dir, [&](std::string_view s) { reader.feed(s); });
    reader.finish();
    if (p.status != 0)
        r.problem = first_error(p.errors);
    else if (reader.markers == 0)
        r.problem = "the compiler printed no line markers";
    r.files = std::move(reader.files);
    r.macros = std::move(reader.macros);
    return r;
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
