// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "record.hpp"
#include "compdb.hpp"
#include "json.hpp"
#include "mirror.hpp"
#include "preprocess.hpp"
#include "scan.hpp"
#include "scratch.hpp"
#include "system.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace fs = std::filesystem;

int run_record(const RecordOptions& o)
{
    Scratch::clean_up_on_signals();
    std::error_code ec;
    const std::string root = canonical_path(o.root, ec);
    if (ec) {
        std::cerr << "rsunbuilt: no such folder: " << o.root << "\n";
        return 2;
    }
    const std::string out = o.output.empty() ? o.job + ".rsu.json" : o.output;
    if (!may_replace(out, "{\n\"format\":")) {
        std::cerr << "rsunbuilt: " << out << " is there and no record, it was left as it is\n";
        return 2;
    }
    fs::path db = o.build;
    if (fs::is_directory(db))
        db /= "compile_commands.json";

    std::unique_ptr<Scratch> crashes;
    std::vector<Command> commands;
    std::unique_ptr<Scratch> modules; // of Clang
    try {
        commands = load_commands(db.string(), [&] {
            if (!modules)
                modules = std::make_unique<Scratch>();
            return modules->dir();
        });
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }
    if (std::any_of(commands.begin(), commands.end(), [](auto& c) { return !c.args.empty() && (c.style == Style::ClangCl || is_clang(c.args)); }))
        crashes = Scratch::for_crashes();
    const std::string build = build_folder(db.string(), root);
    std::unique_ptr<Mirror> marked; // for cl.exe
    try {
        if (std::any_of(commands.begin(), commands.end(), [](auto& c) { return c.style == Style::Cl && !c.skip; }))
            marked = std::make_unique<Mirror>(root, build, true);
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: cannot copy the project into the folder for temporary files: " << e.what() << "\n";
        return 2;
    }

    Record r;
    r.job = o.job;
    std::map<std::string, Lines> seen;
    std::unordered_map<std::string, int> macros;
    std::mutex m;
    parallel(commands.size(), o.threads, [&](size_t i) {
        const Command& c = commands[i];
        if (c.skip) {
            std::lock_guard lock(m);
            r.skipped.push_back(c.file);
            return;
        }
        Preprocessed p = preprocess(c.style == Style::Cl ? marked->inside(c) : c, root, build);
        std::lock_guard lock(m);
        ++r.commands;
        if (!p.problem.empty())
            r.failures.emplace_back(c.file, p.problem);
        // what a failed run printed before it stopped is still true
        for (auto& [f, l] : p.files) {
            Lines& to = seen[f];
            if (to.size() < l.size())
                to.resize(l.size());
            for (size_t k = 0; k < l.size(); ++k)
                if (l[k])
                    to[k] = true;
        }
        for (auto& [name, origin] : p.macros)
            macros[name] |= origin;
    });

    if (r.commands == 0)
        r.failures.emplace_back(db.string(), "no C or C++ command in this file");

    else if (seen.empty() && r.failures.empty())
        r.failures.emplace_back(root, "the commands read no file in this folder, --root has to be the one with the sources");

    for (auto& [f, l] : seen) {
        std::string text;
        if (!read_file(root + "/" + f, text)) {
            r.failures.emplace_back(f, "cannot read the source file");
            continue;
        }
        Scan s = scan_source(text);
        mark_entered(s, l);
        FileRecord& fr = r.files[f];
        fr.hash = source_hash(text);
        for (const Branch& b : s.branches) {
            if (b.entered)
                fr.entered.insert(b.line);
            for (const std::string& w : identifiers(b.cond))
                if (auto it = macros.find(w); it != macros.end())
                    r.macros[w] |= it->second;
        }
    }
    std::sort(r.failures.begin(), r.failures.end());
    std::sort(r.skipped.begin(), r.skipped.end());

    marked.reset(); // whoever reads the output may stop early, and that ends this program
    modules.reset();
    crashes.reset();
    try {
        write_record(r, out);
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }
    std::cout << r.job << ": " << r.commands << (r.commands == 1 ? " command, " : " commands, ") << r.files.size() << (r.files.size() == 1 ? " project file" : " project files") << ", written to " << out << "\n";
    if (!r.skipped.empty())
        std::cout << "skipped " << r.skipped.size() << (r.skipped.size() == 1 ? " command that is" : " commands that are") << " not C or C++, first: " << r.skipped[0] << "\n";
    if (r.failures.empty())
        return 0;
    std::cerr << "INCOMPLETE: " << r.failures.size() << (r.failures.size() == 1 ? " command" : " commands") << " could not be recorded\n";
    for (size_t i = 0; i < r.failures.size() && i < 5; ++i)
        std::cerr << "  " << r.failures[i].first << ": " << r.failures[i].second << "\n";
    if (std::any_of(r.failures.begin(), r.failures.end(), [](auto& f) { return f.second.find("No such file") != f.second.npos || f.second.find("no such file") != f.second.npos || f.second.find("file not found") != f.second.npos; }))
        std::cerr << "Files are missing. Build the project first if it generates them.\n";
    const char* const folders = std::getenv("INCLUDE");
    if (on_windows && (!folders || !*folders) && std::any_of(r.failures.begin(), r.failures.end(), [](auto& f) { return f.second.find("C1083") != f.second.npos; }))
        std::cerr << "INCLUDE is not set. cl.exe finds its headers with it, a developer command prompt sets it.\n";
    return 2;
}

