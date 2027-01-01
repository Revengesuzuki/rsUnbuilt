// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <memory>
#include <string>

// A folder among the temporary files. It is removed with the object, and when
// the program is interrupted. What kill -9 left behind goes away when a later
// run makes its first one.
class Scratch {
public:
    Scratch(); // throws std::runtime_error
    ~Scratch();
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;

    const std::string& dir() const { return dir_; }

    // A folder for what Clang writes when it crashes. Without it that stays among the
    // temporary files. Empty if there can be no folder. Call it before the first thread starts.
    static std::unique_ptr<Scratch> for_crashes();

    // Stops the compilers and removes every folder when the program is interrupted.
    // Call it before the first thread starts.
    static void clean_up_on_signals();

private:
    std::string dir_;
    int lock_ = -1; // held as long as the folder is in use
};
