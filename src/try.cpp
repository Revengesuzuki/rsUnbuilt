// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "try.hpp"
#include "compdb.hpp"
#include "preprocess.hpp"
#include "process.hpp"
#include "scan.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

enum class State { Broken, Refused, Elsewhere, NotEntered, Compiles, NoCommand };

struct Attempt {
    State state = State::NoCommand;
    std::string flags;
    std::vector<std::string> errors;
    size_t entered = 0, wanted = 0, commands = 0;
};

std::vector<std::string> split_names(const std::string& option)
{
    std::vector<std::string> out;
    std::istringstream in(option);
    for (std::string w; in >> w;)
        if (w != "+")
            out.push_back(w);
    return out;
}

// The error text without the lines around it. Empty when the file compiles.
std::vector<CompilerError> compile(const Command& c, const std::vector<std::string>& flags, const std::string& root)
{
    std::vector<std::string> args = c.args;
    args.insert(args.end(), flags.begin(), flags.end());
    for (const char* a : {"-fsyntax-only", "-w", "-fdiagnostics-color=never", "-fmax-errors=0"})
        args.push_back(a);
    ProcessResult p = run_process(args, c.dir, [](std::string_view) {});
    std::vector<CompilerError> out;
    if (p.status == 0)
        return out;
    std::istringstream in(p.errors);
    std::string first;
    for (std::string l; std::getline(in, l);) {
        CompilerError e;
        if (parse_error(l, e)) {
            std::error_code ec;
            std::string f = fs::weakly_canonical(fs::path(c.dir) / e.file, ec).string();
            e.file = f.rfind(root + "/", 0) == 0 ? f.substr(root.size() + 1) : f;
            out.push_back(e);
        } else if (first.empty() && l.find("error") != l.npos) {
            first = l;
        }
    }
    if (out.empty())
        out.push_back({c.file, 0, first.empty() ? "the compiler failed without a message" : first});
    return out;
}

bool seen_inside(const std::map<std::string, Lines>& files, const Place& p, const Scan& s)
{
    auto it = files.find(p.file);
    if (it == files.end())
        return false;
    for (const Branch& b : s.branches)
        if (b.line >= p.line && b.end <= p.end)
            for (int l : b.own)
                if (size_t(l) < it->second.size() && it->second[size_t(l)])
                    return true;
    return false;
}

} // namespace

bool parse_error(const std::string& l, CompilerError& e)
{
    size_t at = l.find(": error: "), skip = 9;
    if (size_t f = l.find(": fatal error: "); f < at)
        at = f, skip = 15;
    if (at == l.npos)
        return false;
    // file:line:column, the file may hold colons itself
    size_t col = l.rfind(':', at - 1);
    if (at == 0 || col == l.npos || col == 0)
        return false;
    size_t line = l.rfind(':', col - 1);
    if (line == l.npos)
        return false;
    const std::string n = l.substr(line + 1, col - line - 1);
    if (n.empty() || n.size() > 9 || !std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isdigit(c); }))
        return false;
    e = {l.substr(0, line), std::stoi(n), l.substr(at + skip)};
    return true;
}

