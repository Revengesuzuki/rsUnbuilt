// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "system.hpp"
#include "scratch.hpp"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <stdexcept>

namespace fs = std::filesystem;

bool links_allowed = true;

std::unique_ptr<Scratch> Scratch::for_crashes()
{
    if (std::getenv("CLANG_CRASH_DIAGNOSTICS_DIR")) // the user wants to have them
        return {};
    try {
        auto made = std::make_unique<Scratch>();
        set_environment_variable("CLANG_CRASH_DIAGNOSTICS_DIR", made->dir());
        return made;
    } catch (const std::exception&) {
        return {};
    }
}

#ifndef _WIN32
#include <fnmatch.h>

std::string slashes(const fs::path& p) { return p.string(); }

std::string canonical_path(const fs::path& p, std::error_code& ec) { return fs::canonical(p, ec).string(); }

std::string weakly_canonical_path(const fs::path& p, std::error_code& ec) { return fs::weakly_canonical(p, ec).string(); }

bool absolute_path(std::string_view p) { return !p.empty() && p[0] == '/'; }

void link_or_copy(const std::string& target, const std::string& link) { fs::create_symlink(target, link); }

bool copy_file(const std::string& from, const std::string& to)
{
    std::error_code ec;
    return fs::copy_file(from, to, ec);
}

bool is_link(const fs::path& p)
{
    std::error_code ec;
    return fs::is_symlink(p, ec);
}

void set_environment_variable(const char* name, const std::string& value) { setenv(name, value.c_str(), 1); }

void remove_environment_variable(const char* name) { unsetenv(name); }

void ignore_current_folder() {}

bool matches(const std::string& pattern, const std::string& name) { return fnmatch(pattern.c_str(), name.c_str(), 0) == 0; }

#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

std::string slashes(const fs::path& p) { return p.generic_string(); }

std::string canonical_path(const fs::path& p, std::error_code& ec)
{
    ec.clear();
    // no right is asked for, so files that are in use or locked can be named too
    const HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        ec = std::error_code(int(GetLastError()), std::system_category());
        return {};
    }
    std::wstring w(1024, L'\0');
    for (;;) {
        const DWORD n = GetFinalPathNameByHandleW(h, w.data(), DWORD(w.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0)
            ec = std::error_code(int(GetLastError()), std::system_category());
        if (n < w.size()) {
            w.resize(n);
            break;
        }
        w.resize(n + 1);
    }
    CloseHandle(h);
    if (ec)
        return {};
    if (w.starts_with(L"\\\\?\\UNC\\"))
        w.replace(0, 8, L"\\\\");
    else if (w.starts_with(L"\\\\?\\"))
        w.erase(0, 4);
    return slashes(fs::path(w));
}

std::string weakly_canonical_path(const fs::path& p, std::error_code& ec)
{
    fs::path there = fs::absolute(p, ec).lexically_normal(), rest;
    if (ec)
        return {};
    for (;;) {
        const std::string found = canonical_path(there, ec);
        if (!ec)
            return rest.empty() ? found : slashes((fs::path(found) / rest).lexically_normal());
        const fs::path up = there.parent_path();
        if (up == there || up.empty())
            break;
        rest = rest.empty() ? there.filename() : there.filename() / rest;
        there = up;
    }
    ec.clear();
    return slashes(fs::absolute(p, ec).lexically_normal());
}

bool absolute_path(std::string_view p)
{
    auto slash = [](char c) { return c == '/' || c == '\\'; };
    return (p.size() > 2 && p[1] == ':' && slash(p[2])) || (p.size() > 1 && slash(p[0]) && slash(p[1]));
}

bool copy_file(const std::string& from, const std::string& to)
{
    std::error_code ec;
    fs::copy_file(from, to, ec);
    if (!ec) // or the copy could not be removed
        SetFileAttributesW(fs::path(to).c_str(), FILE_ATTRIBUTE_NORMAL);
    return !ec;
}

void link_or_copy(const std::string& target, const std::string& link)
{
    const fs::path from(target), to(link);
    // Administrators may make links, others only with the developer mode of Windows.
    DWORD kind = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    std::error_code ec;
    const bool folder = fs::is_directory(from, ec);
    if (folder)
        kind |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    fs::path native = from;
    native.make_preferred();
    if (links_allowed && CreateSymbolicLinkW(to.c_str(), native.c_str(), kind))
        return;
    if (folder)
        throw std::runtime_error("cannot make a link to the folder " + target + ", Windows allows links in its developer mode");
    // No source file is that large. What a build leaves behind can be.
    if (fs::file_size(from, ec) <= (16u << 20) && !ec)
        copy_file(target, link);
}

bool is_link(const fs::path& p)
{
    WIN32_FIND_DATAW found{};
    const HANDLE h = FindFirstFileW(p.c_str(), &found);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FindClose(h);
    // files that OneDrive has not fetched carry such a mark too, with another number
    return (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (found.dwReserved0 == IO_REPARSE_TAG_SYMLINK || found.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
}

void set_environment_variable(const char* name, const std::string& value) { _putenv_s(name, value.c_str()); }

void remove_environment_variable(const char* name) { _putenv_s(name, ""); }

void ignore_current_folder()
{
    // This takes the place of the current folder. An empty name would do that for this
    // program only, a folder counts for the compilers too.
    wchar_t system[MAX_PATH] = {};
    if (const UINT n = GetSystemDirectoryW(system, MAX_PATH); n == 0 || n >= MAX_PATH || !SetDllDirectoryW(system))
        SetDllDirectoryW(L"");
    set_environment_variable("NoDefaultCurrentDirectoryInExePath", "1");
}

static bool matches_from(std::string_view p, std::string_view s)
{
    size_t i = 0, k = 0, star = p.npos, from = 0;
    while (k < s.size()) {
        if (i < p.size() && p[i] == '*') {
            star = i++;
            from = k;
            continue;
        }
        if (i < p.size() && p[i] == '[') {
            size_t e = i + 1;
            const bool no = e < p.size() && (p[e] == '!' || p[e] == '^');
            e += no;
            bool in = false;
            const size_t first = e;
            for (; e < p.size() && (p[e] != ']' || e == first); ++e) {
                if (e + 2 < p.size() && p[e + 1] == '-' && p[e + 2] != ']') {
                    in |= p[e] <= s[k] && s[k] <= p[e + 2];
                    e += 2;
                } else {
                    in |= p[e] == s[k];
                }
            }
            if (e < p.size() ? in != no : s[k] == '[') {
                i = e < p.size() ? e + 1 : i + 1;
                ++k;
                continue;
            }
        } else if (i < p.size() && (p[i] == '?' || p[i] == s[k])) {
            ++i, ++k;
            continue;
        }
        if (star == p.npos)
            return false;
        i = star + 1;
        k = ++from;
    }
    while (i < p.size() && p[i] == '*')
        ++i;
    return i == p.size();
}

bool matches(const std::string& pattern, const std::string& name) { return matches_from(pattern, name); }
#endif
