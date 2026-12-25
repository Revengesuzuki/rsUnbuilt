// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <string>
#include <vector>

struct ReportOptions {
    std::vector<std::string> records; // files, or folders to search for *.rsu.json
    std::string root = ".";
    std::string allow;                // empty: .rsunbuilt-allow if it is there
    std::vector<std::string> expect;  // job names, or one number
    std::string json;                 // also write the result here
    bool all = false;                 // list the branches that are not findings too
    bool github = false;              // print workflow annotations
};

int run_report(const ReportOptions& o);
