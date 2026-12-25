// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "analyse.hpp"

#include <map>
#include <mutex>
#include <string>
#include <vector>

struct Site {
    std::string file;
    int line = 0;
    bool operator<(const Site& o) const { return file != o.file ? file < o.file : line < o.line; }
};

// What an error message says is missing.
struct Missing {
    std::vector<std::string> names; // undeclared, or the member that is not there
    std::string owner;              // the type that lacks the member
};
Missing missing_names(const std::string& error);

// Looks names up in the text of the project. Safe to use from several threads.
class Names {
public:
    explicit Names(const Analysis& a) : a_(a) {}

    // lines that seem to define or declare the name; it is a text search and can be wrong
    const std::vector<Site>& definitions(const std::string& name);
    // the #define lines of a macro
    const std::vector<Site>& defines(const std::string& macro);
    // active and dead #include lines for a file of that name
    const std::vector<Site>& includes(const std::string& file);
    // no definition here, and other platforms use it or its spelling is reserved for a compiler
    bool foreign(const std::string& name);

    // innermost branch around a line, -1 for none
    static int branch_at(const Scan& s, int line);

private:
    struct Entry {
        std::vector<Site> definitions;
        bool foreign = false;
    };
    const Entry& look_up(const std::string& name);

    const Analysis& a_;
    std::mutex lock_;
    std::map<std::string, Entry> known_;
    std::once_flag read_includes_, read_defines_;
    std::map<std::string, std::vector<Site>> defines_;
    std::map<std::string, std::vector<Site>> includes_;
};
