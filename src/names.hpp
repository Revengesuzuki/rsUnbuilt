// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "analyse.hpp"

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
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

// The word that names with a common origin start with, in small letters: "ssl"
// for SSL_read and sslContext. Empty for a single word and for words like "get".
std::string family(std::string_view name);

// Looks names up in the text of the project. Safe to use from several threads.
class Names {
public:
    explicit Names(const Analysis& a) : a_(a) {}

    // lines that seem to define or declare the name; it is a text search and can be wrong
    const std::vector<Site>& definitions(const std::string& name);
    // the #define lines of a macro
    const std::vector<Site>& defines(const std::string& macro);
    const std::vector<Site>& undefs(const std::string& macro);
    // is it the include guard of a header; nobody switches that off
    bool guards(const std::string& macro);
    // the arms of all chains whose condition reads a macro
    struct Arm {
        const std::string* file;
        const Scan* scan;
        const Branch* branch;
    };
    const std::vector<Arm>& tests(const std::string& macro);
    // active and dead #include lines for a file of that name
    const std::vector<Site>& includes(const std::string& file);
    // no definition here, and other platforms use it or its spelling is reserved for a compiler
    bool foreign(const std::string& name);
    // a comment that tells the user to define the name, line 0 if there is none
    const Site& documented(const std::string& name);
    // how many names of this family the project defines, and how many it only uses for other platforms
    int family_size(const std::string& family);
    // TEXT_ if compiled code is full of TEXT_ names without a definition, or one bare
    // list holds hundreds of them: something generates them
    std::string generated(const std::string& name);
    int foreign_family_size(const std::string& family);
    // is there an #include for a file of that name which the project does not have
    bool library(const std::string& word);

    // innermost branch around a line, -1 for none
    static int branch_at(const Scan& s, int line);

private:
    struct Entry {
        std::vector<Site> definitions;
        bool foreign = false;
    };
    struct Found {
        std::vector<std::pair<int, int>> lines; // file and line of what looks like a definition
        bool elsewhere = false;                 // used in a branch for another platform
        bool used = false;                      // used where some job gets to
    };
    bool bare_list(const std::string& file) const;
    const Entry& look_up(const std::string& name);
    void read_all();

    const Analysis& a_;
    std::mutex lock_;
    std::map<std::string, Entry> known_;
    std::map<std::string, Site> documented_;
    std::vector<std::pair<const std::string*, const Scan*>> files_;
    std::unordered_map<std::string_view, Found> all_; // the names point into the lines of the scans
    std::unordered_map<std::string, std::pair<int, int>> families_;
    std::map<std::string, std::string> generated_; // by the part of the name in front of each _
    std::once_flag read_names_, read_includes_, read_defines_, read_tests_;
    std::unordered_map<std::string, std::vector<Arm>> tests_;
    std::map<std::string, std::vector<Site>> defines_, undefs_;
    void read_defines();
    std::map<std::string, std::vector<Site>> includes_;
    std::set<std::string> libraries_; // words in the names of included files from elsewhere
    void read_includes();
};
