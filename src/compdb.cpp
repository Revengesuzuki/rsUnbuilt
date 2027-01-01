// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "compdb.hpp"
#include "json.hpp"
#include "msvc.hpp"
#include "scan.hpp"
#include "system.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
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

static bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

bool writes(const std::string& a)
{
    for (const char* p : {"-ftime-trace", "-fstack-usage", "-fcallgraph-info", "-fdump-", "-save-stats", "--save-stats", "-ftest-coverage", "-fprofile-arcs",
                          "-fdiagnostics-format=", "-fdiagnostics-add-output=", "-fdiagnostics-set-output=", "-fdeps-", "--output=", "--output-pch=", "-output-pch=", "-time=",
                          "--write-", "--dependencies", "--user-dependencies", "-stats-file=", "-fproc-stat-report", "-gen-reproducer",
                          "-aux-info=", "--dump", "-fopt-info", "-emit-", "--emit-", "-fcrash-diagnostics-dir",
                          "-fixit", "-rewrite-", "-objcmt-", "-ccc-arcmt-modify", "-arcmt-"}) // Clang writes into the sources itself with these
        if (starts(a, p))
            return true;
    return a == "--coverage" || a == "-coverage";
}

// -da and its like, one letter for each dump of GCC. It finds an "a" in -dynamic and
// in -dumpbase=x too. These three have their value in the next argument.
static bool dumps(const std::string& a) { return a.size() > 2 && starts(a, "-d") && a != "-dumpbase" && a != "-dumpbase-ext" && a != "-dumpdir"; }

bool writes_next(const std::string& a)
{
    // the backend has nothing to do here, but with -mllvm -stats it can write a file
    static const std::set<std::string> all = {"-mllvm", "-mmlir", "-module-dependency-dir", "-o", "--output", "--output-pch", "-output-pch", "-MF", "-MT", "-MQ", "-MJ", "-dependency-file", "-dependency-dot", "-header-include-file", "-stack-usage-file",
                                              "-serialize-diagnostics", "--serialize-diagnostics", "-serialize-diagnostic-file", "-index-store-path", "-index-unit-output-path", "-ccc-objcmt-migrate", "-ccc-arcmt-migrate", "-main-file-name", "-aux-info", "-gen-cdb-fragment-path", "-diagnostic-log-file"};
    return all.count(a) != 0;
}

namespace {

constexpr size_t most_args = 100000; // files that name each other could go on for ever

// @file arguments have to be opened: an -o inside one would overwrite an object file.
bool expand_responses(std::vector<std::string>& args, const std::string& dir, bool windows, int depth = 0)
{
    std::vector<std::string> out;
    bool found = false;
    for (auto& a : args) {
        std::string text;
        std::error_code ec;
        if (out.size() > most_args)
            return false;
        const auto kind = a.size() > 1 && a[0] == '@' ? fs::status(fs::path(dir) / a.substr(1), ec).type() : fs::file_type::none;
        if (kind == fs::file_type::fifo || kind == fs::file_type::character) // the compiler could wait for ever
            return false;
        if (kind == fs::file_type::regular && read_file((fs::path(dir) / a.substr(1)).string(), text)) {
            found = true;
            for (auto& x : windows ? split_windows(text) : split_command(text))
                out.push_back(x);
        } else if (a.size() > 1 && a[0] == '@' && a.ends_with(".modmap")) {
            // CMake lists where C++ modules are and writes that when it builds; nobody needs it to preprocess
        } else {
            out.push_back(a);
        }
    }
    args = std::move(out);
    return !found || (depth < 8 && expand_responses(args, dir, windows, depth + 1));
}

bool fortran(std::string ext)
{
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char x) { return char(std::tolower(x)); });
    static const std::set<std::string> all = {".f", ".for", ".ftn", ".fpp", ".f77", ".f90", ".f95", ".f03", ".f08", ".f18"};
    return all.count(ext) != 0;
}

