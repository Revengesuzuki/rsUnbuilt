// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "scratch.hpp"
#include "process.hpp"
#include "system.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string_view>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace fs = std::filesystem;

namespace {

std::mutex lock;
std::map<std::string, HANDLE> alive; // folders to remove, and the open lock file of each

constexpr const char* lock_name = "/.rsunbuilt-lock";
constexpr std::string_view lock_text = "rsunbuilt made this folder and removes it\n";

// std::filesystem of GCC takes a link to a folder for the folder itself, and would
// remove what is in there. So this goes by the attributes that Windows has.
// keep: a file to leave there, and then the folder stays too.
bool remove_all(const std::wstring& dir, const std::wstring& keep = {})
{
    WIN32_FIND_DATAW found{};
    const HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &found);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    bool good = true;
    do {
        const std::wstring name = found.cFileName, path = dir + L"\\" + name;
        if (name == L"." || name == L".." || (!keep.empty() && name == keep))
            continue;
        if (found.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
            SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            good &= DeleteFileW(path.c_str()) != 0;
        else if (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            good &= RemoveDirectoryW(path.c_str()) != 0; // the link, not what it leads to
        else
            good &= remove_all(path);
    } while (FindNextFileW(h, &found));
    FindClose(h);
    return keep.empty() ? RemoveDirectoryW(dir.c_str()) != 0 && good : good;
}

std::wstring long_name(const std::string& dir)
{
    const std::wstring name = fs::path(dir).make_preferred().wstring();
    return name.starts_with(L"\\\\") ? L"\\\\?\\UNC" + name.substr(1) : L"\\\\?\\" + name; // any length
}

// The lock file goes last. Without it nobody would know later whose folder this is.
void remove_folder(const std::string& dir, HANDLE file = INVALID_HANDLE_VALUE)
{
    const std::wstring name = long_name(dir);
    for (int again = 0; again < 20 && !remove_all(name, L".rsunbuilt-lock") && GetFileAttributesW(name.c_str()) != INVALID_FILE_ATTRIBUTES; ++again)
        Sleep(50);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file); // nobody can remove it before
    for (int again = 0; again < 20; ++again) { // a virus scanner can hold a file for a moment
        if (remove_all(name) || GetFileAttributesW(name.c_str()) == INVALID_FILE_ATTRIBUTES)
            return;
        Sleep(50);
    }
}

// Removes folders that no program holds any more. Only those with our lock file
// in them, and never through a link. Each user has a folder for temporary files.
void remove_abandoned(const fs::path& where)
{
    std::error_code ec;
    for (auto it = fs::directory_iterator(where, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string(), dir = slashes(it->path());
        if (name.size() != 16 || !name.starts_with("rsunbuilt-") || !std::all_of(name.begin() + 10, name.end(), [](unsigned char c) { return std::isalnum(c); }))
            continue;
        const DWORD is = GetFileAttributesW(it->path().c_str());
        if (is == INVALID_FILE_ATTRIBUTES || !(is & FILE_ATTRIBUTE_DIRECTORY) || (is & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        // whoever uses the folder holds this file and shares it with nobody
        const HANDLE file = CreateFileW(fs::path(dir + lock_name).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            // ended by force before the lock file was there, or when it was gone already
            WIN32_FILE_ATTRIBUTE_DATA about{};
            FILETIME now{};
            GetSystemTimeAsFileTime(&now);
            auto ticks = [](const FILETIME& t) { return (static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
            if (GetFileAttributesExW(it->path().c_str(), GetFileExInfoStandard, &about) && ticks(now) > ticks(about.ftLastWriteTime) + 36000000000ull)
                RemoveDirectoryW(it->path().c_str()); // only an empty one
            continue;
        }
        char text[64] = {};
        DWORD n = 0;
        const bool ours = GetFileType(file) == FILE_TYPE_DISK && ReadFile(file, text, sizeof text, &n, nullptr) && std::string_view(text, n) == lock_text;
        CloseHandle(file);
        if (ours)
            remove_folder(dir);
    }
}

BOOL WINAPI interrupted(DWORD)
{
    stop_processes();
    std::lock_guard l(lock);
    for (auto& [dir, file] : alive)
        remove_folder(dir, file);
    TerminateProcess(GetCurrentProcess(), 130);
    return TRUE;
}

} // namespace

void Scratch::clean_up_on_signals()
{
    SetConsoleCtrlHandler(interrupted, TRUE);
}

Scratch::Scratch()
{
    std::error_code ec;
    const fs::path where = canonical_path(fs::temp_directory_path(), ec);
    if (ec)
        throw std::runtime_error("there is no folder for temporary files");
    static std::once_flag once;
    std::call_once(once, [&] { remove_abandoned(where); });
    std::random_device random;
    {
        std::lock_guard l(lock);
        for (int again = 0; again < 100 && dir_.empty(); ++again) {
            std::string name = "rsunbuilt-";
            for (int k = 0; k < 6; ++k)
                name += "abcdefghijklmnopqrstuvwxyz0123456789"[random() % 36];
            // it has the rights of the folder above, which belongs to the user
            if (CreateDirectoryW((where / name).c_str(), nullptr))
                dir_ = slashes(where / name);
            else if (GetLastError() != ERROR_ALREADY_EXISTS)
                break;
        }
        if (dir_.empty())
            throw std::runtime_error("cannot make a folder for temporary files");
        alive.emplace(dir_, INVALID_HANDLE_VALUE);
    }
    // Nobody else can open the file until this handle is closed, and Windows does
    // that too when the program ends.
    const HANDLE file = CreateFileW(fs::path(dir_ + lock_name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD n = 0;
        WriteFile(file, lock_text.data(), DWORD(lock_text.size()), &n, nullptr);
        std::lock_guard l(lock);
        alive[dir_] = file;
    }
}

Scratch::~Scratch()
{
    std::lock_guard l(lock);
    const HANDLE file = alive[dir_];
    alive[dir_] = INVALID_HANDLE_VALUE;
    remove_folder(dir_, file);
    alive.erase(dir_);
}
