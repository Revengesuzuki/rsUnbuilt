// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "record.hpp"
#include "compdb.hpp"
#include "json.hpp"
#include "process.hpp"
#include "scan.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;

namespace {

using Lines = std::vector<bool>;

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

int run_record(const RecordOptions& o)
{
    std::error_code ec;
    const std::string root = fs::canonical(o.root, ec).string();
    if (ec) {
        std::cerr << "rsunbuilt: no such folder: " << o.root << "\n";
        return 2;
    }
    fs::path db = o.build;
    if (fs::is_directory(db))
        db /= "compile_commands.json";

    std::vector<Command> commands;
    try {
        commands = load_commands(db.string());
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }
    std::string build = fs::weakly_canonical(fs::absolute(db)).parent_path().string();
    if (build == root || (root + "/").rfind(build + "/", 0) == 0)
        build.clear(); // built inside the source tree

    Record r;
    r.job = o.job;
    std::map<std::string, Lines> seen;
    std::unordered_map<std::string, int> macros;
    std::mutex m;
    std::atomic<size_t> next{0};

    auto work = [&] {
        for (size_t i; (i = next++) < commands.size();) {
            const Command& c = commands[i];
            if (c.skip) {
                std::lock_guard lock(m);
                r.skipped.push_back(c.file);
                continue;
            }
            std::string problem = c.problem;
            OutputReader reader(c.dir, root, build);
            if (problem.empty()) {
                ProcessResult p = run_process(c.args, c.dir, [&](std::string_view s) { reader.feed(s); });
                reader.finish();
                if (p.status != 0)
                    problem = first_error(p.errors);
                else if (reader.markers == 0)
                    problem = "the compiler printed no line markers";
            }
            std::lock_guard lock(m);
            ++r.commands;
            if (!problem.empty())
                r.failures.emplace_back(c.file, problem);
            // what a failed run printed before it stopped is still true
            for (auto& [f, l] : reader.files) {
                Lines& to = seen[f];
                if (to.size() < l.size())
                    to.resize(l.size());
                for (size_t k = 0; k < l.size(); ++k)
                    if (l[k])
                        to[k] = true;
            }
            for (auto& [name, origin] : reader.macros)
                macros[name] |= origin;
        }
    };
    unsigned n = o.threads ? o.threads : std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < n; ++t)
        pool.emplace_back(work);
    work();
    for (auto& t : pool)
        t.join();

    if (r.commands == 0)
        r.failures.emplace_back(db.string(), "no C or C++ command in this file");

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

    const std::string out = o.output.empty() ? r.job + ".rsu.json" : o.output;
    try {
        write_record(r, out);
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }
    std::cout << r.job << ": " << r.commands << (r.commands == 1 ? " command, " : " commands, ") << r.files.size() << (r.files.size() == 1 ? " project file" : " project files") << ", written to " << out << "\n";
    if (!r.skipped.empty())
        std::cout << "skipped " << r.skipped.size() << " commands that are not C or C++, first: " << r.skipped[0] << "\n";
    if (r.failures.empty())
        return 0;
    std::cerr << "INCOMPLETE: " << r.failures.size() << " commands could not be recorded\n";
    for (size_t i = 0; i < r.failures.size() && i < 5; ++i)
        std::cerr << "  " << r.failures[i].first << ": " << r.failures[i].second << "\n";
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
    r.commands = int(j["commands"].number);
    for (auto& s : j["skipped"].items)
        r.skipped.push_back(s.str);
    for (auto& e : j["failures"].items)
        r.failures.emplace_back(e["file"].str, e["error"].str);
    if (!j["complete"].boolean && r.failures.empty())
        r.failures.emplace_back(path, "marked as incomplete");
    for (auto& [name, v] : j["files"].fields) {
        FileRecord& fr = r.files[name];
        fr.hash = v["hash"].str;
        for (auto& l : v["entered"].items)
            fr.entered.insert(int(l.number));
    }
    for (auto& [name, v] : j["macros"].fields)
        r.macros[name] = int(v.number);
    return r;
}
