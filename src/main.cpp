// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "record.hpp"
#include "report.hpp"
#include "screen.hpp"
#include "system.hpp"
#include "try.hpp"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <sstream>

namespace {

const char* const usage = R"(usage:
  rsunbuilt record --job NAME [-p BUILD] [--root DIR] [-o FILE] [-j N]
  rsunbuilt report RECORD... [--root DIR] [--expect N|NAME,NAME] [--allow FILE]
                   [--baseline FILE | --write-baseline FILE]
                   [--json FILE] [--all] [--github]
  rsunbuilt try RECORD... [-p BUILD] [--option NAME]... [--root DIR]
                   [--expect N|NAME,NAME] [--allow FILE] [-j N]
  rsunbuilt plan RECORD... [-p BUILD] [--option NAME]... [--root DIR]
                   [--expect N|NAME,NAME] [--allow FILE] [--json FILE] [-j N]
  rsunbuilt since RECORD... [-p BUILD] [--option NAME]... [--root DIR]
                   [--expect N|NAME,NAME] [--allow FILE] [-j N]
  rsunbuilt --version

record  asks the compiler of this CI job which #if branches it enters.
        BUILD is a folder with compile_commands.json, or that file ("build").
report  lists the options whose code no recorded job entered.
        RECORD is a file from record, or a folder that holds *.rsu.json files.
try     switches each of those options on, one at a time, and compiles. Shows
        the errors inside the branches that no job entered. Never writes into
        the project, but may make a copy of it in the temporary folder.
plan    finds a few more jobs that would build those options, with the compiler
        flags for each. Every file is compiled with them before they are named.
        Writes no more than try does.
since   asks the history in git which commit broke the options that do not
        compile. Older versions are written into the temporary folder.

exit code: 0 nothing found, 1 an option is never built (report, plan) or broken
           (try, since), 2 incomplete or wrong use
)";

struct UsageError {
    std::string text;
};

unsigned threads(const std::string& s)
{
    const unsigned long n = s.size() < 5 && s.find_first_not_of("0123456789") == s.npos ? std::strtoul(s.c_str(), nullptr, 10) : 0;
    if (n == 0 || n > 1024)
        throw UsageError{"-j needs a number from 1 to 1024"};
    return unsigned(n);
}

int run(int argc, char** argv)
{
    std::vector<std::string> a(argv + 1, argv + argc);
    if (a.empty())
        throw UsageError{"no command"};
    if (a[0] == "--version") {
        std::cout << "rsunbuilt " RSU_VERSION "\n";
        return 0;
    }
    if (a[0] == "--help" || a[0] == "-h") {
        std::cout << usage;
        return 0;
    }
    size_t i = 1;
    auto value = [&] {
        if (i + 1 >= a.size())
            throw UsageError{a[i] + " needs a value"};
        return a[++i];
    };
    if (a[0] == "record") {
        RecordOptions o;
        for (; i < a.size(); ++i) {
            if (a[i] == "-p") o.build = value();
            else if (a[i] == "--root") o.root = value();
            else if (a[i] == "--job") o.job = value();
            else if (a[i] == "-o") o.output = value();
            else if (a[i] == "-j") {
                o.threads = threads(value());
            } else throw UsageError{"unknown argument " + a[i]};
        }
        if (o.job.empty())
            throw UsageError{"record needs --job, a name that no other job uses"};
        if (o.output.empty())
            if (const size_t at = o.job.find_first_of(on_windows ? "/\\:" : "/"); at != o.job.npos)
                throw UsageError{"the job name has a '" + o.job.substr(at, 1) + "', give a file with -o"};
        return run_record(o);
    }
    if (a[0] == "report" || a[0] == "try" || a[0] == "plan" || a[0] == "since") {
        const bool report = a[0] == "report";
        ReportOptions o;
        TryOptions t;
        std::string root = ".";
        for (; i < a.size(); ++i) {
            if (a[i] == "--root") root = value();
            else if (a[i] == "--allow") o.input.allow = value();
            else if (a[i] == "--expect") {
                std::istringstream in(value());
                const size_t before = o.input.expect.size();
                for (std::string n; std::getline(in, n, ',');)
                    if (!n.empty())
                        o.input.expect.push_back(n);
                if (o.input.expect.size() == before) // from an empty variable, and then no missing job would be noticed
                    throw UsageError{"--expect needs a number or names"};
            }
            else if (report && a[i] == "--baseline") o.baseline = value();
            else if (report && a[i] == "--write-baseline") o.write_baseline = value();
            else if ((report || a[0] == "plan") && a[i] == "--json") o.json = t.json = value();
            else if (report && a[i] == "--all") o.all = true;
            else if (report && a[i] == "--github") o.github = true;
            else if (!report && a[i] == "-p") t.build = value();
            else if (!report && a[i] == "--option") t.only.push_back(value());
            else if (!report && a[i] == "-j") t.threads = threads(value());
            else if (a[i][0] == '-') throw UsageError{"unknown argument " + a[i]};
            else o.input.records.push_back(a[i]);
        }
        if (o.input.records.empty())
            throw UsageError{a[0] + " needs at least one record"};
        if (!o.baseline.empty() && !o.write_baseline.empty())
            throw UsageError{"use --baseline or --write-baseline, not both"};
        std::error_code ec;
        o.input.root = canonical_path(root, ec);
        if (ec)
            throw UsageError{"no such folder: " + root};
        t.input = o.input;
        return report ? run_report(o) : a[0] == "try" ? run_try(t) : a[0] == "since" ? run_since(t) : run_plan(t);
    }
    throw UsageError{"unknown command " + a[0]};
}

// Programs are looked for in PATH from the folder of each command. A "." in it
// would lead into the project.
void set_environment()
{
    ignore_current_folder();
    set_environment_variable("LC_ALL", "C"); // compiler messages in one language
    set_environment_variable("VSLANG", "1033"); // the same for cl.exe
    for (const char* n : {"CCACHE_DISABLE", "BUILDCACHE_DISABLE"}) // g++ can be a link to ccache, which writes into the home folder
        set_environment_variable(n, "1");
    for (const char* n : {"DEPENDENCIES_OUTPUT", "SUNPRO_DEPENDENCIES", // GCC writes there, whatever it is asked to do, and Clang to the rest
                          "CC_PRINT_OPTIONS", "CC_PRINT_OPTIONS_FILE", "CC_PRINT_HEADERS", "CC_PRINT_HEADERS_FILE", "CC_LOG_DIAGNOSTICS", "CC_LOG_DIAGNOSTICS_FILE", "CC_PRINT_PROC_STAT", "CC_PRINT_PROC_STAT_FILE"})
        remove_environment_variable(n);
    if (const char* path = std::getenv("PATH")) {
        std::istringstream in(path);
        std::string all;
        for (std::string p; std::getline(in, p, path_separator);)
            if (absolute_path(p))
                all += (all.empty() ? std::string() : std::string(1, path_separator)) + p;
        if (all.empty())
            remove_environment_variable("PATH"); // an empty one means the current folder
        else
            set_environment_variable("PATH", all);
    }
}

} // namespace

int main(int argc, char** argv)
{
    set_environment();
    const Screen screen;
    try {
        return run(argc, argv);
    } catch (const UsageError& e) {
        std::cerr << "rsunbuilt: " << e.text << "\n" << usage;
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
    }
    return 2;
}
