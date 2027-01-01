// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "analyse.hpp"

struct TryOptions {
    AnalysisInput input;
    std::string build = "build"; // folder or file
    std::vector<std::string> only; // option names, empty for all
    std::string json; // for the plan
    unsigned threads = 0;
};

// Switches never-built options on, one at a time, and compiles the files that test them.
int run_try(const TryOptions& o);

// Finds a few sets of switches with which more jobs would build what no job
// builds. Each set is compiled with every command first.
int run_plan(const TryOptions& o);

// For each option that does not compile: the commit that broke it. Reads the
// repository with git.
int run_since(const TryOptions& o);

// One "file:line:column: error: text" line, or false.
struct CompilerError {
    std::string file;
    int line = 0;
    std::string text;
    std::string earlier; // file of the first definition, when the error is about a second one
    bool value = false;  // the text of a macro from the command line is what does not fit
    std::string declared; // file of the function that is called with too many or too few arguments
    std::vector<std::pair<std::string, int>> macros; // Clang: where the macros in that line are defined
    int earlier_line = 0;
    std::string said{};  // the text as cl.exe wrote it
    bool handed = false; // what does not fit goes to a macro that is empty without the option
};
bool parse_error(const std::string& line, CompilerError& e);
