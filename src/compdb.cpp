// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "compdb.hpp"
#include "json.hpp"
#include "scan.hpp"

#include <algorithm>
#include <filesystem>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;

std::vector<std::string> split_command(const std::string& s)
{
    std::vector<std::string> out;
    std::string cur;
    bool any = false;
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (quote == '\'') {
            if (c == '\'') quote = 0;
            else cur += c;
        } else if (c == '\\' && i + 1 < s.size()) {
            char n = s[i + 1];
            if (quote == '"' && n != '"' && n != '\\' && n != '$' && n != '`')
                cur += c; // inside double quotes other backslashes stay
            else
                ++i, cur += n;
            any = true;
        } else if (quote == '"') {
            if (c == '"') quote = 0;
            else cur += c;
        } else if (c == '"' || c == '\'') {
            quote = c;
            any = true;
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (any || !cur.empty())
                out.push_back(cur);
            cur.clear();
            any = false;
        } else {
            cur += c;
        }
    }
    if (any || !cur.empty())
        out.push_back(cur);
    return out;
}

namespace {

// @file arguments have to be opened: an -o inside one would overwrite an object file.
bool expand_responses(std::vector<std::string>& args, const std::string& dir, int depth = 0)
{
    std::vector<std::string> out;
    bool found = false;
    for (auto& a : args) {
        std::string text;
        if (a.size() > 1 && a[0] == '@' && read_file((fs::path(dir) / a.substr(1)).string(), text)) {
            found = true;
            for (auto& x : split_command(text))
                out.push_back(x);
        } else {
            out.push_back(a);
        }
    }
    args = std::move(out);
    return !found || (depth < 8 && expand_responses(args, dir, depth + 1));
}

bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

std::vector<std::string> plain_args(const std::vector<std::string>& in)
{
    // bear can record clang's inner -cc1 call instead of the clang command
    const bool cc1 = in.size() > 1 && in[1] == "-cc1";
    std::vector<std::string> out;
    for (size_t i = 0; i < in.size(); ++i) {
        const std::string& a = in[i];
        if (i == 0) {
            out.push_back(a);
            continue;
        }
        if (a == "-o" || a == "-MF" || a == "-MT" || a == "-MQ" || a == "-MJ" || a == "-dependency-file" || a == "-serialize-diagnostics" || a == "--serialize-diagnostics" || a == "-main-file-name" || a == "-diagnostic-log-file") {
            ++i;
            continue;
        }
        // a precompiled header hides its branches; the header itself is still included
        if (a == "-Xclang" && i + 3 < in.size() && in[i + 1] == "-include-pch" && in[i + 2] == "-Xclang") {
            i += 3;
            continue;
        }
        if (a == "-c" || a == "-S" || a == "-E" || a == "-pipe" || a == "-P" || a == "-fsyntax-only" || a == "-pedantic-errors" || starts(a, "-M") || (starts(a, "-W") && !starts(a, "-Wp,")) || starts(a, "-Wp,-M") || starts(a, "-save-temps") || starts(a, "--save-temps") || (starts(a, "-o") && !cc1))
            continue;
        // warnings are dropped because gcc refuses -Wunused-macros here
        if (cc1 && (a == "-Eonly" || a == "-emit-obj" || a == "-emit-llvm" || a == "-emit-llvm-bc" || a == "-sys-header-deps"))
            continue;
        out.push_back(a);
    }
    return out;
}

// Apple's clang takes -arch more than once and compiles for each processor in
// turn, but it does not preprocess that way. One list of arguments for each.
std::vector<std::vector<std::string>> split_architectures(const std::vector<std::string>& args)
{
    std::vector<std::string> archs;
    for (size_t i = 1; i + 1 < args.size(); ++i)
        if (args[i] == "-arch" && std::find(archs.begin(), archs.end(), args[i + 1]) == archs.end())
            archs.push_back(args[i + 1]);
    if (archs.size() < 2)
        return {args};
    std::vector<std::vector<std::string>> out;
    for (auto& arch : archs) {
        std::vector<std::string> one = {args[0], "-arch", arch};
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "-arch")
                ++i;
            else
                one.push_back(args[i]);
        }
        out.push_back(std::move(one));
    }
    return out;
}

} // namespace

std::vector<Command> load_commands(const std::string& path)
{
    std::string text;
    if (!read_file(path, text))
        throw std::runtime_error("cannot read " + path);
    Json j;
    try {
        j = Json::parse(text);
    } catch (const std::exception& e) {
        throw std::runtime_error(path + ": " + e.what());
    }
    if (j.type != Json::Array)
        throw std::runtime_error(path + ": not a list of commands");

    std::vector<Command> out;
    std::set<std::pair<std::string, std::vector<std::string>>> known;
    const std::string base = fs::absolute(path).parent_path().string();
    for (const Json& e : j.items) {
        Command c;
        c.file = e["file"].str;
        c.dir = e["directory"].str;
        if (c.dir.empty())
            c.dir = base;
        else if (c.dir[0] != '/')
            c.dir = (fs::path(base) / c.dir).string();

        std::vector<std::string> args;
        if (e.has("arguments"))
            for (const Json& a : e["arguments"].items)
                args.push_back(a.str);
        else
            args = split_command(e["command"].str);

        std::string ext = fs::path(c.file).extension().string();
        c.skip = ext == ".s" || ext == ".asm" || ext == ".rc" || ext == ".f" || ext == ".f90" || ext == ".F90" || ext == ".swift" || ext == ".rs";
        if (args.empty() || c.file.empty()) {
            c.problem = "the entry has no command";
        } else {
            std::string tool = fs::path(args[0]).filename().string();
            std::transform(tool.begin(), tool.end(), tool.begin(), [](unsigned char x) { return char(std::tolower(x)); });
            if (tool == "cl" || tool == "cl.exe" || starts(tool, "clang-cl"))
                c.problem = "cl.exe style compilers are not supported";
            else if (!expand_responses(args, c.dir))
                c.problem = "response files are nested too deeply";
            else
                c.args = plain_args(args);
        }
        for (auto& one : split_architectures(c.args)) {
            Command x = c;
            x.args = std::move(one);
            if (known.emplace(x.dir + '\n' + x.problem + '\n' + (x.problem.empty() ? "" : x.file), x.args).second)
                out.push_back(std::move(x));
        }
    }
    return out;
}
