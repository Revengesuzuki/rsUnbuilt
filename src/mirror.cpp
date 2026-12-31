// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "mirror.hpp"
#include "process.hpp"
#include "scan.hpp"

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

std::mutex lock;
std::set<std::string> alive; // folders to remove

void forget(const std::string& dir)
{
    std::error_code ec;
    fs::remove_all(dir, ec); // removes links, not what they lead to
    std::lock_guard l(lock);
    alive.erase(dir);
}

} // namespace

void Mirror::clean_up_on_signals()
{
    static sigset_t set;
    sigemptyset(&set);
    for (int s : {SIGINT, SIGTERM, SIGHUP, SIGQUIT}) {
        struct sigaction now {};
        if (sigaction(s, nullptr, &now) != 0 || now.sa_handler != SIG_IGN) // nohup
            sigaddset(&set, s);
    }
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    std::thread([] {
        int s = 0;
        sigwait(&set, &s);
        stop_processes();
        std::lock_guard l(lock);
        std::error_code ec;
        for (int again = 0; again < 3; ++again) // another thread may still be adding links
            for (auto& d : alive)
                fs::remove_all(d, ec);
        _exit(128 + s);
    }).detach();
}

Mirror::Mirror(const std::string& root, const std::string& build)
{
    std::string t = (fs::canonical(fs::temp_directory_path()) / "rsunbuilt-XXXXXX").string();
    {
        std::lock_guard l(lock);
        if (!mkdtemp(t.data()))
            throw std::runtime_error("cannot make a folder for temporary files");
        alive.insert(t);
    }
    dir_ = t;
    try {
        // a build folder inside the project is copied with it
        if (!build.empty() && build.rfind(root + "/", 0) != 0) {
            // side by side as they are, commands may lead from one to the other with ../
            const auto [r, b] = std::mismatch(root.begin(), root.end(), build.begin(), build.end());
            parent_ = root.substr(0, root.rfind('/', size_t(r - root.begin())));
            folders_.emplace_back(build, dir_ + build.substr(parent_.size()));
            folders_.emplace_back(root, dir_ + root.substr(parent_.size()));
        } else {
            folders_.emplace_back(root, dir_ + "/root");
        }
        for (auto& [from, to] : folders_)
            copy(from, to);
    } catch (...) {
        forget(dir_);
        throw;
    }
}

Mirror::~Mirror()
{
    forget(dir_);
}

void Mirror::copy(const std::string& from, const std::string& to) const
{
    fs::create_directories(to);
    std::error_code ec;
    auto it = fs::recursive_directory_iterator(from, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string p = it->path().string();
        const std::string twin = to + p.substr(from.size());
        if (it->is_directory(ec) && !it->is_symlink(ec)) {
            // no compiler reads .git, and the project may hold the folder for temporary files
            if (it->path().filename() == ".git" || p == dir_)
                it.disable_recursion_pending();
            else
                fs::create_directory(twin);
        } else {
            const fs::path target = fs::canonical(p, ec);
            if (!ec) { // a link to something else in the project leads to its copy
                const std::string there = it->is_symlink() ? this->twin(target.string()) : std::string();
                fs::create_symlink(there.empty() ? target.string() : there, twin);
            }
            ec.clear();
        }
    }
}

std::string Mirror::twin(const std::string& path) const
{
    for (auto& [from, to] : folders_)
        if (path.rfind(from + "/", 0) == 0)
            return to + path.substr(from.size());
    return {};
}

bool Mirror::redefine(const std::string& file, int line, const std::string& macro, std::optional<long> value)
{
    const std::string copy = twin(file);
    std::string text;
    if (copy.empty() || line < 1 || !read_file(copy, text))
        return false;
    // behind a linked folder is no copy but the file itself
    std::error_code ec;
    if (const std::string folder = fs::canonical(fs::path(copy).parent_path(), ec).string(); ec || (folder + "/").rfind(dir_ + "/", 0) != 0)
        return false;
    size_t b = 0;
    for (int n = 1; n < line && b != text.npos; ++n)
        if ((b = text.find('\n', b)) != text.npos)
            ++b;
    if (b == text.npos || b >= text.size())
        return false;
    size_t e = b;
    int more = 0; // continuation lines, kept as empty ones so that later lines keep their numbers
    for (;;) {
        e = std::min(text.find('\n', e), text.size());
        size_t last = e;
        while (last > b && text[last - 1] == '\r')
            --last;
        if (last == b || text[last - 1] != '\\' || e == text.size())
            break;
        ++e, ++more;
    }
    std::string_view rest;
    const std::string old = text.substr(b, e - b);
    const std::string_view d = directive(old, &rest);
    if ((d != "define" && d != "undef") || rest.rfind(macro, 0) != 0 || (rest.size() > macro.size() && (is_word(rest[macro.size()]) || rest[macro.size()] == '(')))
        return false;
    // a comment may start on this line and go on
    const size_t open = old.rfind("/*");
    std::string now = value ? "#define " + macro + " " + std::to_string(*value) : "";
    if (open != old.npos && old.find("*/", open) == old.npos)
        now += " " + old.substr(open);
    else
        now += std::string(size_t(more), '\n');
    text.replace(b, e - b, now);
    fs::remove(copy); // the link, or an earlier change
    std::ofstream out(copy, std::ios::binary);
    out << text;
    out.close();
    if (std::find(changed_.begin(), changed_.end(), file) == changed_.end())
        changed_.push_back(file);
    return bool(out);
}

void Mirror::reset()
{
    for (auto& f : changed_) {
        const std::string copy = twin(f);
        fs::remove(copy);
        fs::create_symlink(f, copy);
    }
    changed_.clear();
}

Command Mirror::inside(const Command& c) const
{
    Command r = c;
    auto move = [&](std::string& s) {
        for (size_t i = 0; i < s.size();) {
            size_t n = 0;
            for (auto& [from, to] : folders_) {
                const size_t end = i + from.size();
                if (s.compare(i, from.size(), from) == 0 && (end == s.size() || !(is_word(s[end]) || s[end] == '-' || s[end] == '.'))) {
                    s.replace(i, from.size(), to);
                    n = to.size();
                    break;
                }
            }
            i += n ? n : 1;
        }
    };
    if (!parent_.empty() && r.dir == parent_)
        r.dir = dir_;
    move(r.dir);
    for (size_t i = 1; i < r.args.size(); ++i) // the compiler stays where it is
        move(r.args[i]);
    r.copied = folders_;
    return r;
}
