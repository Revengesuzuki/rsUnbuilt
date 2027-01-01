// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "history.hpp"
#include "preprocess.hpp"
#include "process.hpp"
#include "scan.hpp"
#include "system.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

std::vector<std::string> split(const std::string& s, char by)
{
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string l; std::getline(in, l, by);)
        out.push_back(l);
    return out;
}

std::string first_line(const std::string& s)
{
    std::string l = s.substr(0, s.find('\n'));
    if (!l.empty() && l.back() == '\r')
        l.pop_back();
    return l;
}

} // namespace

// No hooks, no filters, no fetching, no lock in the repository. Nothing is written but our own index and our own copy of the files.
bool History::git(const std::vector<std::string>& args, std::string& out) const
{
    std::vector<std::string> all = {"git", "--no-pager", "--no-optional-locks", "--literal-pathspecs"};
    for (const std::string& c : {"core.hooksPath=" + own_->dir() + "/no-hooks", std::string("core.fsmonitor=false"), std::string("core.sparseCheckout=false"), std::string("core.splitIndex=false"),
                                 std::string("core.untrackedCache=false"), std::string("core.quotePath=false"), std::string("submodule.recurse=false"), std::string("protocol.allow=never"), std::string("gc.auto=0"),
                                 std::string("log.showSignature=false"), std::string("log.follow=false"), std::string("color.ui=false")})
        all.insert(all.end(), {"-c", c});
    for (const std::string& c : off_)
        all.insert(all.end(), {"-c", c});
    if (!dir_.empty())
        all.push_back("--git-dir=" + dir_);
    all.insert(all.end(), args.begin(), args.end());
    out.clear();
    const ProcessResult p = run_process(all, top_, [&](std::string_view s) { out += s; });
    if (p.status != 0)
        out = p.errors;
    return p.status == 0;
}

History::History(const std::string& root, const std::string& build) : top_(root), own_(std::make_unique<Scratch>())
{
    for (const char* n : {"GIT_DIR", "GIT_WORK_TREE", "GIT_PREFIX", "GIT_EXTERNAL_DIFF", "GIT_NAMESPACE"}) // set inside a hook
        remove_environment_variable(n);
    set_environment_variable("GIT_NO_LAZY_FETCH", "1");
    set_environment_variable("GIT_ALLOW_PROTOCOL", "none"); // older versions of git do not know the one above
    set_environment_variable("GIT_TERMINAL_PROMPT", "0");
    index_ = own_->dir() + "/index";
    std::string out;
    if (!git({"rev-parse", "--show-toplevel"}, out))
        throw std::runtime_error(first_line(out));
    std::error_code ec;
    const std::string top = canonical_path(first_line(out), ec);
    if (ec || (root + "/").rfind(top + "/", 0) != 0)
        throw std::runtime_error("git names another folder than the one of the project");
    if (!git({"rev-parse", "--absolute-git-dir"}, out))
        throw std::runtime_error(first_line(out));
    const std::string dir = slashes(fs::path(first_line(out)));
    if (!git({"rev-parse", "--is-shallow-repository"}, out))
        throw std::runtime_error(first_line(out));
    shallow_ = first_line(out) == "true";
    if (!git({"rev-parse", "--verify", "HEAD^{commit}"}, out))
        throw std::runtime_error("the repository has no commit");
    top_ = top;
    // what is not in git: before dir_ is set, this asks for the folder that the user has
    std::string others, modules;
    if (!git({"ls-files", "-z", "--others"}, others) || !git({"ls-files", "-z", "--stage"}, modules))
        throw std::runtime_error(first_line(others + modules));
    dir_ = dir;
    switch_off_programs();
    mirror_ = std::make_unique<Mirror>(top_, build, Mirror::Empty{});
    for (std::string f : split(others, '\0')) {
        if (!f.empty() && f.back() == '/') // a repository in this one
            f.pop_back();
        mirror_->bring(top_ + "/" + f);
    }
    for (const std::string& l : split(modules, '\0')) // 160000 id 0<tab>path
        if (l.rfind("160000 ", 0) == 0 && l.find('\t') != l.npos)
            mirror_->bring(top_ + "/" + l.substr(l.find('\t') + 1));
}

History::~History() = default;

