// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
// Older versions of a project, written by git into a folder of ours. The
// repository is only read. What git does not know, such as the headers that a
// build system made, is taken from today.
#pragma once
#include "mirror.hpp"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct Commit {
    std::string id, date, subject;
    std::vector<std::string> parents;
};

class History {
public:
    // Throws std::runtime_error when there is no history to look at.
    History(const std::string& root, const std::string& build);
    ~History();

    const std::string& top() const { return top_; } // folder of the repository
    bool shallow() const { return shallow_; }        // a clone without the older commits

    Commit commit(const std::string& id) const;
    // The commits before this one and it, newest first, along the first parents. files:
    // only those that change one of them, relative to top, all when empty. without: and what leads there.
    std::vector<Commit> before(const std::string& id, const std::set<std::string>& files, const std::string& without = {}) const;
    // The name that a file had before this commit, empty if it was not there.
    std::string earlier_name(const Commit& c, const std::string& file) const;
    // The newest of these commits that takes more lines with the word out of the files than it adds.
    Commit took_away(const std::string& id, const std::string& word, const std::set<std::string>& files) const;

    // Writes the files of a commit. False if git could not do it.
    bool go_to(const std::string& id);
    Command inside(const Command& c) const { return mirror_->inside(c); }
    std::string place(const std::string& path) const { return mirror_->place(path); } // of a file now, in our folder
    bool write(const std::string& path, const std::string& text) const { return mirror_->write(path, text); }

private:
    bool git(const std::vector<std::string>& args, std::string& out) const;
    void switch_off_programs();
    std::vector<Commit> log(std::vector<std::string> args, const std::set<std::string>& files) const;

    std::string top_, dir_, now_, index_;
    std::vector<std::string> off_; // settings for every call of git
    bool shallow_ = false;
    std::unique_ptr<Scratch> own_; // the index of git
    std::unique_ptr<Mirror> mirror_;
};
