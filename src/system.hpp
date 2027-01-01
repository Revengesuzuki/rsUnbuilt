// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
// What Windows does in another way. Paths are kept with "/" everywhere, which
// Windows and its compilers understand too.
#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
constexpr bool on_windows = true;
constexpr char path_separator = ';'; // in PATH
#else
constexpr bool on_windows = false;
constexpr char path_separator = ':';
#endif

// With "/", also when a compiler or Windows writes "\".
std::string slashes(const std::filesystem::path& p);

// Like the functions in std::filesystem. On Windows the names come out as they
// are written on the disk, because there A.h and a.h are one file.
std::string canonical_path(const std::filesystem::path& p, std::error_code& ec);
std::string weakly_canonical_path(const std::filesystem::path& p, std::error_code& ec);

// /usr/include, and C:/include on Windows
bool absolute_path(std::string_view p);

// A symbolic link, or a copy where Windows does not allow links.
extern bool links_allowed; // for the tests
void link_or_copy(const std::string& target, const std::string& link);
bool copy_file(const std::string& from, const std::string& to);

// A symbolic link, and on Windows also a junction.
bool is_link(const std::filesystem::path& p);

void set_environment_variable(const char* name, const std::string& value);
void remove_environment_variable(const char* name);

// No DLL and no program is taken from the current folder, which is one of the
// project. The compilers inherit that. Other systems do not look there.
void ignore_current_folder();

// *, ? and [a-z], where * also takes a "/"
bool matches(const std::string& pattern, const std::string& name);
