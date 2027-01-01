// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "mirror.hpp"
#include "msvc.hpp"
#include "scan.hpp"
#include "system.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

Mirror::Mirror(const std::string& root, const std::string& build, bool marks) : root_(root), build_(build), marks_(marks)
{
    lay_out();
    for (auto& [from, to] : folders_)
        copy(from, to);
    if (marks_)
        std::ofstream(folder_.dir() + "/rsunbuilt-empty.h");
}

Mirror::Mirror(const std::string& root, const std::string& build, Empty) : root_(root), build_(build)
{
    lay_out();
    fs::create_directories(folders_.back().second);
    if (folders_.size() > 1)
        copy(folders_[0].first, folders_[0].second);
}

void Mirror::lay_out()
{
    const std::string &root = root_, &build = build_;
    // a build folder inside the project is copied with it
    if (!build.empty() && build.rfind(root + "/", 0) != 0) {
        // side by side as they are, commands may lead from one to the other with ../
        const auto [r, b] = std::mismatch(root.begin(), root.end(), build.begin(), build.end());
        parent_ = root.substr(0, root.rfind('/', size_t(r - root.begin())));
        folders_.emplace_back(build, folder_.dir() + build.substr(parent_.size()));
        folders_.emplace_back(root, folder_.dir() + root.substr(parent_.size()));
    } else {
        folders_.emplace_back(root, folder_.dir() + "/root");
    }
}

// Can this file hold an #if? Any name can be included, so its size decides.
static bool may_have_branches(const std::string& file)
{
    static const std::set<std::string> others = {".o", ".obj", ".a", ".lib", ".so", ".dll", ".exe", ".pdb", ".ilk", ".pch", ".gch", ".ifc", ".png", ".jpg", ".zip", ".gz", ".json"};
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    return !ec && size > 0 && size < (16u << 20) && !others.count(fs::path(file).extension().string());
}

// GCC on Windows takes the real path of a file when that is shorter, and then looks
// for the headers next to the original. So what it may read is copied there.
static void stand_in(const std::string& original, const std::string& copy)
{
    if (!on_windows || !may_have_branches(original) || !copy_file(original, copy))
        link_or_copy(original, copy);
}

bool Mirror::stays_here(const std::string& copy) const
{
    std::error_code ec;
    const std::string folder = canonical_path(fs::path(copy).parent_path(), ec);
    return !ec && (folder + "/").rfind(folder_.dir() + "/", 0) == 0;
}

void Mirror::bring(const std::string& original) const
{
    const std::string to = twin(original);
    std::error_code ec;
    if (to.empty())
        return;
    fs::create_directories(fs::path(to).parent_path(), ec);
    if (ec || !stays_here(to) || fs::exists(fs::symlink_status(to, ec)))
        return;
    if (fs::is_directory(original, ec) && !is_link(original))
        copy(original, to);
    else if (const std::string target = canonical_path(original, ec); !ec)
        stand_in(target, to);
}

bool Mirror::write(const std::string& original, const std::string& text) const
{
    const std::string to = twin(original);
    std::error_code ec;
    if (to.empty() || !stays_here(to) || fs::is_directory(fs::symlink_status(to, ec)))
        return false;
    fs::remove(to, ec);
    std::ofstream out(to, std::ios::binary);
    out << text;
    out.close();
    return bool(out);
}

bool Mirror::put(const std::string& original, const std::string& text) const
{
    const std::string copy = twin(original);
    fs::remove(copy); // the link, or an earlier change
    std::ofstream out(copy, std::ios::binary);
    // the files of a build folder are not judged
    const bool ours = marks_ && original.starts_with(root_ + "/") && (build_.empty() || !original.starts_with(build_ + "/"));
    out << (ours ? with_marks(text, original.substr(root_.size() + 1)) : text);
    out.close();
    return bool(out);
}

void Mirror::put_back(const std::string& original) const
{
    std::string text;
    if (marks_ && may_have_branches(original) && read_file(original, text) && text.find("#") != text.npos) {
        put(original, text);
        return;
    }
    const std::string copy = twin(original);
    fs::remove(copy);
    stand_in(original, copy);
}

