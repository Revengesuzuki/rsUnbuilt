// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "process.hpp"
#include "system.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace fs = std::filesystem;

int patience = 900;

namespace {

std::mutex starting;
std::set<HANDLE> running; // jobs, cl.exe is several programs

std::wstring wide(const std::string& s)
{
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()));
    return w;
}

// The way in which programs take a command line apart again.
std::wstring quoted(const std::string& a)
{
    if (!a.empty() && a.find_first_of(" \t\n\v\"") == a.npos)
        return wide(a);
    std::string out = "\"";
    size_t slashes = 0;
    for (char c : a) {
        if (c == '\\') {
            ++slashes;
            continue;
        }
        out.append(c == '"' ? 2 * slashes + 1 : slashes, '\\');
        slashes = 0;
        out += c;
    }
    out.append(2 * slashes, '\\');
    return wide(out + "\"");
}

// Windows itself would also look into the current folder, and that is one of
// the project. So the file is searched for here, in PATH only.
fs::path find_program(const std::string& name, const std::string& dir)
{
    auto there = [](const fs::path& p) {
        std::error_code ec;
        if (p.extension() == ".exe" || p.extension() == ".EXE")
            return fs::is_regular_file(p, ec) ? p : fs::path();
        fs::path exe = p;
        exe += ".exe";
        return fs::is_regular_file(exe, ec) ? exe : fs::path();
    };
    if (absolute_path(name))
        return there(name);
    if (name.find_first_of("/\\:") != name.npos)
        return there(fs::path(dir) / name);
    const char* path = std::getenv("PATH");
    std::istringstream in(path ? path : "");
    for (std::string p; std::getline(in, p, path_separator);)
        if (absolute_path(p))
            if (const fs::path found = there(fs::path(p) / name); !found.empty())
                return found;
    return {};
}

std::string last_error()
{
    std::string s = std::system_category().message(int(GetLastError()));
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.'))
        s.pop_back();
    return s;
}

struct Pipe {
    HANDLE read = nullptr, write = nullptr;
    bool open()
    {
        SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
        return CreatePipe(&read, &write, &inherit, 1 << 16) && SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    }
    void close_write()
    {
        if (write)
            CloseHandle(write);
        write = nullptr;
    }
    ~Pipe()
    {
        close_write();
        if (read)
            CloseHandle(read);
    }
};

} // namespace

void stop_processes()
{
    starting.lock(); // for good
    for (HANDLE job : running)
        TerminateJobObject(job, 130);
}

ProcessResult run_process(const std::vector<std::string>& args, const std::string& dir,
                          const std::function<void(std::string_view)>& out,
                          const std::function<bool(const std::string&)>& enough, bool together)
{
    ProcessResult r;
    const fs::path program = find_program(args[0], dir);
    if (program.empty()) {
        r.status = 127;
        r.errors = "no such program: " + args[0];
        return r;
    }
    std::wstring line = L"\"" + program.wstring() + L"\"";
    for (size_t i = 1; i < args.size(); ++i)
        line += L" " + quoted(args[i]);
    if (line.size() > 32000) {
        r.status = 127;
        r.errors = "the command is too long for Windows";
        return r;
    }

    Pipe po, pe;
    HANDLE job = nullptr;
    PROCESS_INFORMATION child{};
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    {
        std::lock_guard lock(starting);
        bool good = po.open() && pe.open() && (job = CreateJobObjectW(nullptr, nullptr)) != nullptr;
        if (good) { // nothing of it goes on without this program
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            good = SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        }
        if (good) {
            STARTUPINFOEXW how{};
            how.StartupInfo.cb = sizeof how;
            how.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            how.StartupInfo.hStdInput = nothing;
            how.StartupInfo.hStdOutput = together ? pe.write : po.write;
            how.StartupInfo.hStdError = pe.write;
            // only these three, not a pipe that another thread has just made
            HANDLE three[] = {nothing, po.write, pe.write};
            SIZE_T size = 0;
            InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
            std::vector<char> room(size);
            how.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
            good = InitializeProcThreadAttributeList(how.lpAttributeList, 1, 0, &size);
            if (good) {
                good = UpdateProcThreadAttribute(how.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, three, sizeof three, nullptr, nullptr)
                    && CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                      fs::path(dir).make_preferred().c_str(), &how.StartupInfo, &child);
                const DWORD why = GetLastError();
                DeleteProcThreadAttributeList(how.lpAttributeList);
                SetLastError(why);
            }
        }
        if (good && !AssignProcessToJobObject(job, child.hProcess)) {
            good = false;
            const DWORD why = GetLastError();
            TerminateProcess(child.hProcess, 1);
            CloseHandle(child.hThread);
            CloseHandle(child.hProcess);
            SetLastError(why);
        }
        if (!good) {
            r.status = 127;
            r.errors = last_error();
            if (job)
                CloseHandle(job);
            CloseHandle(nothing);
            return r;
        }
        running.insert(job);
        ResumeThread(child.hThread);
    }
    CloseHandle(child.hThread);
    CloseHandle(nothing);
    po.close_write();
    pe.close_write();

    using Clock = std::chrono::steady_clock;
    std::atomic<long long> last = Clock::now().time_since_epoch().count();
    auto touch = [&] { last = Clock::now().time_since_epoch().count(); };
    std::thread errors([&] {
        std::vector<char> buf(1 << 14);
        for (DWORD n = 0; ReadFile(pe.read, buf.data(), DWORD(buf.size()), &n, nullptr) && n;) {
            touch();
            if (r.errors.size() >= (1 << 20))
                continue;
            r.errors.append(buf.data(), n);
            if (enough && enough(r.errors))
                TerminateJobObject(job, 137);
        }
    });
    std::atomic<bool> done = false, gave_up = false;
    std::thread clock([&] {
        while (!done && WaitForSingleObject(child.hProcess, 200) == WAIT_TIMEOUT)
            if (Clock::now().time_since_epoch() - Clock::duration(last.load()) > std::chrono::seconds(patience)) {
                gave_up = true;
                break;
            }
        TerminateJobObject(job, 137); // also what it left behind, that could hold the pipes
    });
    std::vector<char> buf(1 << 16);
    std::exception_ptr wrong;
    for (DWORD n = 0; ReadFile(po.read, buf.data(), DWORD(buf.size()), &n, nullptr) && n;) {
        touch();
        try {
            if (!wrong)
                out(std::string_view(buf.data(), n));
        } catch (...) {
            wrong = std::current_exception();
        }
    }
    errors.join();
    clock.join();
    WaitForSingleObject(child.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    {
        std::lock_guard lock(starting);
        running.erase(job);
        CloseHandle(job);
    }
    if (wrong)
        std::rethrow_exception(wrong);
    if (gave_up)
        r.errors += "\nerror: no answer for " + std::to_string(patience) + " seconds, stopped";
    r.status = int(code);
    return r;
}
