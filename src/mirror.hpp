// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "compdb.hpp"
#include "condition.hpp"
#include "scratch.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

// A copy of the project in the folder for temporary files, made of symbolic
// links. One header in it can be changed without touching the project. Where
// Windows does not allow links the files are copied, and its sources always.
class Mirror {
public:
    // build is empty when the project is built inside its source tree.
    // marks: every branch of the project's files starts with a mark, see msvc.hpp.
    Mirror(const std::string& root, const std::string& build, bool marks = false);

    // Only the folders, for History to fill. A build folder next to the project is copied.
    struct Empty {};
    Mirror(const std::string& root, const std::string& build, Empty);
    void bring(const std::string& original) const; // one file or folder
    std::string place(const std::string& path) const { return path == root_ ? folders_.back().second : twin(path); }
    bool write(const std::string& original, const std::string& text) const; // never through a link

    // Gives the macro another value in the line that defines it, nullopt takes
    // the definition out. The change lasts until reset. False if the line is
    // not a plain #define or #undef of the macro or the file is not in the copy.
    bool redefine(const std::string& file, int line, const std::string& macro, std::optional<Value> value);
    void reset();

    Command inside(const Command& c) const;

private:
    void lay_out();
    bool stays_here(const std::string& copy) const; // or a linked folder leads out
    void copy(const std::string& from, const std::string& to) const;
    bool put(const std::string& original, const std::string& text) const; // with marks, if they are wanted
    void put_back(const std::string& original) const;
    std::string twin(const std::string& path) const; // empty if there is none

    Scratch folder_;
    std::string parent_; // of project and build folder, when both are copied
    std::vector<std::pair<std::string, std::string>> folders_; // original and copy
    std::map<std::string, std::string> changed_; // originals, and their text now
    std::string root_, build_;
    bool marks_ = false;
};