void Mirror::copy(const std::string& from, const std::string& to) const
{
    fs::create_directories(to);
    std::error_code ec;
    auto it = fs::recursive_directory_iterator(from, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string p = slashes(it->path());
        const std::string twin = to + p.substr(from.size());
        const bool link = is_link(it->path());
        if (link)
            it.disable_recursion_pending();
        if (it->is_directory(ec) && !link) {
            // no compiler reads .git, and the project may hold the folder for temporary files
            const std::string name = it->path().filename().string();
            if (name == ".git" || p == folder_.dir() || (name.starts_with("rsunbuilt-") && fs::exists(it->path() / ".rsunbuilt-lock", ec)))
                it.disable_recursion_pending();
            else
                fs::create_directory(twin);
        } else {
            const std::string target = canonical_path(p, ec);
            if (!ec) { // a link to something else in the project leads to its copy
                const std::string there = link ? this->twin(target) : std::string();
                if (!there.empty())
                    link_or_copy(there, twin);
                else if (it->is_regular_file(ec) && !link)
                    put_back(p);
                else
                    link_or_copy(target, twin);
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

bool Mirror::redefine(const std::string& file, int line, const std::string& macro, std::optional<Value> value)
{
    const std::string copy = twin(file);
    std::string text;
    if (copy.empty() || line < 1)
        return false;
    if (const auto x = changed_.find(file); x != changed_.end())
        text = x->second;
    else if (!read_file(file, text))
        return false;
    // behind a linked folder is no copy but the file itself
    if (!stays_here(copy))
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
    // a comment may start on this line and go on, but "src/*" is none
    std::string now = value ? "#define " + macro + " " + std::to_string(*value) : "";
    now += std::string(size_t(more), '\n');
    if (const Scan s = scan_source(text); old.find("/*") != old.npos && std::binary_search(s.inside.begin(), s.inside.end(), line + more + 1))
        now += " /*";
    text.replace(b, e - b, now);
    const bool done = put(file, text);
    changed_[file] = std::move(text);
    return done;
}

void Mirror::reset()
{
    for (auto& [f, text] : changed_)
        put_back(f);
    changed_.clear();
}

Command Mirror::inside(const Command& c) const
{
    Command r = c;
    auto same = [](char a, char b) { // A:\B is a:/b on Windows
        if (!on_windows)
            return a == b;
        return (a == '\\' ? '/' : std::tolower(static_cast<unsigned char>(a))) == (b == '\\' ? '/' : std::tolower(static_cast<unsigned char>(b)));
    };
    // -I/src starts with the project in /src, and -I/usr/src has it in the middle of another path.
    // On Windows a whole path starts with its drive, and /ID:/src with an option.
    auto middle = [](const std::string& s, size_t at) {
        while (!on_windows && at > 0 && std::string_view(" \t=,:;\"'<>|()[]{}").find(s[at - 1]) == std::string_view::npos)
            if (s[--at] == '/')
                return true;
        return false;
    };
    auto move = [&](std::string& s) {
        for (size_t i = 0; i < s.size();) {
            size_t n = 0;
            for (auto& [from, to] : folders_) {
                const size_t end = i + from.size();
                if (end <= s.size() && std::equal(from.begin(), from.end(), s.begin() + long(i), same) && (end == s.size() || !(is_word(s[end]) || s[end] == '-' || s[end] == '.' || s[end] == '+')) && !middle(s, i)) {
                    s.replace(i, from.size(), to);
                    n = to.size();
                    break;
                }
            }
            i += n ? n : 1;
        }
    };
    if (!parent_.empty() && r.dir == parent_)
        r.dir = folder_.dir();
    move(r.dir);
    for (size_t i = 1; i < r.args.size(); ++i) // the compiler stays where it is
        move(r.args[i]);
    r.copied = folders_;
    if (marks_)
        r.empty = folder_.dir() + "/rsunbuilt-empty.h";
    return r;
}