int run_try(const TryOptions& o)
{
    const std::string& root = o.input.root;
    Analysis r;
    std::vector<Command> commands;
    fs::path db = o.build;
    if (fs::is_directory(db))
        db /= "compile_commands.json";
    try {
        r = analyse(o.input);
        commands = load_commands(db.string());
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }
    for (const std::string& n : o.only)
        if (std::none_of(r.findings.begin(), r.findings.end(), [&](auto& f) { return f.first == n; }))
            r.gaps.push_back(n + " is not among the never-built options of these records");
    if (!r.gaps.empty()) {
        std::cerr << "INCOMPLETE, nothing was tried:\n";
        for (auto& g : r.gaps)
            std::cerr << "  " << g << "\n";
        return 2;
    }

    // which command reads which file, and does it compile as it is
    const std::string build = build_folder(db.string(), root);
    commands.erase(std::remove_if(commands.begin(), commands.end(), [](const Command& c) { return c.skip; }), commands.end());
    std::set<std::string> wanted;
    for (auto& [name, g] : r.findings)
        for (auto& p : g.places)
            wanted.insert(p.file);
    std::vector<std::vector<std::string>> reads(commands.size());
    std::vector<std::string> problems(commands.size());
    parallel(commands.size(), o.threads, [&](size_t i) {
        Preprocessed p = preprocess(commands[i], root, build);
        problems[i] = p.problem;
        for (auto& [f, l] : p.files)
            if (wanted.count(f))
                reads[i].push_back(f);
        if (problems[i].empty() && !reads[i].empty())
            if (auto e = compile(commands[i], {}, root); !e.empty())
                problems[i] = e[0].file + ":" + std::to_string(e[0].line) + ": " + e[0].text;
    });
    size_t bad = 0;
    for (size_t i = 0; i < commands.size(); ++i)
        if (!problems[i].empty()) {
            if (bad++ == 0)
                std::cerr << "INCOMPLETE, some files do not compile before any option is changed.\n"
                             "Build the project first, it may generate headers.\n";
            if (bad <= 5)
                std::cerr << "  " << commands[i].file << ": " << problems[i] << "\n";
        }

    std::vector<Attempt> results(r.findings.size());
    parallel(r.findings.size(), o.threads, [&](size_t k) {
        const auto& [name, g] = r.findings[k];
        Attempt& best = results[k];
        if (!o.only.empty() && std::find(o.only.begin(), o.only.end(), name) == o.only.end())
            return;
        // a few commands that together read every place
        std::vector<size_t> chosen;
        for (auto& p : g.places) {
            auto has = [&](size_t i) { return problems[i].empty() && std::find(reads[i].begin(), reads[i].end(), p.file) != reads[i].end(); };
            if (std::any_of(chosen.begin(), chosen.end(), has))
                continue;
            size_t pick = commands.size();
            for (size_t i = 0; i < commands.size(); ++i)
                if (has(i) && (pick == commands.size() || commands[i].file.ends_with(p.file)))
                    pick = i;
            if (pick < commands.size())
                chosen.push_back(pick);
        }
        if (chosen.empty())
            return;

        std::vector<std::vector<std::string>> ways(g.off ? 2 : 1);
        for (auto& n : split_names(g.option)) {
            if (g.off) {
                ways[0].push_back("-U" + n);
                ways[1].push_back("-D" + n + "=0");
            } else {
                ways[0].push_back("-D" + n);
            }
        }
        for (auto& flags : ways) {
            Attempt a;
            a.commands = chosen.size();
            a.wanted = g.places.size();
            for (auto& f : flags)
                a.flags += (a.flags.empty() ? "" : " ") + f;
            std::set<const Place*> entered;
            std::vector<std::string> inside, refused, outside;
            for (size_t i : chosen) {
                Preprocessed p = preprocess(commands[i], root, build, flags);
                bool here = false;
                for (auto& pl : g.places)
                    if (seen_inside(p.files, pl, r.project.sources.at(pl.file)))
                        entered.insert(&pl), here = true;
                for (auto& e : compile(commands[i], flags, root)) {
                    std::string text = e.file + (e.line ? ":" + std::to_string(e.line) : "") + ": " + e.text;
                    bool in = false;
                    for (auto& pl : g.places)
                        in |= pl.file == e.file && pl.line < e.line && e.line <= pl.end;
                    const bool asks = e.text.rfind("#error", 0) == 0 || e.text.find("No such file") != e.text.npos || e.text.find("file not found") != e.text.npos
                        || e.text.rfind("#include expects", 0) == 0 || (e.text.rfind("expected ", 0) == 0 && e.text.find("FILENAME") != e.text.npos);
                    auto& to = asks ? refused : in ? inside : outside;
                    if ((here || in || asks) && std::find(to.begin(), to.end(), text) == to.end())
                        to.push_back(text);
                }
            }
            a.entered = entered.size();
            if (!inside.empty()) a.state = State::Broken, a.errors = inside;
            else if (!refused.empty()) a.state = State::Refused, a.errors = refused;
            else if (!outside.empty()) a.state = State::Elsewhere, a.errors = outside;
            else a.state = entered.empty() ? State::NotEntered : State::Compiles;
            best = a;
            if (a.state != State::NotEntered)
                break;
        }
    });

    size_t count[6] = {};
    for (auto& a : results)
        if (a.commands)
            ++count[size_t(a.state)];
    auto section = [&](State s, const char* title, size_t show) {
        if (!count[size_t(s)])
            return;
        std::cout << title << ": " << count[size_t(s)] << "\n";
        for (size_t k = 0; k < results.size(); ++k) {
            const Attempt& a = results[k];
            if (!a.commands || a.state != s)
                continue;
            std::cout << "  " << r.findings[k].first << "  (" << a.flags;
            if (s != State::NotEntered)
                std::cout << ", entered " << a.entered << " of " << a.wanted;
            std::cout << ")\n";
            for (size_t i = 0; i < a.errors.size() && i < show; ++i)
                std::cout << "    " << a.errors[i] << "\n";
            if (show && a.errors.size() > show)
                std::cout << "    and " << a.errors.size() - show << " more\n";
        }
    };
    section(State::Broken, "DOES NOT COMPILE, errors inside code that no job builds", 5);
    section(State::Refused, "asks for something else, a header, a value or an #error", 1);
    section(State::Elsewhere, "errors in other code, may need more options or a value", 1);
    section(State::NotEntered, "NOT TRIED, this switch does not lead into the branch", 0);
    section(State::Compiles, "compiles", 0);
    size_t none = 0;
    for (size_t k = 0; k < results.size(); ++k)
        none += !results[k].commands && (o.only.empty() || std::find(o.only.begin(), o.only.end(), r.findings[k].first) != o.only.end());
    if (none)
        std::cout << "NOT TRIED, this build does not compile the files: " << none << "\n";
    if (bad) {
        std::cout << "INCOMPLETE: " << plural(bad, "command") << " could not be used\n";
        return 2;
    }
    std::cout << plural(count[size_t(State::Broken)], "option does", "options do") << " not compile when switched on alone\n";
    return count[size_t(State::Broken)] ? 1 : 0;
}