// ccache g++ -c x.cpp: a cache for what is asked here is of no use. It would
// write into the home folder, and sccache stays behind as a server.
void drop_launcher(std::vector<std::string>& args)
{
    static const std::set<std::string> all = {"ccache", "sccache", "distcc", "buildcache", "icecc"};
    auto assigns = [](const std::string& a) { return !starts(a, "-") && a.find('=') != a.npos && a.find_first_of(on_windows ? "/\\" : "/") > a.find('='); };
    auto name = [](const std::string& a) {
        std::string n = fs::path(a).filename().string();
        if (on_windows && n.size() > 4 && (n.ends_with(".exe") || n.ends_with(".EXE")))
            n.resize(n.size() - 4);
        return n;
    };
    size_t i = 0; // env X=1 ccache g++, cmake -E env X=1 ccache g++
    while (i < args.size() && (args[i] == "-E" || args[i] == "env" || args[i].ends_with("/env") || assigns(args[i]) || (i == 0 && fs::path(args[0]).filename().string().starts_with("cmake"))))
        ++i;
    while (i + 1 < args.size() && all.count(name(args[i])) && !starts(args[i + 1], "-")) {
        args.erase(args.begin() + long(i));
        while (i + 1 < args.size() && assigns(args[i])) // ccache max_size=5G g++
            args.erase(args.begin() + long(i));
    }
}

// What -Wp,-DX,-MD,x.d or -Xpreprocessor hands on, without the parts that write a file.
std::vector<std::string> quiet_parts(std::vector<std::string> parts, const std::string& dir)
{
    std::vector<std::string> out;
    if (!expand_responses(parts, dir, false)) // the preprocessor of GCC opens them itself
        return out;
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::string& p = parts[i];
        if (p == "-MD" || p == "-MMD" || writes_next(p))
            ++i;
        else if (!starts(p, "-M") && !starts(p, "-o") && !starts(p, "-W") && !writes(p) && !dumps(p) && p != "-S" && p != "-P")
            out.push_back(p);
    }
    return out;
}

std::vector<std::string> split_commas(const std::string& s)
{
    std::vector<std::string> out;
    for (size_t b = 0; b <= s.size();) {
        const size_t e = std::min(s.find(',', b), s.size());
        out.push_back(s.substr(b, e - b));
        b = e + 1;
    }
    return out;
}

} // namespace

std::vector<std::string> plain_args(const std::vector<std::string>& in, const std::string& dir)
{
    // bear can record clang's inner -cc1 call instead of the clang command
    const bool cc1 = in.size() > 1 && in[1] == "-cc1";
    std::vector<std::string> out;
    for (size_t i = 0; i < in.size(); ++i) {
        const std::string& a = in[i];
        if (i == 0 || (i == 1 && a == "-E" && fs::path(in[0]).filename().string().starts_with("cmake"))) { // cmake -E env X=1 gcc
            out.push_back(a);
            continue;
        }
        if (writes_next(a)) {
            ++i;
            continue;
        }
        if (a == "-Xclang" && i + 1 < in.size() && (writes_next(in[i + 1]) || writes(in[i + 1]))) {
            i += writes_next(in[i + 1]) ? 3 : 1; // -Xclang -dependency-dot -Xclang x.dot, or -emit-pch of CMake
            continue;
        }
        if (a == "-Xassembler" || a == "-Xlinker") {
            ++i;
            continue;
        }
        if (starts(a, "-Xarch_") && i + 1 < in.size()) { // the two belong together
            if (++i; plain_args({in[0], in[i]}, dir).size() > 1)
                out.push_back(a), out.push_back(in[i]);
            continue;
        }
        if (a == "-Xpreprocessor" && i + 1 < in.size()) { // -Xpreprocessor -MD -Xpreprocessor x.d
            std::vector<std::string> parts;
            for (; i + 1 < in.size() && in[i] == a; i += 2)
                parts.push_back(in[i + 1]);
            --i;
            for (auto& p : quiet_parts(std::move(parts), dir))
                out.push_back(a), out.push_back(p);
            continue;
        }
        if (starts(a, "-Wp,")) {
            std::string rest;
            for (auto& p : quiet_parts(split_commas(a.substr(4)), dir))
                rest += "," + p;
            if (!rest.empty())
                out.push_back("-Wp" + rest);
            continue;
        }
        // a precompiled header hides its branches; the header itself is still included
        if (a == "-Xclang" && i + 3 < in.size() && in[i + 1] == "-include-pch" && in[i + 2] == "-Xclang") {
            i += 3;
            continue;
        }
        if (a == "-Xclang" && i + 1 < in.size()) { // the two belong together
            if (++i; in[i] != "-S" && !starts(in[i], "-W"))
                out.push_back(a), out.push_back(in[i]);
            continue;
        }
        if (writes(a) || (!cc1 && dumps(a)) || a == "--" || a == "--precompile" || a == "-fpch-preprocess")
            continue;
        std::error_code ec; // see expand_responses
        if (starts(a, "-fmodule-mapper=") && a.ends_with(".modmap") && !fs::exists(fs::path(dir) / a.substr(16), ec))
            continue;
        if (a == "-c" || a == "-S" || a == "-E" || a == "-pipe" || a == "-P" || a == "-fsyntax-only" || a == "-pedantic-errors" || starts(a, "-M") || starts(a, "-W") || starts(a, "-save-temps") || starts(a, "--save-temps") || (starts(a, "-o") && !cc1))
            continue;
        // warnings are dropped because gcc refuses -Wunused-macros here
        if (cc1 && (a == "-Eonly" || a == "-emit-obj" || a == "-emit-llvm" || a == "-emit-llvm-bc" || a == "-sys-header-deps"))
            continue;
        out.push_back(a);
    }
    return out;
}

