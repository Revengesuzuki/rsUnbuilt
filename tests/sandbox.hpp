// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
// What both test programs need.
#pragma once
#include "json.hpp"
#include "process.hpp"
#include "system.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

inline int failed = 0;
#define CHECK(x) \
    do { \
        if (!(x)) { \
            std::cerr << __FILE__ << ":" << __LINE__ << ": " #x "\n"; \
            ++failed; \
        } \
    } while (0)

// A throwaway folder with a project in it.
struct Sandbox {
    fs::path dir;
    explicit Sandbox(const std::string& name = {})
    {
        std::random_device random;
        fs::path t;
        do
            t = fs::temp_directory_path() / ("rsu-test-" + std::to_string(random()) + name);
        while (!fs::create_directory(t));
        std::error_code ec;
        dir = canonical_path(t, ec);
    }
    ~Sandbox() { fs::remove_all(dir); }

    void write(const std::string& name, const std::string& text) const
    {
        fs::create_directories((dir / name).parent_path());
        std::ofstream(dir / name, std::ios::binary) << text;
    }

    void database(const std::string& build, const std::vector<std::string>& files, const std::string& flags, const std::string& compiler = CXX) const
    {
        std::string j = "[";
        for (auto& f : files)
            j += std::string(j.size() > 1 ? "," : "") + "{\"directory\": " + json_quote(slashes(dir)) + ", \"file\": " + json_quote(f)
               + ", \"command\": " + json_quote(compiler + " -Wall -Wunused-macros -Werror " + flags + " -o " + f + ".o -c " + f) + "}";
        write(build + "/compile_commands.json", j + "]");
    }

    struct Out {
        int code;
        std::string text;
        bool has(const std::string& s) const { return text.find(s) != text.npos; }
    };
    Out run(std::vector<std::string> args) const
    {
        args.insert(args.begin(), TOOL);
        Out o{};
        auto r = run_process(args, slashes(dir), [&](std::string_view s) { o.text += s; });
        o.code = r.status;
        o.text += r.errors;
        std::erase(o.text, '\r');
        return o;
    }
};
