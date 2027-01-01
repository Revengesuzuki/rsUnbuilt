// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "analyse.hpp"
#include "condition.hpp"
#include "record.hpp"
#include "scan.hpp"
#include "system.hpp"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

// NAME  # reason        or        path third_party/*  # reason
std::vector<Allowed> read_allow(const std::string& file)
{
    std::string text;
    if (!read_file(file, text))
        throw std::runtime_error("cannot read " + file);
    std::vector<Allowed> out;
    std::istringstream in(text);
    std::string l;
    auto trim = [](std::string s) {
        size_t b = s.find_first_not_of(" \t\r"), e = s.find_last_not_of(" \t\r");
        return b == s.npos ? std::string() : s.substr(b, e - b + 1);
    };
    for (int n = 1; std::getline(in, l); ++n) {
        l = trim(l);
        if (l.empty() || l[0] == '#')
            continue;
        size_t h = l.find('#');
        Allowed a;
        a.line = n;
        a.text = trim(l.substr(0, h));
        a.reason = h == l.npos ? "" : trim(l.substr(h + 1));
        if (a.reason.empty())
            throw std::runtime_error(file + ":" + std::to_string(n) + ": give a reason after '#'");
        if (a.text.rfind("path ", 0) == 0) {
            a.path = true;
            a.text = trim(a.text.substr(5));
        }
        out.push_back(a);
    }
    return out;
}

// HAS_BUILTIN(ctz) asks about HAS_BUILTIN, ctz is no macro.
std::string without_arguments(const std::string& cond)
{
    std::string out, word;
    for (size_t i = 0; i < cond.size(); ++i) {
        if (cond[i] == '(' && !word.empty() && word != "defined") {
            for (int depth = 0; i < cond.size(); ++i)
                if ((depth += cond[i] == '(' ? 1 : cond[i] == ')' ? -1 : 0) == 0)
                    break;
            word.clear();
            continue;
        }
        if (is_word(cond[i]))
            word += cond[i];
        else if (cond[i] != ' ' || (i + 1 < cond.size() && cond[i + 1] != '('))
            word.clear();
        out += cond[i];
    }
    return out;
}

// The arms that can be closed and share no name with another arm of their chain. They
// decide nothing about the others, and a chain can have thousands of them.
std::vector<char> alone_in_chain(const Scan& s)
{
    std::map<std::pair<int, std::string>, int> arms; // that have this name, by chain
    for (const Branch& x : s.branches) {
        const auto ids = identifiers(x.cond);
        for (auto& w : std::set<std::string>(ids.begin(), ids.end()))
            ++arms[{x.chain, w}];
    }
    std::vector<char> out;
    for (const Branch& x : s.branches) {
        const auto ids = identifiers(x.cond);
        out.push_back(x.kind != "else" && std::all_of(ids.begin(), ids.end(), [&](auto& w) { return arms[{x.chain, w}] == 1; }) && !solve(x, false).empty());
    }
    return out;
}

// #if A, #elif A && B: nothing opens the second arm. Unknown parts of a
// condition can be anything, and so can one with too many ways to go through.
bool dead(const Scan& s, const Branch& b, const std::vector<char>& alone)
{
    Ways all = {{}};
    for (const Branch& x : s.branches) {
        if (x.chain != b.chain || x.line > b.line || x.kind == "else" || (x.line != b.line && alone[size_t(&x - s.branches.data())]))
            continue;
        const Ways w = solve(x, x.line == b.line);
        if (w.size() >= most_ways)
            return false;
        all = both(all, w);
        if (all.size() >= most_ways || (!all.empty() && all[0].size() > 200)) // so long a chain takes for ever
            return false;
    }
    return all.empty();
}

