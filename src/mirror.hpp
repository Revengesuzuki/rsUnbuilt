// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "compdb.hpp"

#include <optional>
#include <string>
#include <vector>

// A copy of the project in the folder for temporary files, made of symbolic
// links. One header in it can be changed without touching the project.
class Mirror {
public:
    // build is empty when the project is built inside its source tree.
    Mirror(const std::string& root, const std::string& build);
    ~Mirror();
    Mirror(const Mirror&) = delete;
    Mirror& operator=(const Mirror&) = delete;

    // Gives the macro another value in the line that defines it, nullopt takes
    // the definition out. The change lasts until reset. False if the line is
    // not a plain #define or #undef of the macro or the file is not in the copy.
    bool redefine(const std::string& file, int line, const std::string& macro, std::optional<long> value);
    void reset();

    Command inside(const Command& c) const;

    // Stops the compilers and removes every copy when the program is interrupted.
    // Call it before the first thread starts.
    static void clean_up_on_signals();

private:
    void copy(const std::string& from, const std::string& to) const;
    std::string twin(const std::string& path) const; // empty if there is none

    std::string dir_, parent_; // parent_: of project and build folder, when both are copied
    std::vector<std::pair<std::string, std::string>> folders_; // original and copy
    std::vector<std::string> changed_; // originals
};
