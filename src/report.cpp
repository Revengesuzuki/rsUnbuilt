// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "report.hpp"
#include "json.hpp"
#include "scan.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

std::set<std::string> read_baseline(const std::string& file)
{
    std::string text;
    if (!read_file(file, text))
        throw std::runtime_error("cannot read " + file);
    std::set<std::string> out;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' '))
            l.pop_back();
        if (!l.empty() && l[0] != '#')
            out.insert(l);
    }
    return out;
}

// :: commands of GitHub Actions
std::string annotation(const std::string& s)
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
    Analysis r;
    std::set<std::string> gone; // starts as the whole baseline
    try {
        r = analyse(o.input);
        if (!o.baseline.empty())
            gone = read_baseline(o.baseline);
        else if (o.write_baseline.empty() && fs::exists(o.input.root + "/.rsunbuilt-baseline"))
            gone = read_baseline(o.input.root + "/.rsunbuilt-baseline");
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }

    std::vector<std::pair<std::string, Finding>> fresh;
    std::vector<std::string> known;
    for (auto& [name, g] : r.findings) {
        if (gone.erase(name))
            known.push_back(name);
        else
            fresh.emplace_back(name, g);
    }
    if (!o.write_baseline.empty())
        fresh.clear(); // they go into the file, not on the screen

    for (auto& [name, g] : fresh) {
        std::cout << name << "  " << plural(g.places.size(), "branch", "branches") << ", " << plural(size_t(g.code_lines()), "line") << "\n";
        const size_t show = o.all ? g.places.size() : 5;
        for (size_t i = 0; i < g.places.size() && i < show; ++i) {
            auto& p = g.places[i];
            std::cout << "  " << p.file << ":" << p.line << "  " << p.text << "  (read by " << plural(size_t(p.jobs), "job") << ", entered by none)\n";
        }
        if (g.places.size() > show)
            std::cout << "  and " << g.places.size() - show << " more\n";
        const std::string first = g.option.substr(0, g.option.find(' '));
        const std::string where = r.project.declared(first);
        std::cout << (where.empty() ? "  " + first + " is not declared anywhere, it is only tested\n" : "  declared at " + where + "\n");
        if (o.github)
            std::cout << "::warning file=" << g.places[0].file << ",line=" << g.places[0].line << ",title=Never built: " << annotation(name)
                      << "::" << annotation("No recorded CI job compiled this branch: " + g.places[0].text) << "\n";
    }
    if (!fresh.empty())
        std::cout << "\n";

    std::cout << plural(r.records, "record") << ", " << plural(r.files, "file") << ", " << plural(r.branches, "branch", "branches") << ", " << r.built << " entered\n";
    for (auto& [k, v] : r.others) {
        std::cout << "not entered, " << kind_name(k) << ": " << v.size() << "\n";
        if (o.all)
            for (auto& x : v)
                std::cout << "  " << x << "\n";
    }
    if (r.unproven)
        std::cout << "NOT CHECKED: " << plural(r.unproven, "branch", "branches") << " after a #line directive\n";
    if (r.allowed_places)
        std::cout << "allowed by path: " << plural(r.allowed_places, "branch", "branches") << "\n";
    for (auto& [name, reason] : r.excused)
        std::cout << "allowed: " << name << " (" << reason << ")\n";
    if (!known.empty()) {
        std::cout << "in the baseline, still never built: " << known.size() << "\n";
        if (o.all)
            for (auto& n : known)
                std::cout << "  " << n << "\n";
    }
    if (r.gaps.empty())
        for (auto& n : gone)
            std::cout << "in the baseline, no longer found: " << n << "\n";
    for (auto& a : r.allow)
        if (!a.used)
            std::cout << "allow list line " << a.line << " matches nothing: " << a.text << "\n";
    if (!r.unread.empty()) {
        std::cout << "source files that no job compiled: " << r.unread.size() << "\n";
        if (o.all)
            for (auto& f : r.unread)
                std::cout << "  " << f << "\n";
    }
    if (r.generated)
        std::cout << "files in the records but not in this checkout, left out: " << r.generated << "\n";

    if (!o.json.empty()) {
        std::ofstream f(o.json, std::ios::binary);
        f << "{\n\"format\": 1,\n\"complete\": " << (r.gaps.empty() ? "true" : "false") << ",\n\"problems\": [";
        const char* sep = "";
        for (auto& g : r.gaps) {
            f << sep << "\n" << json_quote(g);
            sep = ",";
        }
        f << "],\n\"findings\": [";
        sep = "";
        for (auto& [name, g] : fresh) {
            f << sep << "\n{\"option\": " << json_quote(name) << ", \"declared\": " << json_quote(r.project.declared(g.option.substr(0, g.option.find(' ')))) << ", \"places\": [";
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

    if (!r.gaps.empty()) {
        std::cout << "INCOMPLETE, this is not a result:\n";
        for (auto& g : r.gaps)
            std::cout << "  " << g << "\n";
        if (o.github)
            std::cout << "::error title=rsUnbuilt::" << annotation("Records are incomplete: " + r.gaps[0]) << "\n";
        return 2;
    }
    if (!o.write_baseline.empty()) {
        std::ofstream f(o.write_baseline, std::ios::binary);
        f << "# Options that no CI job built when this file was written.\n"
             "# rsunbuilt report stays quiet about them and fails on new ones.\n"
             "# Delete a line when a job builds the option.\n";
        std::set<std::string> names;
        for (auto& [name, g] : r.findings)
            names.insert(name);
        for (auto& n : names)
            f << n << "\n";
        f.close();
        if (!f) {
            std::cerr << "rsunbuilt: cannot write " << o.write_baseline << "\n";
            return 2;
        }
        std::cout << plural(names.size(), "option") << " written to " << o.write_baseline << "\n";
        return 0;
    }
    const char* fresh_word = known.empty() ? "" : "new ";
    if (!fresh.empty()) {
        std::cout << plural(fresh.size(), (fresh_word + std::string("option")).c_str()) << " never built\n";
        return 1;
    }
    std::cout << "no " << fresh_word << "never-built option found\n";
    return 0;
}
