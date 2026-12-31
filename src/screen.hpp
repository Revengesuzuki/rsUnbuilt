// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <memory>
#include <string>

// File names, sources and compilers decide about much of what is printed. While
// a Screen lives, no line on std::cout and std::cerr can be taken for a command
// of GitHub Actions, and no control character gets to a terminal.
class Screen {
public:
    Screen();
    ~Screen();
    Screen(const Screen&) = delete;
    Screen& operator=(const Screen&) = delete;

    // Prints a command that is meant to be one. It has to be a single line.
    static void command(const std::string& line);

private:
    struct Lines;
    std::unique_ptr<Lines> out_, err_;
};