void write_record(const Record& r, const std::string& path)
{
    std::ofstream f(path, std::ios::binary);
    f << "{\n\"format\": 1,\n\"tool\": " << json_quote(RSU_VERSION) << ",\n\"job\": " << json_quote(r.job)
      << ",\n\"commands\": " << r.commands << ",\n\"skipped\": [";
    const char* sep = "";
    for (auto& s : r.skipped) {
        f << sep << "\n" << json_quote(s);
        sep = ",";
    }
    f << "],\n\"failures\": [";
    sep = "";
    for (auto& [file, why] : r.failures) {
        f << sep << "\n{\"file\": " << json_quote(file) << ", \"error\": " << json_quote(why) << "}";
        sep = ",";
    }
    f << "],\n\"files\": {";
    sep = "";
    for (auto& [name, fr] : r.files) {
        f << sep << "\n" << json_quote(name) << ": {\"hash\": \"" << fr.hash << "\", \"entered\": [";
        const char* s2 = "";
        for (int l : fr.entered) {
            f << s2 << l;
            s2 = ",";
        }
        f << "]}";
        sep = ",";
    }
    f << "},\n\"macros\": {";
    sep = "";
    for (auto& [name, bits] : r.macros) {
        f << sep << "\n" << json_quote(name) << ": " << bits;
        sep = ",";
    }
    // last on purpose: a cut-off file does not have it
    f << "},\n\"complete\": " << (r.failures.empty() ? "true" : "false") << "\n}\n";
    f.close();
    if (!f)
        throw std::runtime_error("cannot write " + path);
}

// Records come from other machines, so nothing in them is taken for granted.
static int whole(double d) { return d >= 0 && d <= 2147483647.0 ? int(d) : 0; }

static bool inside_project(const std::string& name)
{
    const fs::path p(name);
    return !name.empty() && !p.has_root_path() && std::find(p.begin(), p.end(), "..") == p.end();
}

Record read_record(const std::string& path)
{
    std::string text;
    if (!read_file(path, text))
        throw std::runtime_error("cannot read it");
    Json j = Json::parse(text);
    if (j.type != Json::Object || !j.has("format") || !j.has("complete") || !j.has("files") || !j.has("job"))
        throw std::runtime_error("not an rsunbuilt record");
    if (j["format"].number != 1)
        throw std::runtime_error("written by another version of rsunbuilt");
    Record r;
    r.path = path;
    r.job = j["job"].str;
    r.commands = whole(j["commands"].number);
    for (auto& s : j["skipped"].items)
        r.skipped.push_back(s.str);
    for (auto& e : j["failures"].items)
        r.failures.emplace_back(e["file"].str, e["error"].str);
    if (!j["complete"].boolean && r.failures.empty())
        r.failures.emplace_back(path, "marked as incomplete");
    for (auto& [name, v] : j["files"].fields) {
        if (!inside_project(name))
            throw std::runtime_error("names a file outside the project: " + name);
        FileRecord& fr = r.files[name];
        fr.hash = v["hash"].str;
        for (auto& l : v["entered"].items)
            fr.entered.insert(whole(l.number));
    }
    for (auto& [name, v] : j["macros"].fields)
        r.macros[name] = whole(v.number);
    return r;
}
