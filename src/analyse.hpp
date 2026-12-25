// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "classify.hpp"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

struct Allowed {
    std::string text; // an option as the report prints it, or a path pattern
    std::string reason;
    int line = 0;
    bool path = false;
    bool used = false;
};

struct Place {
    std::string file;
    int line = 0;
    int end = 0;
    std::string text; // the directive as written
    int code_lines = 0;
    int jobs = 0; // that read the file
    size_t branch = 0; // index in the scan of the file
};

struct Finding {
    std::string option; // names joined by " + "
    bool off = false;
    std::vector<Place> places;
    int code_lines() const
    {
        int n = 0;
        for (auto& p : places)
            n += p.code_lines;
        return n;
    }
};

struct Analysis {
    Project project;
    std::string root;
    std::vector<std::string> gaps; // every reason why the answer may be wrong
    std::vector<std::pair<std::string, Finding>> findings; // by name, most code first
    std::vector<std::pair<std::string, std::string>> excused; // name and reason
    std::vector<Allowed> allow;
    std::map<Kind, std::vector<std::string>> others;
    std::vector<std::string> unread; // source files that no job compiled
    std::map<std::string, int> origins; // macro name to Origin bits, from all records
    size_t records = 0, files = 0, branches = 0, built = 0, unproven = 0, allowed_places = 0, generated = 0;
};

struct AnalysisInput {
    std::vector<std::string> records; // files, or folders to search for *.rsu.json
    std::string root;                 // canonical
    std::string allow;                // empty: .rsunbuilt-allow if it is there
    std::vector<std::string> expect;  // job names, or one number
};

// Throws std::runtime_error for a bad allow list.
Analysis analyse(const AnalysisInput& in);

std::string plural(size_t n, const char* one, const char* many = nullptr);