// Filters and hooks can have any name in the configuration, so each is switched off by its own.
void History::switch_off_programs()
{
    std::string out;
    if (!git({"config", "--list", "--name-only", "-z"}, out))
        throw std::runtime_error(first_line(out));
    std::set<std::string> names;
    for (const std::string& key : split(out, '\0'))
        if (key.rfind("filter.", 0) == 0 || key.rfind("hook.", 0) == 0)
            names.insert(key.substr(0, key.rfind('.')));
    for (const std::string& n : names) {
        if (n.find('=') != n.npos) // -c would take it for the end of the name
            throw std::runtime_error("the git configuration has a filter or hook with = in its name: " + n);
        if (n.rfind("hook.", 0) == 0)
            off_.push_back(n + ".enabled=false");
        else
            for (const char* what : {".smudge=", ".clean=", ".process=", ".required=false"})
                off_.push_back(n + what);
    }
}

std::vector<Commit> History::log(std::vector<std::string> args, const std::set<std::string>& files) const
{
    args.insert(args.begin(), {"log", "-z", "--no-show-signature", "--no-ext-diff", "--no-textconv", "--date=short", "--format=%H%x09%cd%x09%P%x09%s"});
    size_t size = 0;
    for (auto& f : files)
        size += f.size() + 3;
    args.push_back("--");
    if (size < 24000) // longer command lines are not possible everywhere, then all commits are asked for
        args.insert(args.end(), files.begin(), files.end());
    std::string out;
    std::vector<Commit> all;
    if (!git(args, out))
        return all;
    for (const std::string& l : split(out, '\0')) {
        const size_t a = l.find('\t'), b = l.find('\t', a + 1), c = l.find('\t', b + 1);
        if (a == l.npos || b == l.npos || c == l.npos)
            continue;
        Commit x{l.substr(0, a), l.substr(a + 1, b - a - 1), l.substr(c + 1), {}};
        for (auto& p : split(l.substr(b + 1, c - b - 1), ' '))
            if (!p.empty())
                x.parents.push_back(p);
        all.push_back(std::move(x));
    }
    return all;
}

Commit History::commit(const std::string& id) const
{
    const auto one = log({"-1", id}, {});
    return one.empty() ? Commit{} : one[0];
}

std::vector<Commit> History::before(const std::string& id, const std::set<std::string>& files, const std::string& without) const
{
    std::vector<std::string> args = {"--first-parent", id};
    if (!without.empty())
        args.push_back("^" + without);
    return log(args, files);
}

std::string History::earlier_name(const Commit& c, const std::string& file) const
{
    for (const bool copies : {false, true}) {
        std::vector<std::string> args = {"diff-tree", "-r", "-z", "-M", "--diff-filter=RC", "--name-status"};
        if (copies)
            args.push_back("--find-copies-harder");
        std::string out;
        if (c.parents.empty() || !git((args.insert(args.end(), {c.parents[0], c.id}), args), out))
            return {};
        const auto parts = split(out, '\0'); // R095, old name, new name
        for (size_t i = 0; i + 2 < parts.size(); i += 3)
            if (parts[i + 2] == file)
                return parts[i + 1];
    }
    return {};
}

Commit History::took_away(const std::string& id, const std::string& word, const std::set<std::string>& files) const
{
    int looked = 0;
    for (const Commit& c : log({"--no-merges", "-S" + word, id}, files)) {
        if (++looked > 20)
            break;
        std::vector<std::string> args = {"show", "--format=", "--no-show-signature", "--no-ext-diff", "--no-textconv", "-U0", c.id, "--"};
        args.insert(args.end(), files.begin(), files.end());
        std::string out;
        if (!git(args, out))
            break;
        int lines = 0;
        for (const std::string& l : split(out, '\n')) {
            if (l.size() < 2 || (l[0] != '+' && l[0] != '-') || l.rfind("+++ ", 0) == 0 || l.rfind("--- ", 0) == 0)
                continue;
            const auto words = identifiers(std::string_view(l).substr(1));
            if (std::find(words.begin(), words.end(), word) != words.end())
                lines += l[0] == '-' ? 1 : -1;
        }
        if (lines > 0)
            return c;
    }
    return {};
}

bool History::go_to(const std::string& id)
{
    if (id == now_)
        return true;
    std::string out;
    set_environment_variable("GIT_INDEX_FILE", index_);
    const bool good = git({"--work-tree=" + mirror_->place(top_), "read-tree", "--reset", "-u", id}, out);
    remove_environment_variable("GIT_INDEX_FILE");
    now_ = good ? id : std::string();
    forget_sources();
    return good;
}
