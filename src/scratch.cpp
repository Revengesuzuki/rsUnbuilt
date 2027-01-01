// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "scratch.hpp"
#include "process.hpp"

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::mutex lock;
std::set<std::string> alive; // folders to remove

constexpr const char* lock_name = "/.rsunbuilt-lock";
constexpr std::string_view lock_text = "rsunbuilt made this folder and removes it\n";

// The lock file goes last. Without it nobody would know later whose folder this is.
void remove_folder(const std::string& dir)
{
    std::error_code ec;
    std::vector<fs::path> all;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().filename() != lock_name + 1)
            all.push_back(it->path());
    for (auto& p : all)
        fs::remove_all(p, ec); // removes links, not what they lead to
    fs::remove_all(dir, ec);
}

// Removes folders that no program holds any more. Only those with our lock
// file in them, of the same user, and never through a link.
void remove_abandoned(const fs::path& where)
{
    std::error_code ec;
    for (auto it = fs::directory_iterator(where, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string(), dir = it->path().string();
        if (name.size() != 16 || !name.starts_with("rsunbuilt-") || !std::all_of(name.begin() + 10, name.end(), [](unsigned char c) { return std::isalnum(c); }))
            continue;
        struct stat s {};
        if (lstat(dir.c_str(), &s) != 0 || !S_ISDIR(s.st_mode) || s.st_uid != geteuid())
            continue;
        const int fd = open((dir + lock_name).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) {
            // ended by force before the lock file was there, or when it was gone already
            if (time(nullptr) - s.st_mtime > 3600) {
                struct stat early {};
                const std::string file = dir + lock_name + ".new";
                if (lstat(file.c_str(), &early) == 0 && S_ISREG(early.st_mode) && early.st_size <= off_t(lock_text.size()))
                    unlink(file.c_str());
                rmdir(dir.c_str()); // only an empty one
            }
            continue;
        }
        std::string text(lock_text.size() + 1, '\0');
        const bool ours = fstat(fd, &s) == 0 && S_ISREG(s.st_mode) && s.st_uid == geteuid() && read(fd, text.data(), text.size()) == ssize_t(lock_text.size()) && text.starts_with(lock_text);
        if (ours && flock(fd, LOCK_EX | LOCK_NB) == 0)
            remove_folder(dir);
        close(fd);
    }
}

} // namespace

void Scratch::clean_up_on_signals()
{
    static sigset_t set;
    sigemptyset(&set);
    for (int s : {SIGINT, SIGTERM, SIGHUP, SIGQUIT}) {
        struct sigaction now {};
        if (sigaction(s, nullptr, &now) != 0 || now.sa_handler != SIG_IGN) // nohup
            sigaddset(&set, s);
    }
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    std::thread([] {
        int s = 0;
        sigwait(&set, &s);
        stop_processes();
        std::lock_guard l(lock);
        for (int again = 0; again < 3; ++again) // another thread may still be adding links
            for (auto& d : alive)
                remove_folder(d);
        _exit(128 + s);
    }).detach();
}

Scratch::Scratch()
{
    const fs::path where = fs::canonical(fs::temp_directory_path());
    static std::once_flag once;
    std::call_once(once, [&] { remove_abandoned(where); });
    std::string t = (where / "rsunbuilt-XXXXXX").string();
    {
        std::lock_guard l(lock);
        if (!mkdtemp(t.data()))
            throw std::runtime_error("cannot make a folder for temporary files");
        alive.insert(t);
    }
    dir_ = t;
    // The file gets its name when the lock is there, or another run could take
    // the folder for abandoned. Without a lock the folder is just not found later.
    const std::string file = dir_ + lock_name, early = file + ".new";
    lock_ = open(early.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (lock_ >= 0 && flock(lock_, LOCK_EX | LOCK_NB) == 0 && write(lock_, lock_text.data(), lock_text.size()) == ssize_t(lock_text.size()))
        rename(early.c_str(), file.c_str());
}

Scratch::~Scratch()
{
    remove_folder(dir_);
    if (lock_ >= 0)
        close(lock_);
    std::lock_guard l(lock);
    alive.erase(dir_);
}
