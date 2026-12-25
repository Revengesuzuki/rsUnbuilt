// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "analyse.hpp"

struct ReportOptions {
    AnalysisInput input;
    std::string baseline;       // empty: .rsunbuilt-baseline if it is there
    std::string write_baseline; // accept all present findings into this file
    std::string json;           // also write the result here
    bool all = false;           // list the branches that are not findings too
    bool github = false;        // print workflow annotations
};

int run_report(const ReportOptions& o);
