// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include "scan.hpp"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Why a never-entered branch is or is not a finding.
enum class Kind {
    Option,        // a person can switch it on or off
    BuiltElsewhere,// the same option is built, only not together with this file
    Platform,      // operating system, processor or compiler
    Probe,         // answered by a configure step
    External,      // comes from a library or system header
    Derived,       // the source sets it from other conditions
    Fallback,      // only supplies default definitions
    Constant,      // #if 0 and the like
    Docs,          // only for a documentation tool
};
const char* kind_name(Kind k);

// Facts about macros that come from reading the project, not from a compiler.
class Project {
public:
    // Reads every source and build file under root. Hidden folders and CMake
    // build folders are left out.
    void load(const std::string& root);

    std::map<std::string, Scan> sources;       // relative path to scan
    std::map<std::string, std::string> hashes; // relative path to source_hash

    // origins: bits from all records. on: single macros seen switched on.
    struct Verdict {
        Kind kind;
        std::string option; // set for Option and BuiltElsewhere
        bool off = false;   // the missing build is the one with the option off
    };
    Verdict judge(const Scan& s, size_t branch, const std::map<std::string, int>& origins,
                  const std::set<std::string>& on, const std::set<std::string>& off) const;

    // file:line where the option is offered or gets its default, empty if nowhere
    std::string declared(const std::string& macro) const;
    // the build file line with -DX=..., for a macro that no #if reads, or empty
    std::string value_from(const std::string& macro) const;

    // compared: the macro is read as a number
    Kind macro_kind(const std::string& m, const std::map<std::string, int>& origins, bool compared) const;
    // No project option changes it: the compiler or a system header sets it, or
    // the source works it out from such macros alone.
    bool fixed(const std::string& m, const std::map<std::string, int>& origins, int depth = 0) const;
    // BUILT_BY, a number that the source picks by compiler, and BUILT_BY_CUDA,
    // one of the numbers it can have. Another value would be a lie.
    bool numbered(const std::string& m) const;
    bool tested(const std::string& m) const { return tested_.count(m) != 0; } // by any #if
    bool names_platforms(const std::string& prefix) const; // some tested macro is the prefix and a known platform
    bool has_default(const std::string& m) const { return defaults_.count(m) != 0; }
    // does a line without a guard set it where only some platforms get to
    bool set_for_platform(const std::string& m) const;
    // named in a configure script that is not from Autoconf
    bool scripted(const std::string& m) const { return scripted_.count(m) != 0; }
    bool configured(const std::string& m) const { return configured_.count(m) != 0 || autoconf_.count(m) != 0; }

private:
    Verdict judge_alone(const Scan& s, size_t branch, const std::map<std::string, int>& origins,
                        const std::set<std::string>& on, const std::set<std::string>& off) const; // whatever is around it
    Verdict another_way(const Branch& b, const std::vector<const Branch*>& tests, Verdict otherwise, const std::map<std::string, int>& origins,
                        const std::set<std::string>& on, const std::set<std::string>& off) const;
    bool wraps_option(const std::string& cond, const std::string& name) const;
    void note_origin(const Scan& s, int branch, const std::string& m, std::string_view define);
    bool platform_made(const std::string& m, int depth) const; // set for some platforms and nothing else
    void find_parts();
    void read_build_file(const std::string& rel, const std::string& text);

    std::set<std::string> tested_;
    std::set<std::string> called_;                // AT_LEAST in #if AT_LEAST(9)
    std::map<std::string, std::string> defaults_; // #ifndef X / #define X
    std::map<std::string, std::string> offered_;  // option(X) and -DX in build files
    std::map<std::string, std::string> values_;   // -DX=... or X=... in a CMake call, where no #if reads X
    std::set<std::string> asked_;                 // the option() ones of those
    std::set<std::string> fixed_;                 // #define X without a guard, or a computed default
    // For those, and for what they are made of: the names in the conditions
    // around the lines or, without any, in the body. "" stands for a plain value.
    std::map<std::string, std::set<std::string>> made_by_;
    std::set<std::string> results_;               // NAME in check_c_source_compiles(... NAME)
    std::set<std::string> configured_;            // #cmakedefine X, or #undef X in a template
    std::set<std::string> scripted_;
    std::set<std::string> docs_;                  // set in the configuration of Doxygen
    std::set<std::string> autoconf_;   // AC_DEFINE([X], ...) and conf.set('X', ...), an option as often as a result
    std::set<std::string> in_code_;               // used outside directives
    std::set<std::string> parts_;                 // #ifdef X, later #undef X in an .inc file: picks a part of it for one #include. And see find_parts
};

// #ifndef X whose first line of its own is #define X
bool header_guard(const Scan& s, const Branch& b);

// Notes which single options the entered branches prove to be on or off in some job.
void learn_states(const Scan& s, std::set<std::string>& on, std::set<std::string>& off);