// Would this branch stay closed in the job, whatever options are set? Either
// the compiler takes an earlier arm because of the platform, or the condition
// asks for another platform. The answer is the reason, or Option if it can open.
Kind closed_by(const Project& project, const Scan& s, size_t branch, const std::set<int>& entered, const Record& job)
{
    auto never = [&](const Need& n) { // __has_include and its like are no macros in GCC, so no record has them
        return !job.macros.count(n.name) && !holds(n, {}) && n.name.rfind("__has_", 0) != 0 && project.fixed(n.name, job.macros);
    };
    for (int i = int(branch); i >= 0; i = s.branches[size_t(i)].parent) {
        const Branch& b = s.branches[size_t(i)];
        if (entered.count(b.line))
            break;
        bool taken = false, open = false;
        for (const Branch& x : s.branches) {
            if (x.chain != b.chain || !entered.count(x.line))
                continue;
            const auto ids = identifiers(without_arguments(x.cond));
            if (x.line > b.line)
                open = true; // in another file of the job
            else
                taken = !ids.empty() && std::all_of(ids.begin(), ids.end(), [&](auto& w) { return project.fixed(w, job.macros); });
        }
        if (taken && !open)
            return Kind::Platform;
        if (b.kind == "else")
            continue;
        const Ways ways = solve(b, true);
        if (ways.empty())
            return Kind::Constant;
        if (std::all_of(ways.begin(), ways.end(), [&](auto& way) { return std::any_of(way.begin(), way.end(), never); }))
            return Kind::Platform;
    }
    return Kind::Option;
}

} // namespace

std::string plural(size_t n, const char* one, const char* many)
{
    return std::to_string(n) + " " + (n == 1 ? one : many ? many : (std::string(one) + "s").c_str());
}

