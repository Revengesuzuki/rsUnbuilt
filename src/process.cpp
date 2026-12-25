// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "process.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

ProcessResult run_process(const std::vector<std::string>& args, const std::string& dir,
                          const std::function<void(std::string_view)>& out)
{
    ProcessResult r;
    std::vector<char*> argv;
    for (const auto& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    int po[2], pe[2];
    pid_t pid;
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
        pid = fork();
    }
    if (pid == 0) {
        sigset_t none; // the parent may wait for signals in a thread of its own
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        int null = open("/dev/null", O_RDONLY);
        dup2(null, 0);
        dup2(po[1], 1);
        dup2(pe[1], 2);
        if (chdir(dir.c_str()) == 0)
            execvp(argv[0], argv.data());
        const char* e = std::strerror(errno);
        [[maybe_unused]] ssize_t n = write(2, e, std::strlen(e));
        _exit(127);
    }
    close(po[1]);
    close(pe[1]);
    if (pid < 0) {
        r.errors = std::strerror(errno);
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
