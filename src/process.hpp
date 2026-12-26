// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct ProcessResult {
    int status = -1;     // exit code, 128 + signal, or -1 if it did not start
    std::string errors;  // stderr, cut after 1 MiB
};

// Runs a program without a shell. out gets stdout piece by piece. enough sees
// what is in stderr so far and may end the program, with all that it started.
ProcessResult run_process(const std::vector<std::string>& args, const std::string& dir,
                          const std::function<void(std::string_view)>& out,
                          const std::function<bool(const std::string&)>& enough = {});