Analysis analyse(const AnalysisInput& in)
{
    Analysis r;
    const std::string& root = in.root;
    if (!in.allow.empty())
        r.allow = read_allow(in.allow);
    else if (fs::exists(root + "/.rsunbuilt-allow"))
        r.allow = read_allow(root + "/.rsunbuilt-allow");

    std::vector<std::string> paths;
    for (auto& p : in.records) {
        if (!fs::is_directory(p)) {
            paths.push_back(p);
            continue;
        }
        for (auto& e : fs::recursive_directory_iterator(p))
            if (e.is_regular_file() && e.path().string().ends_with(".rsu.json"))
                paths.push_back(slashes(e.path()));
    }
    std::sort(paths.begin(), paths.end());

    std::vector<Record> records;
    std::set<std::string> jobs;
    for (auto& p : paths) {
        try {
            Record rec = read_record(p);
            if (!jobs.insert(rec.job).second)
                r.gaps.push_back(p + ": a second record for job " + rec.job);
            if (!rec.failures.empty())
                r.gaps.push_back(rec.job + ": " + plural(rec.failures.size(), "command") + " not recorded, first " + rec.failures[0].first + ": " + rec.failures[0].second);
            records.push_back(std::move(rec));
        } catch (const std::exception& e) {
            r.gaps.push_back(p + ": " + e.what());
        }
    }
    if (records.empty())
        r.gaps.push_back("no record was read");
    if (in.expect.size() == 1 && in.expect[0].find_first_not_of("0123456789") == std::string::npos) {
        const std::string& all = in.expect[0];
        const std::string number = all.substr(std::min(all.find_first_not_of('0'), all.size() - 1)); // 03
        if (std::to_string(jobs.size()) != number)
            r.gaps.push_back("expected " + number + (number == "1" ? " job" : " jobs") + ", got " + std::to_string(jobs.size()));
    } else {
        for (auto& e : in.expect)
            if (!jobs.count(e))
                r.gaps.push_back("no record from job " + e);
    }

    r.root = root;
    r.project.load(root);

    std::map<std::string, std::set<int>> entered;
    std::map<std::string, int> read_by, origins;
    std::set<std::string> generated, changed;
    for (auto& rec : records) {
        for (auto& [f, fr] : rec.files) {
            std::string text;
            auto h = r.project.hashes.find(f);
            if (h == r.project.hashes.end()) { // an extension the walk does not know, or a generated file
                if (!read_file(root + "/" + f, text)) {
                    std::error_code ec;
                    if (fs::exists(root + "/" + f, ec) && generated.count(f) == 0)
                        r.gaps.push_back(fs::is_directory(root + "/" + f, ec) ? rec.job + " names a folder as a file: " + f : "cannot read " + f);
                    generated.insert(f);
                    continue;
                }
                h = r.project.hashes.emplace(f, source_hash(text)).first;
                r.project.sources.emplace(f, scan_source(text));
            }
            if (h->second != fr.hash) {
                changed.insert(f);
                continue;
            }
            ++read_by[f];
            entered[f].insert(fr.entered.begin(), fr.entered.end());
        }
        for (auto& [m, bits] : rec.macros)
            origins[m] |= bits;
    }
    if (!changed.empty())
        r.gaps.push_back(plural(changed.size(), "file") + " changed between the records and this checkout, first " + *changed.begin());

    if (entered.empty() && r.gaps.empty())
        r.gaps.push_back("none of the files in the records is in this checkout, --root has to be the folder that record had");

    std::set<std::string> on, off;
    for (auto& [f, lines] : entered) {
        Scan& s = r.project.sources[f];
        for (Branch& b : s.branches)
            b.entered = lines.count(b.line) != 0;
        learn_states(s, on, off);
    }

    std::map<std::string, Finding> findings;
    for (auto& [f, lines] : entered) {
        const Scan& s = r.project.sources[f];
        bool skip_file = false;
        for (auto& a : r.allow)
            if (a.path && matches(a.text, f))
                a.used = skip_file = true;
        std::vector<char> alone;
        for (size_t i = 0; i < s.branches.size(); ++i) {
            const Branch& b = s.branches[i];
            ++r.branches;
            if (lines.count(b.line)) {
                ++r.built;
                continue;
            }
            if (b.own.empty())
                continue; // no code of its own, inner r.branches are judged alone
            if (s.line_directive && b.line > s.line_directive) {
                ++r.unproven;
                continue;
            }
            // report the outermost dead branch only
            bool inside = false;
            for (int p = b.parent; p >= 0 && !inside; p = s.branches[size_t(p)].parent)
                inside = !lines.count(s.branches[size_t(p)].line) && !s.branches[size_t(p)].own.empty();
            if (inside)
                continue;
            if (skip_file) {
                ++r.allowed_places;
                continue;
            }
            auto v = r.project.judge(s, i, origins, on, off);
            if (v.kind == Kind::Option && alone.empty())
                alone = alone_in_chain(s);
            if (v.kind == Kind::Option && dead(s, b, alone))
                v = {Kind::Constant, {}, false};
            if (v.kind == Kind::Option) {
                Kind why = Kind::Platform;
                for (auto& rec : records)
                    if (auto x = rec.files.find(f); x != rec.files.end() && why != Kind::Option)
                        why = closed_by(r.project, s, i, x->second.entered, rec);
                if (why != Kind::Option)
                    v = {why, {}, false};
            }
            Place place{f, b.line, b.end, "#" + b.kind + (b.cond.empty() ? "" : " " + b.cond), int(b.own.size()), read_by[f], i};
            for (const Branch& c : s.branches)
                if (c.line > b.line && c.end <= b.end)
                    place.code_lines += int(c.own.size());
            if (v.kind != Kind::Option) {
                r.others[v.kind].push_back(f + ":" + std::to_string(b.line) + "  " + place.text);
                continue;
            }
            Finding& g = findings[v.option + (v.off ? " off" : "")];
            g.option = v.option;
            g.off = v.off;
            g.places.push_back(place);
        }
    }

    for (auto& [name, g] : findings) {
        const Allowed* hit = nullptr;
        for (auto& a : r.allow)
            if (!a.path && a.text == name)
                a.used = true, hit = &a;
        if (hit)
            r.excused.emplace_back(name, hit->reason);
        else
            r.findings.emplace_back(name, g);
    }
    std::stable_sort(r.findings.begin(), r.findings.end(), [](auto& a, auto& b) { return a.second.code_lines() > b.second.code_lines(); });

    for (auto& [f, s] : r.project.sources) {
        std::string e = fs::path(f).extension().string();
        if ((e == ".c" || e == ".cc" || e == ".cpp" || e == ".cxx" || e == ".m" || e == ".mm") && !read_by.count(f) && !changed.count(f))
            r.unread.push_back(f);
    }

    r.origins = std::move(origins);
    r.records = records.size();
    r.files = entered.size();
    r.generated = generated.size();
    return r;
}
