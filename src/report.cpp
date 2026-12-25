// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "report.hpp"
#include "classify.hpp"
#include "json.hpp"
#include "record.hpp"
#include "scan.hpp"

#include <algorithm>
#include <filesystem>
#include <fnmatch.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

struct Allowed {
    std::string text; // an option as the report prints it, or a path pattern
    std::string reason;
    int line = 0;
    bool path = false;
    bool used = false;
};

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

struct Place {
    std::string file;
    int line = 0;
    std::string text; // the directive as written
    int code_lines = 0;
    int jobs = 0; // that read the file
};

struct Finding {
    std::string option;
    bool off = false;
    std::vector<Place> places;
    int code_lines() const
    {
        int n = 0;
        for (auto& p : places)
            n += p.code_lines;
        return n;
    }
};

std::string plural(size_t n, const char* one, const char* many = nullptr)
{
    return std::to_string(n) + " " + (n == 1 ? one : many ? many : (std::string(one) + "s").c_str());
}

std::string annotation(std::string s)
{
    std::string out;
    for (char c : s) {
        if (c == '%') out += "%25";
        else if (c == '\n') out += "%0A";
        else if (c == '\r') out += "%0D";
        else out += c;
    }
    return out;
}

} // namespace

int run_report(const ReportOptions& o)
{
    std::error_code ec;
    const std::string root = fs::canonical(o.root, ec).string();
    if (ec) {
        std::cerr << "rsunbuilt: no such folder: " << o.root << "\n";
        return 2;
    }

    std::vector<Allowed> allow;
    try {
        std::string f = o.allow;
        if (f.empty() && fs::exists(root + "/.rsunbuilt-allow"))
            f = root + "/.rsunbuilt-allow";
        if (!f.empty())
            allow = read_allow(f);
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }

    std::vector<std::string> paths;
    for (auto& p : o.records) {
        if (!fs::is_directory(p)) {
            paths.push_back(p);
            continue;
        }
        for (auto& e : fs::recursive_directory_iterator(p))
            if (e.is_regular_file() && e.path().string().ends_with(".rsu.json"))
                paths.push_back(e.path().string());
    }
    std::sort(paths.begin(), paths.end());

    // every reason why the answer may be wrong
    std::vector<std::string> gaps;
    std::vector<Record> records;
    std::set<std::string> jobs;
    for (auto& p : paths) {
        try {
            Record r = read_record(p);
            if (!jobs.insert(r.job).second)
                gaps.push_back(p + ": a second record for job " + r.job);
            if (!r.failures.empty())
                gaps.push_back(r.job + ": " + plural(r.failures.size(), "command") + " not recorded, first " + r.failures[0].first + ": " + r.failures[0].second);
            records.push_back(std::move(r));
        } catch (const std::exception& e) {
            gaps.push_back(p + ": " + e.what());
        }
    }
    if (records.empty())
        gaps.push_back("no record was read");
    if (o.expect.size() == 1 && o.expect[0].find_first_not_of("0123456789") == std::string::npos) {
        if (std::to_string(jobs.size()) != o.expect[0])
            gaps.push_back("expected " + o.expect[0] + " jobs, got " + std::to_string(jobs.size()));
    } else {
        for (auto& e : o.expect)
            if (!jobs.count(e))
                gaps.push_back("no record from job " + e);
    }

    Project project;
    project.load(root);

    std::map<std::string, std::set<int>> entered;
    std::map<std::string, int> read_by, origins;
    std::set<std::string> generated, changed;
    for (auto& r : records) {
        for (auto& [f, fr] : r.files) {
            std::string text;
            auto h = project.hashes.find(f);
            if (h == project.hashes.end()) { // an extension the walk does not know, or a generated file
                if (!read_file(root + "/" + f, text)) {
                    generated.insert(f);
                    continue;
                }
                h = project.hashes.emplace(f, source_hash(text)).first;
                project.sources.emplace(f, scan_source(text));
            }
            if (h->second != fr.hash) {
                changed.insert(f);
                continue;
            }
            ++read_by[f];
            entered[f].insert(fr.entered.begin(), fr.entered.end());
        }
        for (auto& [m, bits] : r.macros)
            origins[m] |= bits;
    }
    if (!changed.empty())
        gaps.push_back(plural(changed.size(), "file") + " changed between the records and this checkout, first " + *changed.begin());

    std::set<std::string> on, off;
    for (auto& [f, lines] : entered) {
        Scan& s = project.sources[f];
        for (Branch& b : s.branches)
            b.entered = lines.count(b.line) != 0;
        learn_states(s, on, off);
    }

    size_t branches = 0, built = 0, unproven = 0, allowed_places = 0;
    std::map<Kind, std::vector<std::string>> others;
    std::map<std::string, Finding> findings;
    for (auto& [f, lines] : entered) {
        const Scan& s = project.sources[f];
        bool skip_file = false;
        for (auto& a : allow)
            if (a.path && fnmatch(a.text.c_str(), f.c_str(), 0) == 0)
                a.used = skip_file = true;
        for (size_t i = 0; i < s.branches.size(); ++i) {
            const Branch& b = s.branches[i];
            ++branches;
            if (lines.count(b.line)) {
                ++built;
                continue;
            }
            if (b.own.empty())
                continue; // no code of its own, inner branches are judged alone
            if (s.line_directive && b.line > s.line_directive) {
                ++unproven;
                continue;
            }
            // report the outermost dead branch only
            bool inside = false;
            for (int p = b.parent; p >= 0 && !inside; p = s.branches[size_t(p)].parent)
                inside = !lines.count(s.branches[size_t(p)].line) && !s.branches[size_t(p)].own.empty();
            if (inside)
                continue;
            if (skip_file) {
                ++allowed_places;
                continue;
            }
            auto v = project.judge(s, i, origins, on, off);
            Place place{f, b.line, "#" + b.kind + (b.cond.empty() ? "" : " " + b.cond), int(b.own.size()), read_by[f]};
            for (const Branch& c : s.branches)
                if (c.line > b.line && c.end <= b.end)
                    place.code_lines += int(c.own.size());
            if (v.kind != Kind::Option) {
                others[v.kind].push_back(f + ":" + std::to_string(b.line) + "  " + place.text);
                continue;
            }
            Finding& g = findings[v.option + (v.off ? " off" : "")];
            g.option = v.option;
            g.off = v.off;
            g.places.push_back(place);
        }
    }

    std::vector<std::pair<std::string, Finding>> list;
    std::vector<std::pair<std::string, const Allowed*>> excused;
    for (auto& [name, g] : findings) {
        const Allowed* hit = nullptr;
        for (auto& a : allow)
            if (!a.path && a.text == name)
                a.used = true, hit = &a;
        if (hit)
            excused.emplace_back(name, hit);
        else
            list.emplace_back(name, g);
    }
    std::stable_sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.second.code_lines() > b.second.code_lines(); });

    std::vector<std::string> unread;
    for (auto& [f, s] : project.sources) {
        std::string e = fs::path(f).extension().string();
        if ((e == ".c" || e == ".cc" || e == ".cpp" || e == ".cxx" || e == ".m" || e == ".mm") && !read_by.count(f) && !changed.count(f))
            unread.push_back(f);
    }

    for (auto& [name, g] : list) {
        std::cout << name << "  " << plural(g.places.size(), "branch", "branches") << ", " << plural(size_t(g.code_lines()), "line") << "\n";
        const size_t show = o.all ? g.places.size() : 5;
        for (size_t i = 0; i < g.places.size() && i < show; ++i) {
            auto& p = g.places[i];
            std::cout << "  " << p.file << ":" << p.line << "  " << p.text << "  (read by " << plural(size_t(p.jobs), "job") << ", entered by none)\n";
        }
        if (g.places.size() > show)
            std::cout << "  and " << g.places.size() - show << " more\n";
        const std::string first = g.option.substr(0, g.option.find(' '));
        const std::string where = project.declared(first);
        std::cout << (where.empty() ? "  " + first + " is not declared anywhere, it is only tested\n" : "  declared at " + where + "\n");
        if (o.github)
            std::cout << "::warning file=" << g.places[0].file << ",line=" << g.places[0].line << ",title=Never built: " << annotation(name)
                      << "::" << annotation("No recorded CI job compiled this branch: " + g.places[0].text) << "\n";
    }
    if (!list.empty())
        std::cout << "\n";

    std::cout << plural(records.size(), "record") << ", " << plural(entered.size(), "file") << ", " << plural(branches, "branch", "branches") << ", " << built << " entered\n";
    for (auto& [k, v] : others) {
        std::cout << "not entered, " << kind_name(k) << ": " << v.size() << "\n";
        if (o.all)
            for (auto& x : v)
                std::cout << "  " << x << "\n";
    }
    if (unproven)
        std::cout << "NOT CHECKED: " << plural(unproven, "branch", "branches") << " after a #line directive\n";
    if (allowed_places)
        std::cout << "allowed by path: " << plural(allowed_places, "branch", "branches") << "\n";
    for (auto& [name, a] : excused)
        std::cout << "allowed: " << name << " (" << a->reason << ")\n";
    for (auto& a : allow)
        if (!a.used)
            std::cout << "allow list line " << a.line << " matches nothing: " << a.text << "\n";
    if (!unread.empty()) {
        std::cout << "source files that no job compiled: " << unread.size() << "\n";
        if (o.all)
            for (auto& f : unread)
                std::cout << "  " << f << "\n";
    }
    if (!generated.empty())
        std::cout << "files in the records but not in this checkout, left out: " << generated.size() << "\n";

    if (!o.json.empty()) {
        std::ofstream f(o.json, std::ios::binary);
        f << "{\n\"format\": 1,\n\"complete\": " << (gaps.empty() ? "true" : "false") << ",\n\"problems\": [";
        const char* sep = "";
        for (auto& g : gaps) {
            f << sep << "\n" << json_quote(g);
            sep = ",";
        }
        f << "],\n\"findings\": [";
        sep = "";
        for (auto& [name, g] : list) {
            f << sep << "\n{\"option\": " << json_quote(name) << ", \"declared\": " << json_quote(project.declared(g.option.substr(0, g.option.find(' ')))) << ", \"places\": [";
            const char* s2 = "";
            for (auto& p : g.places) {
                f << s2 << "{\"file\": " << json_quote(p.file) << ", \"line\": " << p.line << ", \"directive\": " << json_quote(p.text)
                  << ", \"lines\": " << p.code_lines << ", \"read_by\": " << p.jobs << "}";
                s2 = ", ";
            }
            f << "]}";
            sep = ",";
        }
        f << "]\n}\n";
        f.close();
        if (!f) {
            std::cerr << "rsunbuilt: cannot write " << o.json << "\n";
            return 2;
        }
    }

    if (!gaps.empty()) {
        std::cout << "INCOMPLETE, this is not a result:\n";
        for (auto& g : gaps)
            std::cout << "  " << g << "\n";
        if (o.github)
            std::cout << "::error title=rsUnbuilt::" << annotation("Records are incomplete: " + gaps[0]) << "\n";
        return 2;
    }
    if (!list.empty()) {
        std::cout << plural(list.size(), "option") << " never built\n";
        return 1;
    }
    std::cout << "no never-built option found\n";
    return 0;
}