namespace {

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

// cl.exe and clang-cl put what is in CL in front of their arguments and what is
// in _CL_ behind them. That can be a /D, but also a /FA, so it is read like the
// rest, and the compilers do not see it any more.
void add_from_environment(std::vector<std::string>& args)
{
    static const auto both = [] {
        std::vector<std::string> out[2];
        for (int k : {0, 1}) {
            const char* const name = k ? "_CL_" : "CL";
            const char* const text = std::getenv(name);
            for (std::string a : split_windows(text ? text : "")) {
                if (const size_t at = a.find('#'); at != a.npos) // a "=" is not possible there
                    a[at] = '=';
                out[k].push_back(std::move(a));
            }
            remove_environment_variable(name);
        }
        return std::pair(out[0], out[1]);
    }();
    args.insert(args.begin() + 1, both.first.begin(), both.first.end());
    // what stands behind /link is for the linker
    args.insert(std::find_if(args.begin(), args.end(), [](auto& a) { return a == "/link" || a == "-link"; }), both.second.begin(), both.second.end());
}

// Is one of the first words Clang, also under the name cc?
bool is_clang(const std::vector<std::string>& args)
{
#ifdef __APPLE__
    (void)args;
    return true;
#else
    for (size_t i = 0; i < args.size() && (i == 0 || args[i] == "-E" || !starts(args[i], "-")); ++i) {
        std::error_code ec;
        fs::path p = args[i];
        if (const char* path = std::getenv("PATH"); path && args[i].find_first_of(on_windows ? "/\\" : "/") == args[i].npos) {
            std::istringstream in(path);
            for (std::string d; std::getline(in, d, path_separator);)
                if (fs::is_regular_file(fs::path(d) / args[i], ec)) {
                    p = fs::path(d) / args[i];
                    break;
                }
        }
        if (p.filename().string().find("clang") != std::string::npos || fs::path(canonical_path(p, ec)).filename().string().find("clang") != std::string::npos)
            return true;
    }
    return false;
#endif
}

// With -fmodules Clang does not print the headers of a module, and it writes
// what it made of them into a folder that stays. So they are read as normal
// headers. A file with @import needs its modules, those go into a folder of ours.
void open_modules(Command& c, const std::function<std::string()>& cache)
{
    if (std::none_of(c.args.begin(), c.args.end(), [](auto& a) { return a == "-fmodules" || a == "-fimplicit-modules" || a == "-fcxx-modules"; }) || !is_clang(c.args))
        return;
    std::erase_if(c.args, [](auto& a) { return starts(a, "-fmodules-cache-path=") || a == "-fmodules-validate-once-per-build-session"; });
    std::string text;
    if (read_file((fs::path(c.dir) / c.file).string(), text) && text.find("@import") != text.npos) {
        if (cache)
            c.args.push_back("-fmodules-cache-path=" + cache());
        return;
    }
    std::erase_if(c.args, [](auto& a) { return a == "-fmodules" || a == "-fimplicit-modules" || a == "-fcxx-modules"; });
}

// Meson says -include-pch x.pch, or -include x.h with a folder that holds
// nothing but x.h.gch. The file is there only after a build, and it was made
// without the switches that try adds. So the header itself is read.
// headers: precompiled file to the header it is made from
void open_precompiled(std::vector<std::string>& args, const std::string& dir, const std::map<std::string, std::string>& headers)
{
    auto header = [&](const std::string& file) {
        const auto x = headers.find((fs::path(dir) / file).lexically_normal().string());
        return x == headers.end() ? std::string() : x->second;
    };
    std::vector<std::string> folders = {""};
    for (size_t i = 1; i < args.size(); ++i)
        if (starts(args[i], "-I"))
            folders.push_back(args[i].size() > 2 ? args[i].substr(2) : i + 1 < args.size() ? args[i + 1] : "");
    for (size_t i = 1; i + 1 < args.size(); ++i) {
        std::string found;
        if (args[i] == "-include-pch")
            found = header(args[i + 1]);
        else if (args[i] == "-include")
            for (auto& f : folders) {
                std::error_code ec;
                if (fs::exists(fs::path(dir) / f / args[i + 1], ec)) // CMake, which has an empty source file for it
                    break;
                if (found = header((fs::path(f) / (args[i + 1] + ".gch")).string()); !found.empty())
                    break;
            }
        if (!found.empty())
            args[i] = "-include", args[i + 1] = found;
    }
}

} // namespace

