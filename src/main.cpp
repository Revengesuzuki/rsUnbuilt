// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "record.hpp"
#include "report.hpp"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <sstream>

namespace {

const char* const usage = R"(usage:
  rsunbuilt record --job NAME [-p BUILD] [--root DIR] [-o FILE] [-j N]
  rsunbuilt report RECORD... [--root DIR] [--expect N|NAME,NAME] [--allow FILE]
                   [--json FILE] [--all] [--github]
  rsunbuilt --version

record  asks the compiler of this CI job which #if branches it enters.
        BUILD is a folder with compile_commands.json, or that file ("build").
report  lists the options whose code no recorded job entered.
        RECORD is a file from record, or a folder that holds *.rsu.json files.

exit code: 0 nothing found, 1 an option is never built, 2 incomplete or wrong use
)";

struct UsageError {
    std::string text;
};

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
                o.threads = unsigned(std::strtoul(value().c_str(), nullptr, 10));
                if (o.threads == 0 || o.threads > 1024)
                    throw UsageError{"-j needs a number from 1 to 1024"};
            } else throw UsageError{"unknown argument " + a[i]};
        }
        if (o.job.empty())
            throw UsageError{"record needs --job, a name that no other job uses"};
        if (o.output.empty() && o.job.find('/') != o.job.npos)
            throw UsageError{"the job name has a '/', give a file with -o"};
        return run_record(o);
    }
    if (a[0] == "report") {
        ReportOptions o;
        for (; i < a.size(); ++i) {
            if (a[i] == "--root") o.root = value();
            else if (a[i] == "--allow") o.allow = value();
            else if (a[i] == "--json") o.json = value();
            else if (a[i] == "--all") o.all = true;
            else if (a[i] == "--github") o.github = true;
            else if (a[i] == "--expect") {
                std::istringstream in(value());
                for (std::string n; std::getline(in, n, ',');)
                    if (!n.empty())
                        o.expect.push_back(n);
            } else if (a[i][0] == '-') throw UsageError{"unknown argument " + a[i]};
            else o.records.push_back(a[i]);
        }
        if (o.records.empty())
            throw UsageError{"report needs at least one record"};
        return run_report(o);
    }
    throw UsageError{"unknown command " + a[0]};
}

} // namespace

int main(int argc, char** argv)
{
    setenv("LC_ALL", "C", 1); // compiler messages in one language
    try {
        return run(argc, argv);
    } catch (const UsageError& e) {
        std::cerr << "rsunbuilt: " << e.text << "\n" << usage;
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
    }
    return 2;
}
