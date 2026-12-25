// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Where a macro got its value during a job.
enum Origin { FromCompiler = 1, FromOutside = 2, FromCommand = 4, FromProject = 8 };

struct FileRecord {
    std::string hash;
    std::set<int> entered; // directive lines of the branches the compiler went into
};

struct Record {
    std::string path; // the file it was read from
    std::string job;
    int commands = 0;
    std::vector<std::string> skipped;
    std::vector<std::pair<std::string, std::string>> failures; // source file, reason
    std::map<std::string, FileRecord> files;
    std::map<std::string, int> macros; // name to Origin bits
};

struct RecordOptions {
    std::string build = "build"; // folder or file
    std::string root = ".";
    std::string job;
    std::string output;
    unsigned threads = 0;
};

int run_record(const RecordOptions& o);

void write_record(const Record& r, const std::string& path);
Record read_record(const std::string& path); // throws std::runtime_error