std::vector<Command> load_commands(const std::string& path, const std::function<std::string()>& cache)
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

    std::vector<Command> all, out;
    std::map<std::string, std::string> headers;
    std::set<std::pair<std::string, std::vector<std::string>>> known;
    const std::string base = slashes(fs::absolute(path).parent_path());
    for (const Json& e : j.items) {
        Command c;
        c.file = slashes(e["file"].str);
        c.dir = slashes(e["directory"].str);
        if (c.dir.empty())
            c.dir = base;
        else if (!absolute_path(c.dir))
            c.dir = slashes(fs::path(base) / c.dir);

        std::vector<std::string> args;
        if (e.has("arguments"))
            for (const Json& a : e["arguments"].items)
                args.push_back(a.str);
        else
            args = on_windows ? split_windows(e["command"].str) : split_command(e["command"].str);

        drop_launcher(args);
        std::string ext = fs::path(c.file).extension().string();
        c.skip = ext == ".s" || ext == ".asm" || ext == ".nasm" || ext == ".yasm" || ext == ".rc" || ext == ".swift" || ext == ".rs" || fortran(ext);
        if (args.empty() || c.file.empty()) {
            c.problem = "the entry has no command";
        } else {
            c.style = style_of(args[0]);
            // GCC reads a "\" in a response file in the way of a shell, on every system
            const bool windows = c.style != Style::Gnu || (on_windows && is_clang(args));
            if (c.style != Style::Gnu)
                add_from_environment(args);
            if (std::any_of(args.begin(), args.end(), [](auto& a) { return a.find('\0') != a.npos; }))
                c.problem = "the command has a zero byte in it";
            else if (!expand_responses(args, c.dir, windows))
                c.problem = "a response file is nested too deeply or no file";
            else if (c.style != Style::Gnu)
                c.args = plain_cl_args(args, c.warnings);
            else
                c.args = plain_args(args, c.dir);
            for (size_t i = 1; i < args.size() && c.style == Style::Gnu; ++i) {
                const std::string& a = args[i];
                if (writes_next(a) || a == "-include" || a == "-D" || a == "-I" || a == "-isystem" || starts(a, "-X"))
                    ++i; // the next one belongs to it
                else if (a == "-w" || a == "-pedantic" || a == "-pedantic-errors" || (starts(a, "-W") && a.find(',') == a.npos))
                    c.warnings.push_back(a);
            }
            if (c.problem.empty() && c.args.empty())
                c.problem = "the entry has no command";
            for (size_t i = 1; i + 1 < args.size() && c.style == Style::Gnu; ++i)
                if (args[i] == "-o" && (args[i + 1].ends_with(".gch") || args[i + 1].ends_with(".pch")))
                    headers[(fs::path(c.dir) / args[i + 1]).lexically_normal().string()] = (fs::path(c.dir) / c.file).lexically_normal().string();
        }
        all.push_back(std::move(c));
    }
    for (Command& c : all) {
        if (c.style == Style::Gnu) {
            if (!headers.empty())
                open_precompiled(c.args, c.dir, headers);
            open_modules(c, cache);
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
