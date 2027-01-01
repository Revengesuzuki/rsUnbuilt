// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <functional>
#include <string>
#include <utility>
#include <vector>

enum class Style { Gnu, ClangCl, Cl }; // how a compiler wants to be asked

struct Command {
    std::string dir;
    std::string file;
    std::vector<std::string> args; // no output file, no warnings, no -c
    std::vector<std::string> warnings; // -Wall, -Werror and so on, only a plan needs them
    std::string problem;           // why it cannot be run, empty if it can
    Style style = Style::Gnu;
    std::string empty;             // cl.exe: a file with nothing in it
    bool skip = false;             // not C or C++, nothing to record
    std::vector<std::pair<std::string, std::string>> copied; // original folder and its copy, when run in one
};

// Reads compile_commands.json. Repeated commands are merged.
// Throws std::runtime_error when the file cannot be used.
// cache: gives a folder for the modules of Clang, asked only when a file cannot
// do without them.
std::vector<Command> load_commands(const std::string& path, const std::function<std::string()>& cache = {});

// Is one of the first words Clang, also under the name cc?
bool is_clang(const std::vector<std::string>& args);

std::vector<std::string> split_command(const std::string& s);

// The arguments for GCC and Clang without those that write a file, and without the warnings.
std::vector<std::string> plain_args(const std::vector<std::string>& in, const std::string& dir);

// Options that write a file, whatever the compiler is asked to do.
bool writes(const std::string& a);
// The same, and the name of the file is the next argument.
bool writes_next(const std::string& a);
