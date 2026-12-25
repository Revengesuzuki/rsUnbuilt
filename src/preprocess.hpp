// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "compdb.hpp"

#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

using Lines = std::vector<bool>; // by line number

// What one compiler call let through.
struct Preprocessed {
    std::map<std::string, Lines> files;          // project files, relative to root
    std::unordered_map<std::string, int> macros; // name to Origin bits
    std::string problem;                         // empty if the compiler was happy
};

// Where a macro got its value during a job.
enum Origin { FromCompiler = 1, FromOutside = 2, FromCommand = 4, FromProject = 8 };

// build is left empty when the project is built inside its source tree.
Preprocessed preprocess(const Command& c, const std::string& root, const std::string& build,
                        const std::vector<std::string>& extra = {});

// The build folder of a database, or empty if it holds the sources too.
std::string build_folder(const std::string& database, const std::string& root);

// Calls work(i) for every i below count on several threads.
void parallel(size_t count, unsigned threads, const std::function<void(size_t)>& work);
