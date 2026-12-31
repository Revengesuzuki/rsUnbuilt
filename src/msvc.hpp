// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
// What is different about cl.exe. It has no -fdirectives-only: its /E prints the
// same for a branch with nothing but EMPTY_MACRO(x) in it as for one that it
// skipped. So it reads a copy in which every branch starts with a #pragma, and
// those it prints back.
#pragma once
#include "compdb.hpp"

#include <string>
#include <string_view>
#include <vector>

Style style_of(const std::string& program);

// A command line as Windows programs read it.
std::vector<std::string> split_windows(const std::string& s);

// Options with "-" in front, without those that write a file, and the warnings apart.
std::vector<std::string> plain_cl_args(const std::vector<std::string>& in, std::vector<std::string>& warnings);

// cl.exe makes files for #import and for modules, also with /E and /Zs, in the
// folder where it runs. These options send them to another one.
std::vector<std::string> output_to(const std::string& dir, const std::vector<std::string>& args);

// The text of a source file with the marks in it. Lines keep their numbers.
std::string with_marks(const std::string& text, const std::string& file);

// Is this printed line a mark? file gets the name that with_marks was given.
bool read_mark(std::string_view line, std::string& file, int& branch);

// x.c(12): error C2065: 'a': undeclared identifier  ->  x.c:12:1: error: C2065: ...
std::string gnu_place(const std::string& line);

// "C2039: 'b': is not a member of 'p'" in the words of GCC, which the rest of
// the program knows. source: the line that the message is about.
std::string gnu_words(const std::string& text, const std::string& source);
