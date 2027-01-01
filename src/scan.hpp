// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <string>
#include <string_view>
#include <vector>

// One arm of an #if chain. Line numbers start at 1.
struct Branch {
    int line = 0;       // the directive that opens it
    int body = 0;       // first line after the directive
    int end = 0;        // last line before the next arm or #endif
    int chain = 0;      // line of the chain's #if
    int parent = -1;    // index of the enclosing branch
    std::string kind;   // if, ifdef, ifndef, elif, elifdef, elifndef, else
    std::string cond;
    std::vector<int> own;     // lines with text of their own that a compiler prints back
    bool defines_only = true; // own text is only #define, #undef and #include
    bool entered = false;
};

struct Scan {
    std::vector<Branch> branches; // parents come before children
    std::vector<std::string> lines; // comments and literals blanked out
    std::vector<int> inside;        // lines that start in a comment or a literal, in order
    std::vector<int> conditions;    // lines that go on with an #if of the line above, in order
    int line_directive = 0;         // first #line, 0 if none
};

Scan scan_source(std::string_view text);

// The name of the directive on a cleaned line, or empty. rest gets what follows it.
std::string_view directive(std::string_view line, std::string_view* rest = nullptr);

// Identifiers in a condition, without "defined", numbers and duplicates.
std::vector<std::string> identifiers(std::string_view s);

// Marks branches whose own lines appear in seen, and their parents.
void mark_entered(Scan& scan, const std::vector<bool>& seen);

std::string source_hash(std::string_view text);
// Is there no file yet, or one that starts like those that this program writes?
bool may_replace(const std::string& path, std::string_view start);
bool read_file(const std::string& path, std::string& out);
bool is_word(char c);
// Does the ' at i start a character? Not in 1'000, but in L'x' and case'x'.
bool starts_character(std::string_view s, size_t i);
