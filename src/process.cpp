// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "process.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

ProcessResult run_process(const std::vector<std::string>& args, const std::string& dir,
                          const std::function<void(std::string_view)>& out,
                          const std::function<bool(const std::string&)>& enough)
{
    ProcessResult r;
    std::vector<char*> argv;
    for (const auto& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    int po[2], pe[2];
    pid_t pid;
    int failed = 0;
    // a relative path counts from dir
    const std::string program = args[0].find('/') != args[0].npos && args[0][0] != '/' ? dir + "/" + args[0] : args[0];
    {
        // a pipe must not leak into a child that another thread starts
        static std::mutex m;
        std::lock_guard lock(m);
        if (pipe(po) != 0) {
            r.errors = std::strerror(errno);
            return r;
        }
        if (pipe(pe) != 0) {
            r.errors = std::strerror(errno);
            close(po[0]);
            close(po[1]);
            return r;
        }
        for (int fd : {po[0], po[1], pe[0], pe[1]})
            fcntl(fd, F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&files, po[1], 1);
        posix_spawn_file_actions_adddup2(&files, pe[1], 2);
        posix_spawn_file_actions_addchdir_np(&files, dir.c_str());
        posix_spawnattr_t how;
        posix_spawnattr_init(&how);
        sigset_t none; // this process may wait for signals in a thread of its own
        sigemptyset(&none);
        posix_spawnattr_setsigmask(&how, &none);
        posix_spawnattr_setpgroup(&how, 0); // gcc is several programs
        posix_spawnattr_setflags(&how, short(POSIX_SPAWN_SETSIGMASK | (enough ? POSIX_SPAWN_SETPGROUP : 0)));
        // a fork would copy the page tables of all that was read
        failed = posix_spawnp(&pid, program.c_str(), &files, &how, argv.data(), environ);
        posix_spawnattr_destroy(&how);
        posix_spawn_file_actions_destroy(&files);
    }
    close(po[1]);
    close(pe[1]);
    if (failed) {
        r.status = 127;
        r.errors = std::strerror(failed);
        close(po[0]);
        close(pe[0]);
        return r;
    }

    pollfd p[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
    std::vector<char> buf(1 << 16);
    int left = 2;
    while (left > 0) {
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        for (int k = 0; k < 2; ++k) {
            if (p[k].fd < 0 || p[k].revents == 0)
                continue;
            ssize_t n = read(p[k].fd, buf.data(), buf.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0) {
                p[k].fd = -1;
                --left;
            } else if (k == 0) {
                out(std::string_view(buf.data(), size_t(n)));
            } else if (r.errors.size() < (1 << 20)) {
                r.errors.append(buf.data(), size_t(n));
                if (enough && enough(r.errors)) {
                    kill(-pid, SIGKILL);
                    left = 0;
                }
            }
        }
    }
    close(po[0]);
    close(pe[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    r.status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    return r;
}
