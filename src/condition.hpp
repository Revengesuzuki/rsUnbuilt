// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "scan.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

using Value = long long; // as in an #if, long has 32 bits on Windows

// One thing an #if asks of a macro.
struct Need {
    // Unclear: the name is a whole expression that cannot be worked out, value is
    // 1 if it has to be true and 0 if not
    enum Op { Defined, Undefined, True, False, Unclear, Eq, Ne, Lt, Le, Gt, Ge };
    std::string name;
    Op op = Defined;
    Value value = 0;
    bool operator==(const Need&) const = default;
};

// The state of a macro: not defined, a number, or text that is no number.
struct MacroState {
    bool defined = false;
    std::optional<Value> number;
};
using MacroTable = std::function<MacroState(const std::string&)>;

bool holds(const Need& n, const MacroState& s);

// The ways to make a condition true (or false), each a list of needs that go
// together. Parts that cannot be worked out are left out, so the caller has to
// check with a compiler, or are in it as Unclear. Empty when there is no way.
using Ways = std::vector<std::vector<Need>>;
constexpr size_t most_ways = 16; // more are left out
// now: the values that macros have, for a comparison of two of them.
Ways solve(const std::string& cond, bool want, const MacroTable& now = {});
Ways solve(const Branch& b, bool want, const MacroTable& now = {}); // the condition of one arm, not of those before it
Ways solve_unclear(const Branch& b, bool want);                     // the same with the Unclear parts

// Every need of a and one of b, without combinations that contradict each other.
Ways both(const Ways& a, const Ways& b);

// Name to value for the needs, nullopt for "not defined". False if they contradict.
using Settings = std::map<std::string, std::optional<Value>>;
bool settle(const std::vector<Need>& needs, Settings& out);

// The number in a macro body, following other macros.
MacroState macro_state(const std::map<std::string, std::string>& bodies, const std::string& name);
