// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "try.hpp"
#include "compdb.hpp"
#include "condition.hpp"
#include "history.hpp"
#include "json.hpp"
#include "mirror.hpp"
#include "msvc.hpp"
#include "names.hpp"
#include "preprocess.hpp"
#include "process.hpp"
#include "scan.hpp"
#include "scratch.hpp"
#include "system.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

namespace fs = std::filesystem;

namespace {

// From harmless to certain.
enum class State { NotEntered, Compiles, Elsewhere, Foreign, Refused, NeedsMore, Unnamed, Broken };
constexpr size_t states = 8;

// What it takes to see an error again.
struct Trace {
    Settings settings;
    size_t command = 0;
    std::vector<CompilerError> errors;
    std::vector<std::pair<Site, std::pair<std::string, std::optional<Value>>>> lines; // that had to be changed
};

struct Attempt {
    State state = State::NotEntered;
    std::string flags;
    std::vector<std::string> errors;
    size_t entered = 0;
    Trace trace{}; // if the state is an alarm
};

// Switches that open some branches, and those compile.
struct Way {
    Settings settings;
    std::set<const Place*> places;
    std::vector<size_t> commands; // that were looked at
    bool changes = false;         // flags are not enough, a header has to be changed
};

struct Result {
    Attempt shown;
    size_t wanted = 0, commands = 0;
    std::vector<Way> good;
};

using Flags = std::vector<std::string>;

Flags to_flags(const Settings& s)
{
    Flags out;
    for (auto& [name, v] : s)
        out.push_back(v ? "-D" + name + (*v == 1 ? "" : "=" + std::to_string(*v)) : "-U" + name);
    return out;
}

std::string join(const Flags& f)
{
    std::string out;
    for (auto& x : f)
        out += (out.empty() ? "" : " ") + x;
    return out;
}

std::string print(const CompilerError& e)
{
    return e.file + (e.line ? ":" + std::to_string(e.line) : "") + ": " + (e.said.empty() ? e.text : e.said);
}

bool cplusplus(const Command& c)
{
    const std::string ext = fs::path(c.file).extension().string();
    for (const char* a : {"-TC", "-TP"})
        if (c.style != Style::Gnu && std::find(c.args.begin(), c.args.end(), a) != c.args.end())
            return a[2] == 'P';
    return !(ext == ".c" || ext == ".m") || fs::path(c.args[0]).filename().string().find("++") != std::string::npos;
}

std::string line_of(const std::string& file, int line)
{
    std::ifstream in(file, std::ios::binary);
    std::string l;
    for (int n = 0; n < line; ++n)
        if (!std::getline(in, l))
            return {};
    return l;
}

// Is there an #error in this line?
bool error_line(const std::string& file, int line) { return directive(line_of(file, line)) == "error"; }

// The errors without the lines around them. Empty when the file compiles.
// strict: calls of undeclared functions count, newer compilers refuse them in C.
using Errors = std::vector<CompilerError>;

// When there is no need to hear the rest of the errors.
struct Limit {
    Errors again;                // all of these came once more
    const Finding* in = nullptr; // or this many in the code of an option
    size_t most = 0;             // 0: any number
    std::set<std::pair<int, std::string>> counted; // line and text of those from other commands
};

bool inside(const Finding& g, const CompilerError& e)
{
    return e.handed || std::any_of(g.places.begin(), g.places.end(), [&](const Place& p) { return p.file == e.file && p.line < e.line && e.line <= p.end; });
}

// GCC places an error from a macro at its definition, Clang at its use. If the
// option's own code holds the definition, that is the place.
void blame(const Finding& g, CompilerError& e)
{
    if (inside(g, e))
        return;
    for (auto& [file, line] : e.macros)
        if (CompilerError at{file, line, e.text, e.earlier, e.value, e.declared, {}, 0}; inside(g, at)) {
            e = at;
            return;
        }
}

// The compiler is stopped at the limit, and the answer is nullopt.
// warnings: as the build has them, -Werror included.
std::optional<Errors> compile(const Command& c, const Flags& flags, const std::string& root, bool strict, const Limit& limit, bool warnings = false)
{
    std::vector<std::string> args = c.args;
    args.insert(args.end(), flags.begin(), flags.end());
    const bool cl = c.style == Style::Cl;
    std::optional<Scratch> made; // files that nobody asked for
    if (cl) { // it stops after 100 errors by itself
        const auto to = output_to(made.emplace().dir(), args);
        args.insert(args.end(), to.begin(), to.end());
        args.insert(args.end(), {"-nologo", "-Zs", warnings ? "-wd4068" : "-w"});
    } else if (c.style == Style::ClangCl) {
        args.insert(args.begin() + 1, {"-Zs", "-clang:-fdiagnostics-color=never", "-clang:-fdiagnostics-format=clang", warnings ? "-Wfatal-errors" : "-clang:-ferror-limit=100"});
    } else {
        // gcc looks for a similar name with every error, so thousands of them take minutes
        args.insert(args.end(), {"-fsyntax-only", "-fdiagnostics-color=never", warnings ? "-Wfatal-errors" : "-fmax-errors=100"}); // Clang has a warning about the last one
    }
    if (warnings)
        args.insert(args.end(), c.warnings.begin(), c.warnings.end());
    if (cl && strict)
        args.push_back("-we4013");
    else if (!cl && (strict || !warnings))
        args.push_back(strict ? "-Werror=implicit-function-declaration" : "-w");
    // one message, in the form of GCC
    auto read = [&](std::string l, CompilerError& e) {
        if (!cl)
            return parse_error(l, e);
        if (!parse_error(gnu_place(l), e))
            return false;
        e.said = e.text;
        e.text = gnu_words(e.text, line_of(real_path(c, e.file), e.line));
        return true;
    };
    auto place = [&](const std::string& f) {
        std::string s = real_path(c, f);
        return s.rfind(root + "/", 0) == 0 ? s.substr(root.size() + 1) : s;
    };
    std::vector<bool> again(limit.again.size());
    std::set<std::pair<int, std::string>> found = limit.counted;
    size_t at = 0;
    bool stopped = false;
    auto enough = [&](const std::string& text) {
        for (size_t e; (e = text.find('\n', at)) != text.npos; at = e + 1) {
            CompilerError x;
            if (!read(text.substr(at, e - at), x))
                continue;
            x.file = place(x.file);
            for (size_t k = 0; k < again.size(); ++k)
                if (const CompilerError& a = limit.again[k]; a.line == x.line && a.file == x.file && x.text.rfind(a.text, 0) == 0)
                    again[k] = true;
            if (limit.most && inside(*limit.in, x))
                found.emplace(x.line, x.text);
        }
        const bool all = !again.empty() && std::find(again.begin(), again.end(), false) == again.end();
        return stopped = all || (limit.most && found.size() >= limit.most);
    };
    const bool limited = limit.most || !again.empty();
    ProcessResult p = run_process(args, c.dir, [](std::string_view) {}, limited ? enough : std::function<bool(const std::string&)>(), cl);
    if (stopped)
        return std::nullopt;
    Errors out;
    if (p.status == 0)
        return out;
    std::istringstream in(p.errors);
    std::string first;
    for (std::string l; std::getline(in, l);) {
        CompilerError e;
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        const std::string line = l;
        if (cl)
            l = gnu_place(l);
        if (read(line, e)) {
            // clang leaves the word away
            if (e.text.rfind("#error", 0) != 0 && error_line(real_path(c, e.file), e.line))
                e.text = "#error " + e.text;
            e.file = place(e.file);
            if (size_t w = e.text.find(" [-W"); w != l.npos)
                e.text.erase(w);
            out.push_back(e);
        } else if (size_t n = l.find(": note: "); n != l.npos && !out.empty()) {
            if (std::string t = l; cl && out.back().said.starts_with("C2039") && l.find("see declaration of", n) != l.npos && parse_error(t.replace(n, 8, ": error: "), e))
                if (const std::string there = line_of(real_path(c, e.file), e.line); there.find("namespace") != there.npos) {
                    const std::string words = gnu_words(out.back().said, "namespace"); // 'x' is not a member of 'a::b'
                    const size_t q = words.rfind('\'', words.size() - 2);
                    std::string name = words.substr(q + 1, words.size() - q - 2);
                    name.erase(0, name.rfind("::") == name.npos ? 0 : name.rfind("::") + 2);
                    if (there.find("namespace " + name) != there.npos)
                        out.back().text = words;
                }
            if (l.find("previous", n) != l.npos || l.find("originally", n) != l.npos)
                if (parse_error(l.replace(n, 8, ": error: "), e) && out.back().earlier.empty())
                    out.back().earlier = place(e.file), out.back().earlier_line = e.line;
            if ((out.back().text.find("arguments to function") != l.npos || out.back().text.find("no matching function") != l.npos)
                && (l.find("declared here", n) != l.npos || l.find("see declaration of", n) != l.npos || l.find("candidate", n) != l.npos))
                if (std::string t = l; parse_error(t.replace(n, 8, ": error: "), e)) // std::min has more than one
                    out.back().declared = out.back().declared.empty() ? place(e.file) : "?";
            out.back().value |= l.rfind("<command line>:", 0) == 0; // clang: expanded from macro
            if (l.find("expanded from macro", n) != l.npos || l.find("in expansion of macro", n) != l.npos || l.find("in definition of macro", n) != l.npos)
                if (parse_error(l.replace(l.find(": note: "), 8, ": error: "), e))
                    out.back().macros.emplace_back(place(e.file), e.line);
        } else if (const char* p = "<command-line>: error: "; l.rfind(p, 0) == 0) {
            out.push_back({"<command-line>", 0, l.substr(std::string_view(p).size()), {}, true, {}, {}, 0});
        } else if (first.empty() && (cl ? l.find(" error ") != l.npos || l.find("fatal error") != l.npos : l.find("error") != l.npos)) {
            first = l;
        }
    }
    if (out.empty())
        out.push_back({c.file, 0, first.empty() ? "the compiler failed without a message" : first, {}, false, {}, {}, 0});
    return out;
}

Errors compile(const Command& c, const Flags& flags, const std::string& root, bool strict) { return *compile(c, flags, root, strict, Limit{}); }

bool asks_for_file(const std::string& t)
{
    return t.find("No such file") != t.npos || t.find("file not found") != t.npos || t.rfind("#include expects", 0) == 0
        || t.rfind("empty filename", 0) == 0
        || (t.rfind("expected ", 0) == 0 && t.find("FILENAME") != t.npos);
}

bool keyword(const std::string& w)
{
    static const std::set<std::string> all = {"static", "const", "struct", "union", "enum", "class", "extern", "volatile", "unsigned", "signed",
                                              "int", "char", "long", "short", "void", "float", "double", "return", "sizeof", "inline", "register"};
    return all.count(w) != 0;
}

bool hash_error(const std::string& t) { return t.rfind("#error", 0) == 0; }

bool seen_inside(const std::map<std::string, Lines>& files, const Place& p, const Scan& s)
{
    auto it = files.find(p.file);
    if (it == files.end())
        return false;
    for (const Branch& b : s.branches)
        if (b.line >= p.line && b.end <= p.end)
            for (int l : b.own)
                if (size_t(l) < it->second.size() && it->second[size_t(l)])
                    return true;
    return false;
}

MacroTable table(const std::map<std::string, std::string>& bodies)
{
    return [&bodies](const std::string& n) { return macro_state(bodies, n); };
}

std::map<std::string, std::string> bodies_of(const Preprocessed& p)
{
    std::map<std::string, std::string> out;
    for (auto& [n, d] : p.definitions)
        if (!d.gone)
            out.emplace(n, d.body);
    return out;
}

// Tries one option. Nothing here is shared with another option but the
// read-only facts and the pool of mirrors.
class Trier {
public:
    // What is known about a command before anything is changed. Filled when an
    // option asks for it, most commands are never needed.
    struct Base {
        std::once_flag compiled, copied, listed, weighed;
        bool strict = false;                  // may it be compiled in the strict way
        bool warned = false;                  // and with the warnings that the build asks for
        std::atomic<bool> copy_works = false; // in a copy of the project
        std::map<std::string, std::string> bodies; // the macros that conditions can lead to
        std::map<std::string, Site> from_project;  // where a project file sets one or takes it away
        std::set<std::string> read;                // project files
        std::map<std::string, int> outside;        // families of the macros in system headers
        std::set<std::string> words;               // that the source file itself uses
    };
    struct Facts {
        const Analysis& a;
        std::string root, build;
        std::vector<Command> commands;
        std::vector<std::vector<std::string>> reads;
        std::vector<std::map<Site, int>> close; // #if lines: 2 if the command gets to it, 1 if it may
        std::vector<size_t> cost;          // lines that the preprocessor lets through
        std::vector<Lines> own;            // what is compiled of the source file itself
        std::vector<std::string> problems;
        std::unique_ptr<Base[]> bases;
        std::mutex lock;
        std::vector<std::unique_ptr<Mirror>> mirrors;
        std::unique_ptr<Mirror> marked; // cl.exe reads this copy when it preprocesses
        std::unordered_map<std::string, Errors> answers; // by command, switches and changed lines; options often ask the same

        Command to_read(size_t i) const { return marked && commands[i].style == Style::Cl ? marked->inside(commands[i]) : commands[i]; }

        std::string own_file(size_t i) const // relative to root, or empty
        {
            const std::string file = real_path(commands[i], commands[i].file);
            return file.rfind(root + "/", 0) == 0 ? file.substr(root.size() + 1) : std::string();
        }

        // Does the command compile as it is?
        bool usable(size_t i)
        {
            Base& b = bases[i];
            std::call_once(b.compiled, [&] {
                const Command& c = commands[i];
                if (!cplusplus(c) && compile(c, {}, root, true).empty())
                    b.strict = true;
                else if (auto e = compile(c, {}, root, false); !e.empty())
                    problems[i] = print(e[0]);
            });
            return problems[i].empty();
        }

        // Does it compile with -Werror, if the build has that? For a plan.
        void weigh_warnings(size_t i)
        {
            Base& b = bases[i];
            std::call_once(b.weighed, [&] { b.warned = usable(i) && compile(commands[i], {}, root, b.strict, {}, true)->empty(); });
        }

        // Does the source file itself use this name, in code that is compiled?
        bool mentions(size_t i, const std::string& name)
        {
            Base& b = bases[i];
            std::call_once(b.listed, [&] {
                const auto s = a.project.sources.find(own_file(i));
                if (s == a.project.sources.end())
                    return;
                const auto& lines = s->second.lines;
                for (size_t n = 0; n < lines.size() && n + 1 < own[i].size(); ++n)
                    if (own[i][n + 1])
                        for (auto& w : identifiers(lines[n]))
                            b.words.insert(w);
            });
            return b.words.count(name) != 0;
        }

        int near(size_t i, const Place& p) const
        {
            const auto x = close[i].find({p.file, p.line});
            return x == close[i].end() ? 0 : x->second;
        }

        const Base& base(size_t i) const { return bases[i]; }

        void learn(Base& b, const Preprocessed& p) const
        {
            for (auto& [f, l] : p.files)
                b.read.insert(f);
            std::vector<std::string> todo;
            for (auto& [n, d] : p.definitions) {
                const bool ours = d.file.rfind(root + "/", 0) == 0 || (!build.empty() && d.file.rfind(build + "/", 0) == 0);
                if (a.project.tested(n)) {
                    todo.push_back(n);
                    if (ours)
                        b.from_project.emplace(n, Site{d.file, d.line});
                }
                if (!ours && !d.file.empty() && n[0] != '_')
                    if (const std::string f = family(n); !f.empty())
                        ++b.outside[f];
            }
            while (!todo.empty()) {
                const auto d = p.definitions.find(todo.back());
                todo.pop_back();
                if (d != p.definitions.end() && !d->second.gone && b.bodies.emplace(d->first, d->second.body).second)
                    for (auto& w : identifiers(d->second.body))
                        todo.push_back(w);
            }
        }
    };

    Trier(Facts& f, Names& names, const Finding& g) : f_(f), names_(names), g_(g) {}

    Result run()
    {
        Result r;
        r.wanted = g_.places.size();
        choose();
        r.commands = chosen_.size();
        if (chosen_.empty())
            return r;
        with_these(r);
        // a header can be closed to one file and open to another
        for (size_t k = 0; k < most_others && entered_.empty() && another(); ++k)
            with_these(r);
        r.shown.entered = entered_.size();
        r.good = std::move(good_);
        give_back();
        return r;
    }

    // What some commands say when all of these macros are set, whoever asked for them.
    // change: also in the headers that set them again.
    struct Together {
        std::set<const Place*> places;                        // of the finding that are open
        std::vector<std::pair<size_t, std::string>> failures; // command and its first error
        std::set<std::string> changes;                        // lines of headers that had to be another
    };
    Together together(const Settings& s, const std::vector<size_t>& which, bool change)
    {
        use(which);
        Together out;
        Seen seen;
        std::set<std::string> where;
        const bool copy = change && change_headers(s, where, which, seen);
        const Flags flags = to_flags(s);
        for (size_t k = 0; k < which.size(); ++k) {
            if (seen.size() <= k)
                seen.push_back(preprocess(to_read(which[k], copy), f_.root, f_.build, flags));
            for (auto& p : g_.places)
                if (seen_inside(seen[k].files, p, scan(p)))
                    out.places.insert(&p);
            const Base& b = f_.base(which[k]);
            if (const auto errors = compile(command(which[k], copy), flags, f_.root, b.strict, {}, b.warned); !errors->empty())
                out.failures.emplace_back(which[k], print(errors->front()));
        }
        if (copy)
            for (auto& [at, x] : redefined_)
                out.changes.insert((ours(at.file) ? at.file.substr(f_.root.size() + 1) : at.file) + ":" + std::to_string(at.line) + "  "
                                   + (x.second ? "#define " + x.first + " " + std::to_string(*x.second) : "without the #define of " + x.first));
        give_back();
        return out;
    }

private:
    void use(const std::vector<size_t>& which)
    {
        read_.clear();
        bodies_.clear();
        from_project_.clear();
        for (size_t i : which) {
            const Base& b = f_.base(i);
            read_.insert(b.read.begin(), b.read.end());
            bodies_.insert(b.bodies.begin(), b.bodies.end());
            for (auto& [n, site] : b.from_project)
                from_project_.insert(n);
        }
    }

    void with_these(Result& r)
    {
        use(chosen_);

        shut_.clear();
        for (const Place& p : g_.places)
            if (std::none_of(chosen_.begin(), chosen_.end(), [&](size_t i) { return f_.near(i, p) == 2; }))
                shut_.insert(&scan(p));

        std::set<std::string> done;
        auto go = [&](const Settings& s) {
            const Flags flags = to_flags(s);
            if (flags.empty() || done.size() >= most_attempts || !done.insert(join(flags)).second)
                return;
            const std::vector<size_t> all = chosen_; // commands that are done need no second look
            settled_ = entered_;
            std::erase_if(chosen_, [&](size_t i) {
                return std::none_of(g_.places.begin(), g_.places.end(), [&](const Place& p) {
                    return !settled_.count(&p) && std::find(f_.reads[i].begin(), f_.reads[i].end(), p.file) != f_.reads[i].end();
                });
            });
            if (!chosen_.empty())
                keep(r, loose_ ? excuse(attempt(s)) : attempt(s));
            chosen_ = all;
        };
        // the plainest way first, then what is left
        std::vector<std::pair<const Place*, Settings>> todo;
        auto collect = [&](bool suspicious) {
            todo.clear();
            for (const Place& p : g_.places)
                for (Settings& s : plan(scan(p), int(p.branch), true, suspicious))
                    todo.emplace_back(&p, std::move(s));
            std::stable_sort(todo.begin(), todo.end(), [](auto& a, auto& b) { return a.second.size() < b.second.size(); });
        };
        collect(false);
        for (auto& [p, s] : todo)
            if (!entered_.count(p) && r.shown.state < State::Unnamed)
                go(s);
        if (entered_.empty()) { // the plain way, whatever the condition says
            Settings all;
            for (auto& n : option_names())
                all[n] = g_.off ? std::optional<Value>(0) : std::optional<Value>(1);
            go(all);
        }
        if (entered_.empty()) {
            insist_ = true;
            collect(true);
            insist_ = false;
            for (auto& [p, s] : todo)
                if (entered_.empty())
                    go(s);
        }
        if (entered_.empty()) { // a source file sets the macro, for a header that it includes or as its own default
            loose_ = true;
            done.clear();
            collect(false);
            for (auto& [p, s] : todo)
                if (entered_.empty())
                    go(s);
            loose_ = false;
        }
    }

    // The project made up its mind there, so errors are no alarm.
    Attempt excuse(Attempt a) const
    {
        if (a.state == State::NotEntered || a.state == State::Compiles || a.state == State::NeedsMore)
            return a;
        a.state = State::Refused;
        for (auto& [at, x] : redefined_)
            if (!header(at.file)) {
                a.errors.insert(a.errors.begin(), x.first + " is set by " + (ours(at.file) ? at.file.substr(f_.root.size() + 1) : at.file) + ":" + std::to_string(at.line));
                break;
            }
        return a;
    }

    static constexpr size_t most_others = 2, most_attempts = 6, most_candidates = 12, most_rounds = 5;
    static constexpr int most_depth = 3; // macros that set macros

    Facts& f_;
    Names& names_;
    const Finding& g_;
    std::vector<size_t> chosen_;
    std::set<size_t> used_; // chosen now or before
    std::map<std::string, std::string> bodies_; // macros before anything is changed
    std::set<std::string> from_project_;        // those that a project file sets or takes away
    std::set<std::string> read_;                // project files that the commands read
    std::unique_ptr<Mirror> mirror_;
    std::set<const Place*> entered_;
    std::vector<Way> good_;
    std::set<const Place*> settled_; // entered by an earlier attempt
    std::set<const Scan*> shut_; // with a place that these commands do not get near
    bool insist_ = false; // options around the branch are set even if they seem to be right
    bool loose_ = false; // any line of a source file may be changed

    const Scan& scan(const Place& p) const { return f_.a.project.sources.at(p.file); }

    std::vector<std::string> option_names() const
    {
        std::vector<std::string> out;
        std::istringstream in(g_.option);
        for (std::string w; in >> w;)
            if (w != "+")
                out.push_back(w);
        return out;
    }

    static void keep(Result& r, Attempt a)
    {
        if (a.state >= r.shown.state)
            if (a.state != r.shown.state || r.shown.flags.empty())
                r.shown = std::move(a);
    }

    // A few commands that together read every place. The best one compiles the
    // file itself, or gets as far as the #if, or has the least to compile.
    void choose()
    {
        for (auto& p : g_.places) {
            auto has = [&](size_t i) { return std::find(f_.reads[i].begin(), f_.reads[i].end(), p.file) != f_.reads[i].end(); };
            if (std::any_of(chosen_.begin(), chosen_.end(), has))
                continue;
            std::vector<size_t> all;
            for (size_t i = 0; i < f_.commands.size(); ++i)
                if (has(i))
                    all.push_back(i);
            // errors in a macro show up where it is used
            std::vector<std::string> macros;
            const Scan& s = scan(p);
            for (int l = p.line; l <= p.end && size_t(l) <= s.lines.size(); ++l)
                if (std::string_view rest; directive(s.lines[size_t(l) - 1], &rest) == "define")
                    if (auto ids = identifiers(rest); !ids.empty())
                        macros.push_back(ids[0]);
            auto rank = [&](size_t i) {
                const std::string& file = f_.commands[i].file;
                const bool own = file.ends_with(p.file);
                const auto unused = own ? 0 : std::count_if(macros.begin(), macros.end(), [&](auto& m) { return !f_.mentions(i, m); });
                return std::tuple(!own, -f_.near(i, p), unused, fs::path(file).stem() != fs::path(p.file).stem(), f_.cost[i]);
            };
            std::vector<std::pair<decltype(rank(0)), size_t>> order;
            for (size_t i : all)
                order.emplace_back(rank(i), i);
            std::sort(order.begin(), order.end());
            auto pick = std::find_if(order.begin(), order.end(), [&](auto& x) { return f_.usable(x.second); });
            if (pick != order.end())
                chosen_.push_back(pick->second);
        }
        used_.insert(chosen_.begin(), chosen_.end());
    }

    // one more command that reads the first place, in the order of the database
    bool another()
    {
        const Place& p = g_.places[0];
        // #if X && defined(__float_version__): some commands may bring the second
        // one, which none did so far
        const Scan& s = scan(p);
        std::set<std::string> asked;
        for (int b = int(p.branch); b >= 0; b = s.branches[size_t(b)].parent)
            for (auto& w : identifiers(s.branches[size_t(b)].cond))
                asked.insert(w);
        for (size_t i : used_)
            for (auto& [n, body] : f_.base(i).bodies)
                asked.erase(n);
        auto brings = [&](size_t i) {
            return std::any_of(f_.commands[i].args.begin(), f_.commands[i].args.end(), [&](const std::string& a) {
                return a.rfind("-D", 0) == 0 && asked.count(a.substr(2, a.find('=') == a.npos ? a.npos : a.find('=') - 2));
            });
        };
        std::vector<std::pair<int, size_t>> order; // best first
        for (size_t i = 0; i < f_.commands.size(); ++i)
            if (std::find(f_.reads[i].begin(), f_.reads[i].end(), p.file) != f_.reads[i].end() && !used_.count(i))
                order.emplace_back(-f_.near(i, p) - (brings(i) ? 3 : 0), i);
        std::sort(order.begin(), order.end());
        for (auto& [rank, i] : order)
            if (f_.usable(i)) {
                chosen_ = {i};
                used_.insert(i);
                return true;
            }
        return false;
    }

    // What has to be set so that a compiler gets into the branch. More than one
    // answer when the condition has an ||. for_option: names of the option are
    // always set, even if they seem to be right already.
    // suspicious: do not trust the known values of macros that the project sets,
    // they are the ones at the end of the file.
    // direct: also allow macros that the source sets itself.
    std::vector<Settings> plan(const Scan& s, int branch, bool for_option, bool suspicious = false, bool direct = false)
    {
        Ways w = path(s, branch, 0);
        if (direct)
            for (auto& way : path(s, branch, most_depth))
                if (std::find(w.begin(), w.end(), way) == w.end())
                    w.push_back(way);
        return settings(w, for_option, suspicious);
    }

    // The settings that the ways need and the macros do not have yet.
    std::vector<Settings> settings(const Ways& w, bool for_option, bool suspicious = false) const
    {
        const std::vector<std::string> names = option_names();
        const MacroTable now = table(bodies_);
        auto asks_for_it = [&](const std::vector<Need>& way) {
            return std::any_of(way.begin(), way.end(), [&](const Need& n) { return std::find(names.begin(), names.end(), n.name) != names.end(); });
        };
        // #if defined(HAVE_PIPE) || defined(WITH_PIPES): the other way in is not about the option
        const bool only_mine = for_option && std::any_of(w.begin(), w.end(), asks_for_it);
        std::vector<Settings> out;
        for (auto& way : w) {
            if (only_mine && !asks_for_it(way))
                continue;
            std::set<std::string> change;
            bool possible = true;
            for (const Need& n : way) {
                const bool mine = for_option && std::find(names.begin(), names.end(), n.name) != names.end();
                if (!mine && holds(n, now(n.name)) && !(suspicious && from_project_.count(n.name)))
                    continue;
                change.insert(n.name);
                const Kind k = f_.a.project.macro_kind(n.name, f_.a.origins, false);
                if (!mine && (n.op == Need::Undefined || n.op == Need::False) && names_.guards(n.name))
                    possible = false; // it says that the header was read
                possible &= mine || !(k == Kind::Docs || f_.a.project.fixed(n.name, f_.a.origins) || (n.op >= Need::Eq && f_.a.project.numbered(n.name)));
            }
            std::vector<Need> needs;
            for (const Need& n : way)
                if (change.count(n.name))
                    needs.push_back(n);
            Settings all;
            if (!possible || needs.empty() || !settle(needs, all))
                continue;
            for (auto& [n, v] : all) // the default would come back after -U
                if (!v && f_.a.project.has_default(n)) {
                    const MacroState zero{true, 0};
                    if (std::all_of(needs.begin(), needs.end(), [&](const Need& x) { return x.name != n || holds(x, zero); }))
                        v = 0;
                }
            if (std::find(out.begin(), out.end(), all) == out.end())
                out.push_back(all);
        }
        return out;
    }

    // Does an arm up to this one read a macro that the ways are about?
    static bool concerns(const Scan& s, const Branch& b, const Ways& w)
    {
        std::set<std::string> names;
        for (auto& way : w)
            for (const Need& n : way)
                names.insert(n.name);
        return std::any_of(s.branches.begin(), s.branches.end(), [&](const Branch& x) {
            const auto ids = identifiers(x.cond);
            return x.chain == b.chain && x.line <= b.line && std::any_of(ids.begin(), ids.end(), [&](auto& n) { return names.count(n) != 0; });
        });
    }

    // Some job enters this branch, but not these commands, or not any more when
    // the option is on. Would an option do it?
    bool opened_by_option(const Scan& s, const Branch& b, const MacroTable& now) const
    {
        if (!shut_.count(&s) && !insist_)
            return false;
        const Ways w = solve(b, true, now);
        return std::any_of(w.begin(), w.end(), [&](auto& way) {
            return std::all_of(way.begin(), way.end(), [&](const Need& n) { return (holds(n, now(n.name)) && !insist_) || f_.a.project.macro_kind(n.name, f_.a.origins, false) == Kind::Option; });
        });
    }

    // The needs of a branch and of the branches around it. An entered one can
    // close again when a macro in its own condition changes.
    Ways path(const Scan& s, int branch, int depth)
    {
        const MacroTable now = table(bodies_);
        Ways w = {{}};
        for (int i = branch; i >= 0; i = s.branches[size_t(i)].parent) {
            const Branch& b = s.branches[size_t(i)];
            if (i != branch && (header_guard(s, b) || (b.entered && !concerns(s, b, w) && !opened_by_option(s, b, now))))
                continue;
            for (const Branch& x : s.branches) {
                if (x.chain != b.chain || x.line > b.line || x.kind == "else")
                    continue;
                w = both(w, solve(x, x.line == b.line, now));
            }
        }
        if (depth >= most_depth)
            return w;
        // a macro that the source sets from other conditions is no switch, those conditions are
        const std::vector<std::string> names = option_names();
        Ways out;
        for (auto& way : w) {
            Ways here = {{}};
            for (const Need& n : way) {
                Ways origin;
                if ((n.op == Need::Undefined || n.op == Need::False) && !holds(n, now(n.name))) {
                    origin = left_alone(n, names_.defines(n.name));
                    for (auto& o : origin)
                        o.push_back(n);
                    origin.insert(origin.begin(), {n}); // or change the line
                }
                if (n.op != Need::Undefined && !holds(n, {}) && std::find(names.begin(), names.end(), n.name) != names.end()) {
                    // #if defined(X) && !defined(Y), #undef X
                    origin = left_alone(n, names_.undefs(n.name));
                    for (auto& o : origin)
                        o.push_back(n);
                    origin.insert(origin.begin(), {n});
                }
                if ((n.op == Need::Defined || n.op == Need::True) && !holds(n, now(n.name)) && std::find(names.begin(), names.end(), n.name) == names.end()
                    && f_.a.project.macro_kind(n.name, f_.a.origins, false) == Kind::Derived)
                    for (const Site& d : names_.defines(n.name)) {
                        const Scan& other = f_.a.project.sources.at(d.file);
                        const int b = Names::branch_at(other, d.line);
                        if (b < 0)
                            continue;
                        for (auto& o : path(other, b, depth + 1))
                            if (origin.size() < 4)
                                origin.push_back(o);
                    }
                if (!possible(origin))
                    origin.clear(); // only another platform sets it, but it can be set
                Ways next = both(here, origin.empty() ? Ways{{n}} : origin);
                if (next.empty())
                    next = both(here, {{n}});
                here = std::move(next);
            }
            for (auto& x : here)
                if (out.size() < 16)
                    out.push_back(x);
        }
        return out;
    }

    // The ways to stay out of every branch that sets the macro, or takes it
    // away, now or when it has the value that is needed. None if one of the
    // lines stands in the open.
    Ways left_alone(const Need& n, const std::vector<Site>& sites)
    {
        Ways out = {{}};
        size_t lines = 0;
        for (const Site& d : sites) {
            const Scan& s = f_.a.project.sources.at(d.file);
            const int b = Names::branch_at(s, d.line);
            bool about = false;
            for (int i = b; i >= 0 && !about; i = s.branches[size_t(i)].parent)
                about = concerns(s, s.branches[size_t(i)], {{n}});
            if (b >= 0 && !s.branches[size_t(b)].entered && !(about && read_.count(d.file)))
                continue;
            Ways one;
            for (int i = b; i >= 0; i = s.branches[size_t(i)].parent)
                if (const Branch& x = s.branches[size_t(i)]; !header_guard(s, x))
                    for (auto& way : avoid(s, i))
                        if (std::none_of(way.begin(), way.end(), [&](const Need& w) { return w.name == n.name; }))
                            one.push_back(way);
            out = both(out, one);
            ++lines;
        }
        return lines ? out : Ways{};
    }

    // The ways not to enter a branch: its own condition is false or an earlier arm is taken.
    Ways avoid(const Scan& s, int branch) const
    {
        const MacroTable now = table(bodies_);
        const Branch& b = s.branches[size_t(branch)];
        Ways out;
        for (const Branch& x : s.branches) {
            if (x.chain != b.chain || x.line > b.line || x.kind == "else")
                continue;
            const Ways w = solve(x, x.line != b.line, now);
            out.insert(out.end(), w.begin(), w.end());
        }
        return out;
    }

    struct Look {
        std::set<const Place*> places;
        std::vector<CompilerError> errors; // of all commands that got into a place
        std::vector<size_t> starts;        // index of each command's first error
        std::map<std::string, Lines> files;
        std::set<std::string> where;       // changed lines, when this is about a copy
        size_t inside = 0, refusals = 0; // refusals: #error lines
        bool useless = false;
        // fewer errors in the option's own code count more than new ones elsewhere
        bool better(const Look& than) const
        {
            if (refusals != than.refusals)
                return refusals < than.refusals;
            return inside != than.inside ? inside < than.inside : inside == 0 && errors.size() < than.errors.size();
        }
        bool has(const CompilerError& e) const
        {
            return std::any_of(errors.begin(), errors.end(), [&](auto& x) { return x.file == e.file && x.line == e.line && x.text == e.text; });
        }
        bool asks() const
        {
            return std::any_of(errors.begin(), errors.end(), [](auto& e) { return asks_for_file(e.text); });
        }
    };

    // What the preprocessor said for each of some commands. Several steps need it.
    using Seen = std::vector<Preprocessed>;

    Command command(size_t i, bool copy) const { return copy ? mirror_->inside(f_.commands[i]) : f_.commands[i]; }
    Command to_read(size_t i, bool copy) const { return copy ? mirror_->inside(f_.commands[i]) : f_.to_read(i); }

    // sites: lines of which one has to be reached, or there is no need to compile
    // limit: for all commands together
    Look look(const Settings& s, bool copy, const std::vector<size_t>& which, Seen& seen, const std::set<Site>& sites = {}, const Limit& limit = {}) const
    {
        Look l;
        const Flags flags = to_flags(s);
        for (size_t k = 0; k < which.size(); ++k) {
            const size_t i = which[k];
            const Command c = command(i, copy);
            if (seen.size() <= k)
                seen.push_back(preprocess(to_read(i, copy), f_.root, f_.build, flags, touches(s)));
            const Preprocessed& p = seen[k];
            bool here = false;
            for (auto& pl : g_.places)
                if (!settled_.count(&pl) && seen_inside(p.files, pl, scan(pl)))
                    l.places.insert(&pl), here = true;
            l.starts.push_back(l.errors.size());
            auto reached = [&](const Site& x) {
                auto f = p.files.find(x.file);
                return f != p.files.end() && size_t(x.line) < f->second.size() && f->second[size_t(x.line)];
            };
            l.useless = p.problem.empty() && !sites.empty() && std::none_of(sites.begin(), sites.end(), reached);
            if (l.useless)
                return l;
            const bool quiet = !here && p.problem.empty(); // nothing in there can concern this option
            Limit now = limit;
            for (auto& e : l.errors)
                if (limit.most && inside(g_, e))
                    now.counted.emplace(e.line, e.text);
            auto errors = quiet ? Errors() : ask(i, flags, copy, now);
            if (!errors) {
                l.useless = true;
                return l;
            }
            for (CompilerError& e : *errors)
                if (blame(g_, e), e.handed = handed_over(e); (here || inside(g_, e) || asks_for_file(e.text) || hash_error(e.text)) && !l.has(e)) {
                    l.inside += inside(g_, e);
                    l.refusals += hash_error(e.text);
                    l.errors.push_back(e);
                }
            for (auto& [f, lines] : p.files) {
                Lines& all = l.files[f];
                all.resize(std::max(all.size(), lines.size()));
                for (size_t n = 0; n < lines.size(); ++n)
                    if (lines[n])
                        all[n] = true;
            }
        }
        return l;
    }

    // Is this branch another arm of a chain in which the option's code is?
    bool beside(const std::string& file, const Scan& s, int branch) const
    {
        return branch >= 0 && s.branches[size_t(branch)].entered
            && std::any_of(g_.places.begin(), g_.places.end(), [&](const Place& p) { return p.file == file && s.branches[p.branch].chain == s.branches[size_t(branch)].chain; });
    }

    // #ifdef TRACE, void trace(...);, #else, #define trace(...): what the callers hand
    // over is compiled with the option only.
    bool handed_over(const CompilerError& e) const
    {
        const auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end() || e.line < 1 || size_t(e.line) > it->second.lines.size() || hash_error(e.text) || asks_for_file(e.text) || inside(g_, e))
            return false;
        const auto& lines = it->second.lines;
        const std::vector<std::string> names = missing_names(e.text).names;
        // is one of them between the parentheses that open behind this place
        auto among = [&](int n, size_t at) {
            int depth = 0;
            for (; size_t(n) <= lines.size() && n < e.line + 12; ++n, at = 0) {
                const std::string& l = lines[size_t(n) - 1];
                const size_t from = at;
                for (; at < l.size() && (depth += (l[at] == '(') - (l[at] == ')')) > 0; ++at) {
                }
                if (n == e.line)
                    for (auto& w : identifiers(l.substr(from, at - from)))
                        if (std::find(names.begin(), names.end(), w) != names.end())
                            return true;
                if (depth <= 0)
                    return false;
            }
            return false;
        };
        for (int n = e.line; n > 0 && n > e.line - 12; --n) {
            const std::string& l = lines[size_t(n) - 1];
            if (!directive(l).empty())
                return false;
            const size_t end = l.find_last_not_of(" \t\r");
            if (n < e.line && end != l.npos && (l[end] == ';' || l[end] == '{' || l[end] == '}'))
                return false; // the statement before
            for (auto& w : identifiers(l))
                for (const Site& d : names_.defines(w)) {
                    if (const size_t call = l.find(w + "("); call == l.npos || !among(n, call + w.size()))
                        continue;
                    const auto s = f_.a.project.sources.find(d.file);
                    if (s == f_.a.project.sources.end() || !beside(d.file, s->second, Names::branch_at(s->second, d.line)))
                        continue;
                    std::string define = s->second.lines[size_t(d.line) - 1];
                    for (size_t k = size_t(d.line); k < s->second.lines.size() && k < size_t(d.line) + 4 && define.ends_with('\\'); ++k)
                        define.back() = ' ', define += s->second.lines[k];
                    size_t at = define.find(w + "(");
                    if (at != define.npos && (at = define.find(')', at)) != define.npos && drops(define.substr(at + 1)))
                        return true;
                }
        }
        return false;
    }

    // nothing, ((void)0) or do { } while (0)
    static bool drops(const std::string& body)
    {
        for (auto& w : identifiers(body))
            if (w != "void" && w != "do" && w != "while")
                return false;
        return body.find('\\') == body.npos;
    }

    std::optional<Errors> ask(size_t i, const Flags& flags, bool copy, const Limit& limit) const
    {
        std::string key = std::to_string(i) + " " + join(flags);
        if (copy)
            for (auto& [at, x] : redefined_)
                key += "\n" + at.file + ":" + std::to_string(at.line);
        {
            std::lock_guard l(f_.lock);
            if (auto it = f_.answers.find(key); it != f_.answers.end())
                return it->second;
        }
        auto errors = compile(command(i, copy), flags, f_.root, f_.bases[i].strict, limit);
        if (errors) {
            std::lock_guard l(f_.lock);
            f_.answers.emplace(key, *errors);
        }
        return errors;
    }

    // may a project file have the last word about one of these macros
    bool touches(const Settings& s) const
    {
        return std::any_of(s.begin(), s.end(), [&](auto& x) {
            if (from_project_.count(x.first))
                return true;
            if (x.second) { // cl.exe does not print the #undef of a macro that is not set
                const auto& gone = names_.undefs(x.first);
                return f_.marked && std::any_of(gone.begin(), gone.end(), [&](const Site& d) { return read_.count(d.file) != 0; });
            }
            // -DX is gone, now #ifndef X, #define X comes to life
            const auto& all = names_.defines(x.first);
            return std::any_of(all.begin(), all.end(), [&](const Site& d) { return read_.count(d.file) != 0; });
        });
    }

    static std::string change_name(const Settings& s, const std::vector<size_t>& which) { return join(to_flags(s)) + " " + std::to_string(which.size()); }

    // A header of the project may set a macro again after the command line did.
    // Changes those lines in a copy of the project. False if there are none.
    // seen: for the unchanged project, or empty if that is not known; afterwards
    // for the last state.
    bool change_headers(const Settings& s, std::set<std::string>& where, const std::vector<size_t>& which, Seen& seen)
    {
        if (!touches(s))
            return false;
        const Flags flags = to_flags(s);
        try {
            if (mirror_)
                mirror_->reset();
            changes_.clear();
            redefined_.clear();
            if (seen.empty()) // some lines are sure to be in the way
                for (size_t i : which)
                    for (auto& [n, site] : in_the_way(i, s))
                        redefine(site.file, site.line, n, s.at(n), where);
            for (int round = 0; round < 5; ++round) {
                bool changed = false;
                while (seen.size() < which.size())
                    seen.push_back(preprocess(to_read(which[seen.size()], !where.empty()), f_.root, f_.build, flags, true));
                for (const Preprocessed& p : seen) {
                    const auto bodies = bodies_of(p);
                    for (auto& [n, v] : s) {
                        const MacroState is = macro_state(bodies, n);
                        auto d = p.definitions.find(n);
                        if (d == p.definitions.end() || d->second.file.empty() || (v ? is.number == v : !is.defined))
                            continue;
                        if (!may_change({d->second.file, d->second.line}, n))
                            continue;
                        changed |= redefine(d->second.file, d->second.line, n, v, where);
                    }
                }
                if (!changed)
                    break;
                seen.clear();
            }
            // is an error there because of the change, or because it is a copy
            const auto lines = redefined_;
            bool works = true, reset = false;
            for (size_t k = 0; k < seen.size() && !where.empty() && works; ++k)
                if (seen[k].problem.empty())
                    f_.bases[which[k]].copy_works = true;
                else if (!f_.bases[which[k]].copy_works)
                    works = copy_works(which[k]), reset = true;
            if (!works) {
                where.clear();
                seen.clear();
                return false;
            }
            if (reset)
                for (auto& [at, x] : lines)
                    mirror_->redefine(at.file, at.line, x.first, x.second);
        } catch (const std::exception&) {
            mirror_.reset(); // the folder for temporary files is full or not writable
            where.clear();
            seen.clear();
            return false;
        }
        changes_ = change_name(s, which);
        return !where.empty();
    }
    std::string changes_; // what the copy holds
    std::vector<std::pair<Site, std::pair<std::string, std::optional<Value>>>> redefined_;

    static bool header(const std::string& file)
    {
        std::string ext = fs::path(file).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx";
    }

    bool ours(const std::string& file) const { return file.rfind(f_.root + "/", 0) == 0; }

    // A source file that defines a macro does it for the headers that follow.
    // But a single #define or #undef, for #ifs that follow in the same file, is
    // a switch that is meant to be changed there. Other source files may have
    // the same line for themselves.
    bool may_change(const Site& at, const std::string& macro)
    {
        if (header(at.file))
            return true;
        if (loose_) // also what the build system wrote: #define UPPER, #include "../kernel.c"
            return ours(at.file) || (!f_.build.empty() && at.file.rfind(f_.build + "/", 0) == 0);
        if (!ours(at.file))
            return false;
        const std::string file = at.file.substr(f_.root.size() + 1);
        const auto s = f_.a.project.sources.find(file);
        if (s == f_.a.project.sources.end())
            return false;
        auto apart = [&](const std::string& other) { return other != file && (!read_.count(other) || (!header(other) && names_.includes(other).empty())); };
        for (const Site& d : names_.defines(macro))
            if (!apart(d.file) && (d.file != file || d.line != at.line))
                return false;
        const auto& tests = names_.tests(macro);
        return std::all_of(tests.begin(), tests.end(), [&](auto& t) {
            return apart(*t.file) || (*t.file == file && t.branch->line > at.line);
        });
    }

    bool redefine(const std::string& file, int line, const std::string& macro, std::optional<Value> value, std::set<std::string>& where)
    {
        borrow();
        if (!mirror_->redefine(file, line, macro, value))
            return false;
        where.insert(file.substr(file.rfind('/') + 1) + ":" + std::to_string(line));
        redefined_.push_back({{file, line}, {macro, value}});
        return true;
    }

    // Does the line stand below an #ifndef of the same macro?
    bool guarded(const Site& at, const std::string& macro) const
    {
        auto it = at.file.rfind(f_.root + "/", 0) == 0 ? f_.a.project.sources.find(at.file.substr(f_.root.size() + 1)) : f_.a.project.sources.end();
        if (it == f_.a.project.sources.end())
            return false;
        for (int b = Names::branch_at(it->second, at.line); b >= 0; b = it->second.branches[size_t(b)].parent)
            for (auto& w : identifiers(it->second.branches[size_t(b)].cond))
                if (w == macro)
                    return true;
        return false;
    }

    // Lines in headers that take back what the command line says about these macros.
    std::map<std::string, Site> in_the_way(size_t i, const Settings& s)
    {
        std::map<std::string, Site> out;
        const Base& b = f_.base(i);
        for (auto& [n, v] : s)
            if (auto at = b.from_project.find(n); at != b.from_project.end() && may_change(at->second, n) && !guarded(at->second, n))
                if (const MacroState is = macro_state(b.bodies, n); v ? is.number != v : is.defined)
                    out.insert(*at);
        return out;
    }

    void borrow()
    {
        if (mirror_)
            return;
        {
            std::lock_guard l(f_.lock);
            if (!f_.mirrors.empty()) {
                mirror_ = std::move(f_.mirrors.back());
                f_.mirrors.pop_back();
                return;
            }
        }
        mirror_ = std::make_unique<Mirror>(f_.root, f_.build, f_.marked != nullptr);
    }

    void give_back()
    {
        if (!mirror_)
            return;
        mirror_->reset();
        std::lock_guard l(f_.lock);
        f_.mirrors.push_back(std::move(mirror_));
    }

    Attempt attempt(const Settings& s)
    {
        Seen seen;
        std::set<std::string> where;
        const std::vector<std::string> names = option_names();
        const bool hopeless = std::any_of(chosen_.begin(), chosen_.end(), [&](size_t i) {
            const auto lines = in_the_way(i, s);
            return std::any_of(names.begin(), names.end(), [&](auto& n) { return lines.count(n) != 0; });
        });
        if (hopeless && change_headers(s, where, chosen_, seen)) {
            Look l = look(s, true, chosen_, seen);
            if (!l.places.empty()) {
                l.where = where;
                entered_.insert(l.places.begin(), l.places.end());
                return judge(s, std::move(l));
            }
        }
        seen.clear();
        where.clear();
        Look l = look(s, false, chosen_, seen);
        if ((l.places.empty() || !l.errors.empty()) && change_headers(s, where, chosen_, seen)) {
            Look n = look(s, true, chosen_, seen);
            if (n.places.size() >= l.places.size() && !(n.places.empty() && n.errors.empty())) {
                l = std::move(n);
                l.where = where;
            }
        }
        entered_.insert(l.places.begin(), l.places.end());
        return judge(s, std::move(l));
    }

    // A build system can depend on the place of the project in a way that a copy
    // breaks.
    bool copy_works(size_t i)
    {
        Base& b = f_.bases[i];
        std::call_once(b.copied, [&] {
            mirror_->reset();
            b.copy_works = b.copy_works || preprocess(to_read(i, true), f_.root, f_.build).problem.empty();
        });
        return b.copy_works;
    }

    std::string describe(const Settings& s, const Settings& all, const Look& l) const
    {
        Settings more = all;
        for (auto& [n, v] : s)
            more.erase(n);
        std::string t = join(to_flags(s));
        if (!more.empty())
            t += " with " + join(to_flags(more));
        std::string files;
        for (auto& w : l.where)
            files += (files.empty() ? " in a copy of " : ", ") + w;
        return t + files;
    }

    Attempt judge(const Settings& s, Look l)
    {
        Attempt a;
        hint_.clear();
        outside_.clear();
        a.flags = describe(s, s, l);
        if (l.errors.empty()) {
            a.state = l.places.empty() ? State::NotEntered : State::Compiles;
            if (!l.places.empty() && !loose_)
                good_.push_back({s, l.places, chosen_, !l.where.empty()});
            return a;
        }
        Settings all = s;
        if (!l.asks()) {
            std::string wish;
            look_for_more(all, l, wish);
            a.flags = describe(s, all, l);
            if (l.errors.empty()) {
                a.state = State::NeedsMore;
                if (!loose_)
                    good_.push_back({all, l.places, chosen_, !l.where.empty()});
                return a;
            }
            if (!wish.empty()) {
                a.state = State::Refused;
                a.errors = {wish};
                return a;
            }
            if (!l.where.empty() && !l.refusals && changes_ != change_name(all, chosen_)) { // the last thing tried was another one
                std::set<std::string> same;
                Seen seen;
                change_headers(all, same, chosen_, seen);
            }
            if (std::string std = l.refusals ? "" : newer_standard(all, l); !std.empty()) {
                a.state = State::Refused;
                a.errors = {print(l.errors[0]), "compiles with " + std};
                return a;
            }
        }
        if (l.refusals) // by the project itself
            a.state = State::Refused;
        else
            for (size_t k = 0; k < l.starts.size(); ++k)
                a.state = std::max(a.state, weigh(s, l, l.starts[k], k + 1 < l.starts.size() ? l.starts[k + 1] : l.errors.size()));
        if ((a.state == State::Unnamed && (foreign_company(l) || own_platform())) || ((a.state == State::Unnamed || a.state == State::Broken) && (names_other_system() || default_elsewhere(l))))
            a.state = State::Foreign;
        if (a.state == State::Unnamed && std::any_of(l.errors.begin(), l.errors.end(), [&](auto& e) { return asks_for_file(e.text) && !our_folder(e.text); }))
            a.state = State::Refused; // the names are in that file
        if (a.state >= State::Unnamed)
            for (auto& [n, v] : s)
                if (v && *v && f_.a.project.macro_kind(n, f_.a.origins, false) == Kind::Probe) {
                    a.state = State::Refused;
                    hint_ = n + " is the result of a configure check";
                }
        if (a.state == State::Unnamed)
            for (auto& [n, v] : s)
                if (v && *v && f_.a.project.scripted(n)) {
                    a.state = State::Refused;
                    hint_ = n + " is set by the configure script";
                }
        if (a.state >= State::Unnamed && umbrella(all))
            a.state = State::Refused;
        if (a.state >= State::Unnamed && l.where.empty() && broken_without(s)) {
            a.state = State::Refused;
            hint_ = "does not compile with the other switches alone";
        }
        if (a.state == State::Refused && !hint_.empty())
            a.errors.push_back(hint_);
        for (int pass = 0; pass < 2; ++pass) // those that explain the state first
            for (auto& e : l.errors) {
                const bool fits = a.state == State::Refused ? asks_for_file(e.text) || hash_error(e.text) : inside(g_, e);
                if (fits == (pass == 0))
                    a.errors.push_back(print(e));
            }
        if (a.state >= State::Unnamed)
            a.trace = trace(all, l);
        return a;
    }

    Trace trace(const Settings& s, const Look& l) const
    {
        Trace t{s, 0, {}, {}};
        if (!l.where.empty())
            t.lines = redefined_;
        for (size_t k = 0; k < l.starts.size(); ++k) { // the command that shows the most of it
            const size_t end = k + 1 < l.starts.size() ? l.starts[k + 1] : l.errors.size();
            std::vector<CompilerError> here;
            for (size_t i = l.starts[k]; i < end; ++i)
                if (inside(g_, l.errors[i]))
                    here.push_back(l.errors[i]);
            if (here.size() > t.errors.size())
                t.errors = std::move(here), t.command = chosen_[k];
        }
        return t;
    }

    // The option has a function of its own, and the header knows only the usual one.
    bool replaces(const CompilerError& e)
    {
        const size_t q = e.text.find('\''), end = q == e.text.npos ? q : e.text.find('\'', q + 1);
        const auto it = f_.a.project.sources.find(e.file);
        if (e.earlier.empty() || absolute_path(e.earlier) || e.earlier == e.file || end == e.text.npos || e.text.rfind("conflicting types for", 0) != 0 || it == f_.a.project.sources.end())
            return false;
        const std::vector<Site>& all = names_.definitions(e.text.substr(q + 1, end - q - 1));
        return std::any_of(all.begin(), all.end(), [&](const Site& d) { return d.file == e.file && d.line != e.line && beside(d.file, it->second, Names::branch_at(it->second, d.line)); });
    }

    // struct State {, #include "generated/members.h", };
    bool put_together(const std::string& type)
    {
        for (const Site& d : names_.definitions(type)) {
            const auto& lines = f_.a.project.sources.at(d.file).lines;
            int depth = 0;
            bool open = false;
            for (size_t n = size_t(d.line) - 1; n < lines.size() && n < size_t(d.line) + 1000 && (!open || depth > 0); ++n) {
                if (std::string_view rest; directive(lines[n], &rest) == "include" && open) {
                    hint_ = type + " takes members from another file, see " + d.file + ":" + std::to_string(n + 1);
                    return true;
                }
                for (char c : lines[n])
                    depth += c == '{' ? 1 : c == '}' ? -1 : 0, open |= c == '{';
                if (!open && lines[n].find(';') != lines[n].npos)
                    break;
            }
        }
        return false;
    }

    // #if defined(WINDOW_GTK) || defined(WINDOW_MOTIF), #define WINDOW: with
    // WINDOW alone there is nothing below it. all: with the second options.
    bool umbrella(const Settings& all)
    {
        for (auto& [o, value] : all)
            for (const Site& d : names_.defines(o)) {
                const Scan& s = f_.a.project.sources.at(d.file);
                for (int b = Names::branch_at(s, d.line); b >= 0; b = s.branches[size_t(b)].parent) {
                    const Branch& x = s.branches[size_t(b)];
                    const auto ids = identifiers(x.cond);
                    if (!x.entered && std::count_if(ids.begin(), ids.end(), [&](auto& w) { return w.starts_with(o + "_"); }) > 1) {
                        hint_ = o + " comes with one of those in " + d.file + ":" + std::to_string(x.line);
                        return true;
                    }
                }
            }
        return false;
    }

    // #ifdef HAVE_WCHAR_H, #include <wchar.h>, and nobody asked whether the
    // header is there. It is, and the missing name stands in it.
    bool header_unasked(const std::vector<std::string>& names, const CompilerError& e, const Look& l)
    {
        if (names.empty())
            return false;
        for (auto& [file, lines] : l.files) {
            const auto s = f_.a.project.sources.find(file);
            if (s == f_.a.project.sources.end() || (file != e.file && !header(file)))
                continue;
            for (const Branch& b : s->second.branches) {
                const auto ids = identifiers(b.cond);
                if (b.entered || ids.size() != 1 || ids[0].rfind("HAVE_", 0) != 0 || !ids[0].ends_with("_H") || f_.a.origins.count(ids[0]))
                    continue;
                for (int n = b.body; n <= b.end && size_t(n) <= s->second.lines.size(); ++n) {
                    std::string_view rest;
                    if (directive(s->second.lines[size_t(n) - 1], &rest) != "include" || rest.empty() || rest[0] != '<')
                        continue;
                    const std::string name(rest.substr(1, rest.find('>') - 1));
                    std::string text;
                    if (!read_file("/usr/include/" + name, text))
                        continue;
                    for (size_t at = text.find(names[0]); at != text.npos; at = text.find(names[0], at + 1))
                        if (at == 0 || !is_word(text[at - 1])) { // glibc keeps towupper elsewhere, towupper_l is here
                            hint_ = names[0] + " is in <" + name + ">, and " + ids[0] + " is not set";
                            return true;
                        }
                }
            }
        }
        return false;
    }

    // -DASSEMBLER -DTRACE: is there an error without the option too?
    bool broken_without(const Settings& s) const
    {
        Settings others = s;
        for (auto& n : option_names())
            others.erase(n);
        return !others.empty() && std::any_of(chosen_.begin(), chosen_.end(), [&](size_t i) { return !ask(i, to_flags(others), false, {})->empty(); });
    }

    std::string hint_; // about a name that the user has to define

    // What kind of trouble one command's errors are.
    State weigh(const Settings& s, const Look& l, size_t begin, size_t end)
    {
        const std::vector<CompilerError>& all = l.errors;
        State first = State::NotEntered;
        // a value that does not fit can take names away, a namespace for example
        for (size_t i = begin; i < end && (i == begin || !inside(g_, all[i - 1])); ++i)
            if (all[i].value)
                return State::Refused;
        for (size_t i = begin; i < end; ++i)
            if (hash_error(all[i].text) || asks_for_file(all[i].text))
                return State::Refused;
        for (size_t i = begin; i < end; ++i)
            if (!all[i].earlier.empty() && all[i].earlier != all[i].file && second_main(all[i].text))
                return State::Elsewhere;
        for (size_t i = begin; i < end; ++i)
            if (const Missing m = missing_names(all[i].text); !m.names.empty() && m.owner.empty() && came_with_default(m.names[0]))
                return State::Refused;
        for (size_t i = begin; i < end; ++i) {
            const CompilerError& e = all[i];
            if (!inside(g_, e))
                continue;
            // void attach(HINSTANCE h): GCC takes it for a variable and says the reason after that
            if (e.text.find("' declared void") != e.text.npos
                && std::any_of(all.begin() + long(begin), all.begin() + long(end), [&](auto& x) { return &x != &e && x.file == e.file && x.line == e.line; }))
                continue;
            // *(int_32*)p: Clang says "expected expression" first and what it does not know after that
            if (e.text == "expected expression"
                && std::any_of(all.begin() + long(begin), all.begin() + long(end), [&](auto& x) { return x.file == e.file && x.line == e.line && !missing_names(x.text).names.empty(); }))
                continue;
            State now = State::Broken;
            Missing m = missing_names(e.text);
            if (const std::string w = m.names.empty() ? unknown_call(e) : std::string(); !w.empty())
                m.names = {w};
            if (uses_value(s, e) || e.text.find("static assertion failed") != e.text.npos || e.text.find("static_assert failed") != e.text.npos
                || (!m.names.empty() && caught(m.names[0], e)) || compiler_word(e.text) || wants_flag(e.text) || operator_name(e) || instead_of_option(m.names.empty() ? word_before(e.text) : m.names[0]))
                now = State::Refused;
            else if (e.text.rfind("expected", 0) == 0 && exports(e))
                now = State::Refused, hint_ = "belongs into a C++20 module";
            else if (e.text == "function definition is not allowed here"
                     && std::none_of(all.begin() + long(begin), all.begin() + long(end), [](auto& x) { return x.text.rfind("expected '}'", 0) == 0; }))
                now = State::Foreign; // a function inside a function, only GCC has that
            else if (e.text.find("unsuitable for global register variables") != e.text.npos) // GCC takes more of them than Clang
                now = State::Foreign;
            else if (microsoft_line(e) || absolute_path(e.declared)) // for another version of a library
                now = State::Foreign;
            // char a[n]: cl.exe has no arrays with a length that is computed, and has two messages for them
            else if (e.said.starts_with("C2057") && std::any_of(all.begin() + long(begin), all.begin() + long(end), [&](auto& x) { return x.file == e.file && x.line == e.line && x.said.starts_with("C2466"); }))
                now = State::Foreign;
            else if (const std::string g = m.names.empty() || !m.owner.empty() || from_elsewhere(m.names[0]) ? std::string() : names_.generated(m.names[0]); !g.empty()) {
                hint_ = m.names[0] + ": the build generates the names with " + g;
                return State::Refused;
            } else if (!m.owner.empty() && put_together(m.owner))
                now = State::Refused;
            else if (header_unasked(m.names, e, l))
                now = State::Refused;
            else if (replaces(e))
                now = State::Broken;
            else if (!e.earlier.empty() && (e.earlier != e.file || renames(e)))
                now = State::Elsewhere;
            else if (first == State::NotEntered && !m.names.empty() && m.owner.empty() && (promised(m.names[0]) || banned(m.names[0])))
                return State::Refused; // what follows is about its relatives
            else if (!m.owner.empty())
                now = (m.owner == "stat" || !our_type(m.owner) || out_of_reach(m.owner)) && m.owner.find_first_of("<(") == m.owner.npos ? State::Foreign : State::Broken;
            else if (!m.names.empty() && std::all_of(m.names.begin(), m.names.end(), [&](auto& n) { return names_.definitions(n).empty(); })) {
                now = names_.foreign(m.names[0]) || from_elsewhere(m.names[0]) || vendored(e.file) ? State::Foreign : State::Unnamed;
                if (const Site& d = names_.documented(m.names[0]); now == State::Unnamed && d.line) {
                    now = State::Refused;
                    hint_ = m.names[0] + " is for you to define, see the comment in " + d.file + ":" + std::to_string(d.line);
                } else if (now == State::Unnamed && f_.a.project.configured(m.names[0]) && !f_.a.origins.count(m.names[0])) {
                    now = State::Refused;
                    hint_ = m.names[0] + " is set by the configure script";
                } else if (const std::string at = f_.a.project.value_from(m.names[0]); now == State::Unnamed && !at.empty()) {
                    now = State::Refused; // -DBIG_PAGES -DPAGE_FOLDER=/mnt/pages
                    hint_ = m.names[0] + " is set in " + at;
                } else if (now == State::Unnamed && user_supplied(m.names[0])) {
                    now = State::Refused;
                }
            }
            else if (!m.names.empty() && taken_from_outside(m.names[0], e))
                now = State::Foreign;
            else if (!m.names.empty() && default_taken_away(m.names[0]))
                now = State::Refused;
            else if (!m.names.empty() && other_header(m.names[0], l))
                now = State::Refused;
            else if (!m.names.empty() && m.owner.empty() && listed_by_script(m.names[0], e, l))
                now = State::Refused;
            else if (!m.names.empty() && left_to_user(m.names[0], e, l))
                now = State::Refused;
            else if (!m.names.empty() && out_of_reach(m.names[0]))
                now = State::Foreign;
            if (first == State::NotEntered)
                first = now;
            else if ((first == State::Unnamed && now == State::Broken && !m.owner.empty()) || (first == State::Refused && now == State::Unnamed && !hint_.empty()))
                first = now;
        }
        return first == State::NotEntered && end > begin ? State::Elsewhere : first;
    }

    // #define strcpy strcpy_is_banned: the error is the purpose
    bool banned(const std::string& name)
    {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        for (const char* w : {"banned", "forbidden", "do_not_use", "dont_use"})
            if (n.find(w) != n.npos && names_.definitions(name).empty()) {
                hint_ = "the name " + name + " is there to stop the compiler";
                return true;
            }
        return false;
    }

    // HAVE_FUNCTION_mul_add, LIB_HAS_GLOBAL_STRING: the option says that the
    // system or another file has the thing. Switched on alone, it says so wrongly.
    bool promised(const std::string& name)
    {
        const bool small = std::any_of(name.begin(), name.end(), [](unsigned char c) { return std::islower(c); });
        for (auto& o : option_names())
            if ((small && o.ends_with("_" + name)) || o.find("_HAS_") != o.npos) {
                hint_ = o + " says that " + name + " exists";
                return true;
            }
        return false;
    }

    // USE_USER_MALLOC and user_malloc, CUSTOM_LOCKS and take_custom_lock
    bool user_supplied(const std::string& name)
    {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        for (const char* w : {"user", "custom", "external"})
            for (auto& o : option_names()) {
                std::string l = o;
                std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                const size_t at = l.find(w), after = at + std::string_view(w).size();
                if (at != l.npos && (at == 0 || l[at - 1] == '_') && (after == l.size() || l[after] == '_' || l[after] == 's') && n.find(w) != n.npos) {
                    hint_ = name + " is for you to supply, " + o + " says so";
                    return true;
                }
            }
        return false;
    }

    // A header uses a name from another header of the project and does not
    // include it. The files that include the first have to include both.
    bool left_to_user(const std::string& name, const CompilerError& e, const Look& l)
    {
        const auto& all = names_.definitions(name);
        if (all.empty() || !header(e.file) || !std::all_of(all.begin(), all.end(), [&](const Site& d) { return header(d.file) && !l.files.count(d.file); }))
            return false;
        hint_ = name + " is in " + all[0].file + ", which is not included";
        return true;
    }

    // char text_red[] = "red"; in text.c, and a script makes text.h with a line
    // for each of those that are switched on.
    bool listed_by_script(const std::string& name, const CompilerError& e, const Look& l)
    {
        const auto& all = names_.definitions(name);
        if (all.empty() || std::any_of(all.begin(), all.end(), [&](const Site& d) { return header(d.file) || d.file == e.file; }))
            return false;
        for (auto& [file, lines] : l.files) {
            const auto s = f_.a.project.sources.find(file);
            std::string top;
            if (s == f_.a.project.sources.end() || !header(file) || !read_file(f_.root + "/" + file, top))
                continue;
            top.resize(std::min<size_t>(top.size(), 400));
            std::transform(top.begin(), top.end(), top.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (top.find("do not edit") == top.npos && top.find("generated") == top.npos)
                continue;
            int others = 0;
            for (auto& line : s->second.lines)
                for (auto& w : identifiers(line)) {
                    const auto& at = names_.definitions(w);
                    others += std::any_of(at.begin(), at.end(), [&](const Site& d) { return d.file == all[0].file; });
                    if (others > 5) {
                        hint_ = name + " is in " + all[0].file + ", and a script lists such names in " + file;
                        return true;
                    }
                }
        }
        return false;
    }

    // Nobody here defines this name. Does it belong to a kernel, another system
    // or a library? The first word of the name tells: SO_NOSIGPIPE stands next to
    // the SO_ names of a system header, mbedtls_md5_init behind USE_MBEDTLS.
    bool from_elsewhere(const std::string& name)
    {
        // options of the FreeBSD and macOS kernels, whose code often runs outside of them too
        static const std::set<std::string> kernel = {
            "ALTQ", "CAPABILITIES", "CONFIG_MACF", "CONFIG_MACF_SOCKET", "DDB", "DIAGNOSTIC", "INVARIANTS", "INVARIANT_SUPPORT", "IPSEC", "IPSEC_SUPPORT",
            "KDEBUG", "KDTRACE_HOOKS", "KTR", "LOCKDEBUG", "MAC", "MACH_ASSERT", "MROUTING", "RATELIMIT", "REGRESSION", "TCP_OFFLOAD", "VIMAGE", "WITNESS"};
        const std::vector<std::string> options = option_names();
        if (std::any_of(options.begin(), options.end(), [&](auto& o) { return kernel.count(o) && f_.a.project.declared(o).empty(); }))
            return true;
        std::string low = name; // Codec::Frame and #include <Codec/Frame.h>, but not std::atomic and <atomic>
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (low.size() > 4 && low != name && names_.library(low))
            return true;
        const std::string f = family(name);
        if (f.empty())
            return false;
        int outside = 0;
        for (size_t i : chosen_) {
            const auto& all = f_.base(i).outside;
            if (auto it = all.find(f); it != all.end())
                outside = std::max(outside, it->second);
        }
        const std::set<std::string> words = option_words();
        // LDAP_API_FEATURE_X, #include <ldap.h>, and LDAPURLDesc
        if (std::any_of(words.begin(), words.end(), [&](auto& w) { return w.size() > 3 && f.size() > w.size() && f.starts_with(w) && names_.library(w); }))
            return true;
        const int here = names_.family_size(f);
        if (outside > here || (here == 0 && names_.foreign_family_size(f)) || (here < 8 && names_.library(f)))
            return true;
        if (here)
            return false;
        // DBMALLOC brings malloc_dump
        return std::any_of(words.begin(), words.end(), [&](auto& w) { return w == f || (f.size() > 4 && w.ends_with(f)); });
    }

    // tests.c with a main() of its own, unless a test framework brings one: with
    // the option changed it is another program.
    static bool second_main(const std::string& error)
    {
        const std::string_view start = "redefinition of '";
        size_t at = error.find(start);
        if (at == error.npos)
            return false;
        at += start.size();
        if (error.compare(at, 4, "int ") == 0)
            at += 4;
        return error.compare(at, 5, "main(") == 0 || error.compare(at, 5, "main'") == 0;
    }

    // WITH_LIBTINY and #include <tiny.h>, which is third_party/libtiny/tiny.h:
    // projects often keep only the part of a library that they need without the
    // option. Who switches it on has all of it installed.
    bool vendored(const std::string& file)
    {
        static const std::set<std::string> folders = {"third_party", "third-party", "thirdparty", "3rd_party", "3rd-party", "3rdparty", "3party", "vendor", "vendored", "external",
                                                      "externals", "extern", "deps", "contrib", "bundled", "submodules", "subprojects"};
        const auto s = f_.a.project.sources.find(file);
        if (s == f_.a.project.sources.end())
            return false;
        const std::set<std::string> words = option_words();
        for (const Place& p : g_.places) {
            if (p.file != file)
                continue;
            for (int l = p.line; l <= p.end && size_t(l) <= s->second.lines.size(); ++l) {
                std::string_view rest;
                if (directive(s->second.lines[size_t(l) - 1], &rest) != "include")
                    continue;
                const size_t b = rest.find_first_of("<\""), e = b == rest.npos ? b : rest.find_first_of(">\"", b + 1);
                if (e == rest.npos)
                    continue;
                const std::string name(rest.substr(b + 1, e - b - 1));
                for (auto& [f, scan] : f_.a.project.sources) {
                    if (!("/" + f).ends_with("/" + name))
                        continue;
                    bool kept = false;
                    for (const fs::path& part : fs::path(f)) {
                        std::string w = part.string();
                        std::transform(w.begin(), w.end(), w.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                        if (kept && (words.count(w) || words.count("lib" + w) || (w.starts_with("lib") && words.count(w.substr(3)))))
                            return true;
                        kept |= folders.count(w) != 0;
                    }
                }
            }
        }
        return false;
    }

    // Is the missing header one that would stand in a folder of the project?
    bool our_folder(const std::string& error) const
    {
        std::string name = error.substr(0, error.find(": No such file"));
        if (const size_t q = error.find('\''); q == 0)
            name = error.substr(1, error.find('\'', 1) - 1);
        const std::string folder = "/" + fs::path(name).parent_path().string();
        return folder.size() > 1 && std::any_of(f_.a.project.sources.begin(), f_.a.project.sources.end(), [&](auto& s) {
            return ("/" + fs::path(s.first).parent_path().string()).ends_with(folder);
        });
    }

    // "exception handling disabled, use '-fexceptions' to enable"
    static bool wants_flag(const std::string& error)
    {
        return error.find("use '-f") != error.npos || error.find("with '-fno-") != error.npos || error.find("exceptions disabled") != error.npos
            || error.find("requires -f") != error.npos;
    }

    // void and(int a, int b): a function with the name of an operator, for
    // people who switch those names off
    bool operator_name(const CompilerError& e)
    {
        auto it = f_.a.project.sources.find(e.file);
        if (e.text.rfind("expected", 0) != 0 || it == f_.a.project.sources.end() || e.line < 1 || size_t(e.line) > it->second.lines.size())
            return false;
        const std::string& l = it->second.lines[size_t(e.line) - 1];
        const auto ids = identifiers(l);
        static const std::set<std::string> words = {"and", "and_eq", "bitand", "bitor", "compl", "not", "not_eq", "or", "or_eq", "xor", "xor_eq"};
        for (size_t k = 1; k < ids.size(); ++k)
            if (words.count(ids[k]) && !words.count(ids[k - 1]) && (ids[k - 1] == "void" || ids[k - 1] == "int" || ids[k - 1] == "bool" || ids[k - 1] == "auto")) {
                hint_ = "wants -fno-operator-names, see " + e.file + ":" + std::to_string(e.line);
                return true;
            }
        return false;
    }

    static std::string word_before(const std::string& error)
    {
        const size_t b = error.rfind("before '");
        return b == error.npos ? std::string() : error.substr(b + 8, error.find('\'', b + 8) - b - 8);
    }

    // #if !defined(GENERIC) && !defined(FIELDS), #define GENERIC: the project
    // knows two ways, and who switches GENERIC off has to define FIELDS.
    bool instead_of_option(const std::string& name)
    {
        const std::vector<std::string> options = option_names();
        for (const Names::Arm& t : names_.tests(name))
            for (auto& w : identifiers(t.branch->cond))
                if (w != name && std::find(options.begin(), options.end(), w) != options.end()) {
                    hint_ = name + " is for you to define, see " + *t.file + ":" + std::to_string(t.branch->line);
                    return true;
                }
        return false;
    }

    // #ifndef CUSTOM, #define LIMIT 1, and a comment that says to define LIMIT.
    bool default_taken_away(const std::string& name)
    {
        const std::vector<std::string> options = option_names();
        const auto& all = names_.defines(name);
        const bool gone = !all.empty() && std::all_of(all.begin(), all.end(), [&](const Site& d) {
            const Scan& s = f_.a.project.sources.at(d.file);
            for (int b = Names::branch_at(s, d.line); b >= 0; b = s.branches[size_t(b)].parent)
                for (auto& w : identifiers(s.branches[size_t(b)].cond))
                    if (std::find(options.begin(), options.end(), w) != options.end())
                        return true;
            return false;
        });
        if (!gone)
            return false;
        const Site& d = names_.documented(name);
        if (d.line)
            hint_ = name + " is for you to define, see the comment in " + d.file + ":" + std::to_string(d.line);
        return d.line != 0;
    }

    // #ifndef CELL_BITS, typedef long cell;, #define CELL_BITS 64: who sets
    // CELL_BITS has to bring the type too.
    bool came_with_default(const std::string& name)
    {
        const auto& all = names_.definitions(name);
        for (auto& o : option_names()) {
            const auto& defaults = names_.defines(o);
            const bool gone = !all.empty() && std::all_of(all.begin(), all.end(), [&](const Site& d) {
                const Scan& s = f_.a.project.sources.at(d.file);
                for (int b = Names::branch_at(s, d.line); b >= 0; b = s.branches[size_t(b)].parent)
                    if (const Branch& x = s.branches[size_t(b)]; x.kind == "ifndef" && x.cond == o)
                        return std::any_of(defaults.begin(), defaults.end(), [&](const Site& y) { return y.file == d.file && x.line < y.line && y.line <= x.end; });
                return false;
            });
            if (gone) {
                hint_ = name + " comes with the default of " + o + ", see " + all[0].file + ":" + std::to_string(all[0].line);
                return true;
            }
        }
        return false;
    }

    // Is there a line that declares a type of this name? A variable can have it too.
    bool our_type(const std::string& name)
    {
        const auto& all = names_.definitions(name);
        return std::any_of(all.begin(), all.end(), [&](const Site& d) {
            const std::string& l = f_.a.project.sources.at(d.file).lines[size_t(d.line) - 1];
            const size_t first = l.find_first_not_of(" \t");
            bool keyword = false;
            for (const std::string& w : identifiers(l)) {
                if (w == name && keyword) { // struct stat {, but not struct lib_stat stat;
                    const size_t e = l.find_first_not_of(" \t\r", l.find(name) + name.size());
                    if (e == l.npos || l[e] == '{' || l[e] == ':')
                        return true;
                }
                if (w == "typedef" || w == "using")
                    return true;
                keyword |= w == "struct" || w == "class" || w == "union" || w == "enum";
            }
            return !directive(l).empty() || (first != l.npos && l[first] == '}') || identifiers(l).size() == 1; // ALIGNED(class), and the name in the next line
        });
    }

    // Without exceptions GCC does not know e in catch (error& e).
    bool caught(const std::string& name, const CompilerError& e) const
    {
        const auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end()
            || std::none_of(chosen_.begin(), chosen_.end(), [&](size_t i) { return std::count(f_.commands[i].args.begin(), f_.commands[i].args.end(), "-fno-exceptions"); }))
            return false;
        for (int l = e.line, far = 0; l > 0 && far < 20; --l, ++far)
            if (const auto ids = identifiers(it->second.lines[size_t(l) - 1]); std::count(ids.begin(), ids.end(), "catch"))
                return std::count(ids.begin(), ids.end(), name) != 0;
        return false;
    }

    // REGISTER_HASH(name, ...) outside of a function, and nobody defines the
    // macro. The compilers miss a type then and do not name the macro.
    std::string unknown_call(const CompilerError& e)
    {
        const char* const texts[] = {"expected constructor, destructor, or type conversion before '('", "type specifier is required for all declarations",
                                     "requires a type specifier for all declarations", "type defaults to 'int' in declaration", "type specifier missing, defaults to 'int'"};
        auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end() || e.line < 1 || size_t(e.line) > it->second.lines.size()
            || std::none_of(std::begin(texts), std::end(texts), [&](const char* t) { return e.text.find(t) != e.text.npos; }))
            return {};
        const std::string& l = it->second.lines[size_t(e.line) - 1];
        size_t b = l.find_first_not_of(" \t"), n = b;
        while (n < l.size() && is_word(l[n]))
            ++n;
        const std::string w = b == l.npos ? std::string() : l.substr(b, n - b);
        const size_t open = l.find_first_not_of(' ', n);
        return !w.empty() && open != l.npos && l[open] == '(' && names_.definitions(w).empty() ? w : std::string();
    }

    // __declspec(align(16)): "align" is not declared, but the line is for
    // Microsoft's compiler.
    // The other way round, a line for GCC is no use to cl.exe.
    bool microsoft_line(const CompilerError& e)
    {
        auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end() || e.line < 1 || size_t(e.line) > it->second.lines.size())
            return false;
        const std::string& l = it->second.lines[size_t(e.line) - 1];
        const auto ids = identifiers(l);
        if (!e.said.empty())
            return std::any_of(ids.begin(), ids.end(), [&](auto& w) {
                return (w.starts_with("__builtin_") || w == "__attribute__" || w == "__extension__" || w == "__asm__" || w == "__typeof__" || w == "typeof") && names_.defines(w).empty();
            });
        if (std::any_of(ids.begin(), ids.end(), [&](auto& w) { return (w == "__declspec" || w == "__try" || w == "__except") && names_.defines(w).empty(); }))
            return true;
        const size_t a = l.find("__asm "); // __asm int 3, but not __asm volatile (
        return a != l.npos && (a == 0 || !is_word(l[a - 1])) && l.find('(', a) == l.npos && l.find("volatile", a) == l.npos && l.find("goto", a) == l.npos;
    }

    // using ::RE; where another arm of the same #if defines RE: this arm wants
    // it from somewhere else.
    bool taken_from_outside(const std::string& name, const CompilerError& e)
    {
        auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end() || e.line < 1 || size_t(e.line) > it->second.lines.size())
            return false;
        const Scan& s = it->second;
        const std::string& l = s.lines[size_t(e.line) - 1];
        if (outside_.count(name))
            return true;
        if (l.find("::" + name) == l.npos || identifiers(l) != std::vector<std::string>{"using", name})
            return false;
        const int here = Names::branch_at(s, e.line);
        const auto& all = names_.definitions(name);
        const bool found = here >= 0 && std::any_of(all.begin(), all.end(), [&](const Site& d) {
            if (d.file != e.file)
                return false;
            for (int b = Names::branch_at(s, d.line); b >= 0; b = s.branches[size_t(b)].parent)
                if (b != here && s.branches[size_t(b)].chain == s.branches[size_t(here)].chain)
                    return true;
            return false;
        });
        if (found)
            outside_.insert(name);
        return found;
    }
    std::set<std::string> outside_; // what this found, other commands complain about it too

    // "expected ';' before '_BitInt'": a word that another compiler knows
    bool compiler_word(const std::string& error)
    {
        const std::string w = word_before(error);
        if (w == "__func__" || w == "__FUNCTION__" || w == "__PRETTY_FUNCTION__") // everybody has these
            return false;
        return w.size() > 2 && w[0] == '_' && (w[1] == '_' || std::isupper(static_cast<unsigned char>(w[1]))) && names_.defines(w).empty();
    }

    // Among the names that nobody defines, is one from elsewhere and none that
    // looks like the project's own? Then the others came with it.
    bool foreign_company(const Look& l)
    {
        bool foreign = false;
        for (auto& e : l.errors)
            if (const Missing m = missing_names(e.text); inside(g_, e) && m.owner.empty())
                for (auto& n : m.names) {
                    if (!names_.definitions(n).empty())
                        continue;
                    if (names_.foreign(n) || from_elsewhere(n))
                        foreign = true;
                    else if (const std::string f = family(n); !f.empty() && names_.family_size(f) >= 3)
                        return false;
                }
        return foreign;
    }

    // #ifndef LOCK_STYLE, #if defined(__APPLE__), #define LOCK_STYLE 1: the
    // default is on over there and off here, so the code is for over there. Not
    // when it asks for a name like the project's own, that is a mistake anywhere.
    bool default_elsewhere(const Look& l)
    {
        for (auto& e : l.errors)
            if (inside(g_, e) && e.text.find("storage size") == e.text.npos && e.text.find("incomplete") == e.text.npos)
                for (auto& n : missing_names(e.text).names)
                    if (const std::string f = family(n); !names_.definitions(n).empty() || (!f.empty() && names_.family_size(f) >= 3))
                        return false;
        const std::vector<std::string> names = option_names();
        return !g_.off && std::any_of(names.begin(), names.end(), [&](auto& n) {
            const auto& all = names_.defines(n);
            return f_.a.project.set_for_platform(n) && std::any_of(all.begin(), all.end(), [&](const Site& d) {
                std::string_view rest;
                directive(f_.a.project.sources.at(d.file).lines[size_t(d.line) - 1], &rest);
                const size_t v = rest.find_first_not_of(" \t(", std::min(rest.size(), n.size()));
                return v != rest.npos && rest[v] == '0' && (v + 1 == rest.size() || !is_word(rest[v + 1]));
            });
        });
    }

    // #define BEGIN_EXPORT export {
    bool exports(const CompilerError& e) const
    {
        const auto s = f_.a.project.sources.find(e.file);
        if (s == f_.a.project.sources.end())
            return false;
        for (const Place& p : g_.places)
            if (p.file == e.file)
                for (int l = p.line; l <= p.end && size_t(l) <= s->second.lines.size(); ++l)
                    if (const std::string& t = s->second.lines[size_t(l) - 1]; t.find("export") != t.npos)
                        if (const auto ids = identifiers(t); std::count(ids.begin(), ids.end(), "export"))
                            return true;
        return false;
    }

    // ASK_WINDOWS_FOR_SIZE cannot work here, whatever is wrong with its code.
    bool names_other_system() const
    {
        static const std::set<std::string> systems = {
            "aix", "android", "cuda", "cygwin", "freebsd", "haiku", "hpux", "ios", "netbsd", "openbsd", "qnx", "solaris", "wince",
#ifndef __linux__
            "linux",
#endif
#ifndef _WIN32
            "masm", "mingw", "msvc", "windows", "win32", "win64",
#endif
#ifndef __APPLE__
            "apple", "darwin", "macos", "macosx", "osx",
#endif
        };
        for (auto& w : option_words())
            if (systems.count(w) || (!on_windows && (w.ends_with("mfc") || w.starts_with("d3d")))) // Windows has these
                return true;
        return false;
    }

    // LIB_PLATFORM_CONSOLE next to LIB_PLATFORM_WINDOWS: a port that is kept elsewhere
    bool own_platform() const
    {
        const std::vector<std::string> options = option_names();
        return std::any_of(options.begin(), options.end(), [&](auto& o) {
            const size_t p = o.find("PLATFORM_");
            return p != o.npos && (p == 0 || o[p - 1] == '_') && f_.a.project.names_platforms(o.substr(0, p + 9));
        });
    }

    std::set<std::string> option_words() const // in small letters
    {
        std::set<std::string> out;
        for (std::string o : option_names()) {
            std::transform(o.begin(), o.end(), o.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            std::istringstream in(o);
            for (std::string w; std::getline(in, w, '_');)
                out.insert(w);
        }
        return out;
    }

    // #define lib_open remote_open: with that, code that has both of them says
    // everything twice. GCC blames the line with the macro, Clang the other code.
    bool renames(const CompilerError& e) const
    {
        auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end() || e.line < 1 || size_t(e.line) > it->second.lines.size())
            return false;
        std::string_view rest;
        if (directive(it->second.lines[size_t(e.line) - 1], &rest) != "define" || rest.find('(') != rest.npos)
            return false;
        const auto ids = identifiers(rest);
        return ids.size() == 2 && e.text.find("'" + ids[1] + "'") != e.text.npos;
    }

    // The option itself stands in the line, so it is a value and not a switch.
    bool uses_value(const Settings& s, const CompilerError& e) const
    {
        auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end() || e.line < 1 || size_t(e.line) > it->second.lines.size())
            return false;
        std::string_view rest;
        const std::string& l = it->second.lines[size_t(e.line) - 1];
        const std::string_view d = directive(l, &rest);
        if (!d.empty() && d != "define")
            return false;
        // the option alone in a line, and the compiler stumbles over the next one
        for (int k = e.line - 1; k > 0 && e.text.rfind("expected ", 0) == 0; --k) {
            const std::string& above = it->second.lines[size_t(k) - 1];
            if (above.find_first_not_of(" \t\r") == above.npos || !directive(above).empty())
                continue;
            if (const auto ids = identifiers(above); ids.size() == 1 && s.count(ids[0]) && above.find('(') == above.npos)
                return true;
            break;
        }
        for (auto& w : identifiers(d.empty() ? std::string_view(l) : rest))
            if (s.count(w))
                return true;
        return false;
    }

    // Defined, but only for other platforms.
    bool out_of_reach(const std::string& name)
    {
        const auto& all = names_.definitions(name);
        return !all.empty() && std::all_of(all.begin(), all.end(), [&](const Site& d) {
            const Scan& s = f_.a.project.sources.at(d.file);
            const int b = Names::branch_at(s, d.line);
            return b >= 0 && !s.branches[size_t(b)].entered && !path(s, b, 0).empty() && !possible(path(s, b, 0));
        });
    }

    bool possible(const Ways& w) const
    {
        const MacroTable now = table(bodies_);
        return std::any_of(w.begin(), w.end(), [&](auto& way) {
            return std::all_of(way.begin(), way.end(), [&](const Need& n) {
                return holds(n, now(n.name)) || f_.a.project.macro_kind(n.name, f_.a.origins, false) != Kind::Platform;
            });
        });
    }

    // The project has a header with this name in it and includes it, but the
    // compiler took another file: the build system would add an include folder.
    bool other_header(const std::string& name, const Look& l)
    {
        for (const Site& d : names_.definitions(name)) {
            if (l.files.count(d.file))
                return false;
            for (const Site& i : names_.includes(d.file))
                if (auto f = l.files.find(i.file); f != l.files.end() && size_t(i.line) < f->second.size() && f->second[size_t(i.line)])
                    return true;
        }
        return false;
    }

    // Looks for a second option that makes the errors go away: the one that
    // guards the definition of what is missing. Changes all and l to the best
    // that was found. wish: with that option the compiler asks for something.
    void look_for_more(Settings& all, Look& l, std::string& wish)
    {
        std::set<std::string> done;
        for (size_t round = 0; round < most_rounds && !l.errors.empty(); ++round) {
            // most candidates do not help, which one command is enough to see
            size_t first = 0;
            while (first + 1 < l.starts.size() && l.starts[first + 1] == 0)
                ++first;
            const std::vector<size_t> probe = {chosen_[first]};
            Look before;
            before.errors.assign(l.errors.begin(), l.errors.begin() + long(first + 1 < l.starts.size() ? l.starts[first + 1] : l.errors.size()));
            before.inside = size_t(std::count_if(before.errors.begin(), before.errors.end(), [&](auto& e) { return inside(g_, e); }));
            before.refusals = size_t(std::count_if(before.errors.begin(), before.errors.end(), [&](auto& e) { return hash_error(e.text); }));
            Settings best;
            Look best_look = l;
            for (const Candidate& candidate : candidates(l, all, done)) {
                const Settings& c = candidate.news;
                Settings with = all;
                with.insert(c.begin(), c.end());
                std::set<std::string> where;
                Seen seen;
                bool copy = change_headers(with, where, probe, seen);
                Limit limit{{}, &g_, before.refusals ? 0 : before.inside, {}};
                for (size_t i : candidate.errors)
                    limit.again.push_back(l.errors[i]);
                Look n = look(with, copy, probe, seen, candidate.sites, limit);
                if (n.useless)
                    continue;
                if (candidate.instead && std::any_of(n.errors.begin(), n.errors.end(), [&](auto& e) {
                        return second_definition(e) && std::any_of(l.errors.begin(), l.errors.end(), [&](auto& o) { return o.line == e.line && o.file == e.file && second_definition(o); });
                    }))
                    continue; // the same line, now against a third one
                if (!n.asks() && !n.better(before) && n.refusals <= before.refusals)
                    continue;
                if (!n.asks() && chosen_.size() > 1 && n.refusals <= before.refusals) {
                    where.clear();
                    if (first || touches(with))
                        seen.clear();
                    copy = change_headers(with, where, chosen_, seen);
                    n = look(with, copy, chosen_, seen, {}, {{}, &g_, best_look.refusals ? 0 : best_look.inside, {}});
                    if (n.useless) {
                        done.erase(join(to_flags(c)));
                        continue;
                    }
                }
                n.where = where;
                if (n.asks() || n.refusals > l.refusals) {
                    // on the way to what is missing, something else is
                    if (wish.empty() && (n.inside < before.inside || (before.inside == 0 && !n.has(l.errors[0]))))
                        for (auto& e : n.errors)
                            if ((hash_error(e.text) || (asks_for_file(e.text) && on_the_way(candidate, e)))) {
                                wish = "with " + join(to_flags(c)) + ": " + print(e);
                                break;
                            }
                    continue;
                }
                if (!std::includes(n.places.begin(), n.places.end(), l.places.begin(), l.places.end()))
                    continue; // that only avoids the code
                done.erase(join(to_flags(c))); // helps a little, may be the second half
                if (n.better(best_look)) {
                    best = c;
                    best_look = std::move(n);
                    if (best_look.errors.empty())
                        break;
                }
            }
            if (best.empty())
                return;
            wish.clear();
            done.clear(); // what was no use without this one may be now
            all.insert(best.begin(), best.end());
            l = std::move(best_look);
        }
        if (l.errors.empty())
            wish.clear();
    }

    struct Candidate {
        int rank;
        Settings news;
        std::set<std::string> names; // the missing things that it would bring
        std::set<std::string> files; // where those are
        std::set<Site> sites;
        std::set<size_t> errors; // that it would take away, by index
        bool member = false; // it guards a member of one of our own types
        bool instead = false; // it takes away the other definition of a name
    };

    static bool second_definition(const CompilerError& e)
    {
        return e.text.find("redefinition") != e.text.npos || e.text.rfind("conflicting types", 0) == 0 || e.text.rfind("conflicting declaration", 0) == 0;
    }

    // Options that are on and share a chain with this one: #if A, #elif B. The
    // project wants one of them, so these are switched off.
    Settings rivals()
    {
        auto asks_only = [](const Branch& b, const std::string& name) {
            const Ways w = solve(b, true);
            return std::any_of(w.begin(), w.end(), [&](auto& way) {
                return way.size() == 1 && way[0].name == name && (way[0].op == Need::Defined || way[0].op == Need::True);
            });
        };
        const std::vector<std::string> names = option_names();
        const MacroTable now = table(bodies_);
        Settings out;
        for (auto& o : names)
            for (const Names::Arm& t : names_.tests(o)) {
                if (!read_.count(*t.file) || !asks_only(*t.branch, o))
                    continue;
                for (const Branch& x : t.scan->branches) {
                    const auto ids = identifiers(x.cond);
                    if (x.chain != t.branch->chain || &x == t.branch || ids.size() != 1 || std::find(names.begin(), names.end(), ids[0]) != names.end())
                        continue;
                    if (asks_only(x, ids[0]) && holds({ids[0], Need::Defined, 0}, now(ids[0])) && !holds({ids[0], Need::Eq, 0}, now(ids[0]))
                        && f_.a.project.macro_kind(ids[0], f_.a.origins, false) == Kind::Option)
                        out[ids[0]] = f_.a.project.has_default(ids[0]) ? std::optional<Value>(0) : std::nullopt;
                }
            }
        return out;
    }

    std::vector<Candidate> candidates(const Look& l, const Settings& have, std::set<std::string>& done)
    {
        std::map<std::string, Candidate> found;
        std::string about, home;
        std::optional<Site> site;
        std::optional<size_t> error;
        bool member = false, chosen = false;
        auto offer = [&](const std::vector<Settings>& list, int rank) {
            for (const Settings& c : list) {
                bool clash = false;
                Settings news;
                for (auto& [n, v] : c) {
                    auto h = have.find(n);
                    if (h == have.end())
                        news[n] = v;
                    const Kind k = f_.a.project.macro_kind(n, f_.a.origins, false);
                    clash |= (h != have.end() && h->second != v) || (!v && k != Kind::Option && !(chosen && (k == Kind::Probe || k == Kind::Derived)));
                }
                if (clash || news.empty())
                    continue;
                const std::string key = join(to_flags(news));
                if (done.count(key))
                    continue;
                const int r = rank * 8 + int(std::min<size_t>(news.size(), 7));
                auto [it, fresh] = found.try_emplace(key, Candidate{r, news, {}, {}, {}, {}, false, false});
                it->second.rank = std::min(it->second.rank, r);
                it->second.names.insert(about);
                if (!home.empty())
                    it->second.files.insert(home);
                if (site)
                    it->second.sites.insert(*site);
                if (error)
                    it->second.errors.insert(*error);
                it->second.member |= member;
                it->second.instead |= chosen;
            }
        };
        auto add = [&](const Site& at, int rank) {
            const Scan& s = f_.a.project.sources.at(at.file);
            site = at;
            if (const int b = Names::branch_at(s, at.line); b >= 0)
                offer(plan(s, b, false, false, true), rank + (read_.count(at.file) ? 0 : 2));
        };
        if (!g_.off)
            offer({rivals()}, -2);
        std::set<std::string> asked;
        for (size_t i = 0; i < l.errors.size() && i < 24; ++i) {
            const CompilerError& e = l.errors[i];
            error = i;
            if (hash_error(e.text)) { // whatever takes the compiler past it
                auto it = f_.a.project.sources.find(e.file);
                if (it == f_.a.project.sources.end())
                    continue;
                const Scan& s = it->second;
                about = e.text;
                home = e.file;
                int rank = 0;
                site.reset();
                for (int b = Names::branch_at(s, e.line); b >= 0 && rank < 3; b = s.branches[size_t(b)].parent, ++rank)
                    offer(settings(avoid(s, b), false), rank);
                continue;
            }
            if (l.refusals)
                continue; // first things first
            // #ifdef WITH_SSL and #ifdef WITH_TLS, and both have the type. The other
            // one may also be a choice of the source or of the configure script.
            if (auto it = f_.a.project.sources.find(e.file); it != f_.a.project.sources.end() && e.line > 0 && size_t(e.line) <= it->second.lines.size()
                && (inside(g_, e) || inside(g_, {e.earlier, e.earlier_line, {}, {}, false, {}, {}, 0}))
                && second_definition(e)) {
                site.reset();
                chosen = true;
                auto without = [&](const Site& d) {
                    const auto s = f_.a.project.sources.find(d.file);
                    if (s == f_.a.project.sources.end())
                        return;
                    if (const int b = Names::branch_at(s->second, d.line); b >= 0 && s->second.branches[size_t(b)].entered)
                        home = d.file, offer(settings(avoid(s->second, b), false), 0);
                };
                for (auto& w : identifiers(it->second.lines[size_t(e.line) - 1]))
                    for (const Site& d : names_.definitions(w))
                        if (d.file == e.file && d.line != e.line)
                            about = w, without(d);
                if (!e.earlier.empty()) {
                    without({e.earlier, e.earlier_line});
                    without({e.file, e.line}); // the option's own code may be the first one
                    if (absolute_path(e.earlier)) // a header of a library, and the #include for it
                        for (const Site& d : names_.includes(e.earlier))
                            without(d);
                }
                chosen = false;
            }
            // void show(int* u) in the option's code, while the header has #define show(u)
            if (auto it = f_.a.project.sources.find(e.file); e.text.rfind("expected ", 0) == 0 && inside(g_, e) && it != f_.a.project.sources.end() && e.line > 0 && size_t(e.line) <= it->second.lines.size())
                for (auto& w : identifiers(it->second.lines[size_t(e.line) - 1]))
                    for (const Site& own : names_.definitions(w))
                        if (own.file == e.file && own.line == e.line)
                            for (const Site& d : names_.defines(w))
                                if (const auto s = f_.a.project.sources.find(d.file); read_.count(d.file) && s != f_.a.project.sources.end())
                                    if (const int b = Names::branch_at(s->second, d.line); b >= 0 && s->second.branches[size_t(b)].entered) {
                                        site.reset();
                                        about = w, home = d.file;
                                        offer(settings(avoid(s->second, b), false), 0);
                                    }
            const Missing m = missing_names(e.text);
            std::vector<std::string> names = m.names;
            const size_t sure = names.size();
            if (e.text.find("incomplete") != e.text.npos) // the type is in the line, not in the message
                if (auto it = f_.a.project.sources.find(e.file); it != f_.a.project.sources.end() && e.line > 0 && size_t(e.line) <= it->second.lines.size())
                    for (auto& w : identifiers(it->second.lines[size_t(e.line) - 1]))
                        if (!keyword(w))
                            names.push_back(w);
            std::set<std::string> homes; // files with the type that lacks the member
            if (!m.owner.empty())
            {
                for (const Site& d : names_.definitions(m.owner))
                    homes.insert(d.file);
                if (homes.empty())
                    continue; // a type from a library
            }
            for (size_t k = 0; k < names.size(); ++k) {
                const std::string& n = names[k];
                if (!asked.insert(n + " " + m.owner).second)
                    continue;
                about = n;
                size_t looked = 0;
                std::vector<Site> all = names_.definitions(n); // the type that lacks "name" first, everybody has a "name"
                std::stable_partition(all.begin(), all.end(), [&](const Site& d) { return homes.count(d.file) != 0; });
                for (const Site& d : all) {
                    if (++looked > 200)
                        break;
                    home = d.file;
                    member = homes.count(d.file) != 0;
                    add(d, (i == 0 ? 0 : 1) + (k < sure ? 0 : 3) + (homes.empty() || homes.count(d.file) ? 0 : 4));
                    if (d.file != e.file && looked <= 40 && m.owner.empty())
                        for (const Site& x : names_.includes(d.file))
                            add(x, 4);
                    member = false;
                }
            }
        }
        std::vector<const Candidate*> order;
        for (auto& [key, c] : found) {
            c.rank -= 6 * int(std::min<size_t>(c.names.size(), 8));
            order.push_back(&c);
        }
        std::stable_sort(order.begin(), order.end(), [](auto* a, auto* b) { return a->rank < b->rank; });
        std::vector<Candidate> out;
        for (auto* c : order)
            if (out.size() < most_candidates) {
                done.insert(join(to_flags(c->news)));
                out.push_back(*c);
            }
        return out;
    }

    // A missing header stops the compiler, so every error is gone. That says
    // something only if the header is needed to get to the definition, not if
    // the candidate asks for it somewhere else.
    bool on_the_way(const Candidate& c, const CompilerError& e) const
    {
        if (c.member || c.files.count(e.file))
            return true;
        // the file with the definition would ask for the same header
        std::string missing = e.text.substr(0, e.text.find(": No such file"));
        if (const size_t q = e.text.find('\''); q == 0)
            missing = e.text.substr(1, e.text.find('\'', 1) - 1);
        for (const Site& i : names_.includes(missing))
            if (c.files.count(i.file))
                return true;
        for (auto& f : c.files) // the very file with the definition
            if (e.text.find(fs::path(f).filename().string()) != e.text.npos)
                return true;
        auto it = f_.a.project.sources.find(e.file);
        if (it == f_.a.project.sources.end())
            return false;
        for (int b = Names::branch_at(it->second, e.line); b >= 0; b = it->second.branches[size_t(b)].parent)
            for (auto& w : identifiers(it->second.branches[size_t(b)].cond))
                if (c.news.count(w))
                    return false;
        return true;
    }

    std::string newer_standard(const Settings& s, const Look& l) const
    {
        std::string used;
        const Flags flags = to_flags(s);
        for (size_t i : chosen_) {
            const Command c = command(i, !l.where.empty());
            const auto errors = compile(c, flags, f_.root, f_.bases[i].strict);
            if (errors.empty())
                continue;
            std::string std = c.style == Style::Gnu ? cplusplus(c) ? "-std=gnu++20" : "-std=gnu17" : cplusplus(c) ? "-std:c++20" : "-std:c17";
            for (auto& e : errors) // requires at least '/std:clatest'
                if (const size_t at = e.text.find("requires at least '/std:"); at != e.text.npos)
                    std = "-" + e.text.substr(at + 20, e.text.find('\'', at + 20) - at - 20);
            Flags more = flags;
            more.push_back(std);
            if (!compile(c, more, f_.root, f_.bases[i].strict).empty())
                return {};
            used = std;
        }
        return used;
    }
};

} // namespace

bool parse_error(const std::string& l, CompilerError& e)
{
    size_t at = l.find(": error: "), skip = 9;
    if (size_t f = l.find(": fatal error: "); f < at)
        at = f, skip = 15;
    if (at == l.npos)
        return false;
    // file:line:column, the file may hold colons itself
    size_t col = l.rfind(':', at - 1);
    if (at == 0 || col == l.npos || col == 0)
        return false;
    size_t line = l.rfind(':', col - 1);
    if (line == l.npos)
        return false;
    const std::string n = l.substr(line + 1, col - line - 1);
    if (n.empty() || n.size() > 9 || !std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isdigit(c); }))
        return false;
    e = {l.substr(0, line), std::stoi(n), l.substr(at + skip), {}, false, {}, {}, 0};
    return true;
}

namespace {

struct Work {
    Analysis r;
    std::unique_ptr<Scratch> modules; // of Clang
    std::unique_ptr<Scratch> crashes; // of Clang
    std::unique_ptr<Trier::Facts> facts;
    std::unique_ptr<Names> names;
    std::vector<Result> results; // one for each finding
};

// Tries the options. whole: look at every command, also at those that read no
// such branch. False if there is nothing to go on with.
bool try_all(const TryOptions& o, bool whole, Work& w)
{
    Scratch::clean_up_on_signals();
    const std::string& root = o.input.root;
    Analysis& r = w.r;
    std::vector<Command> commands;
    fs::path db = o.build;
    if (fs::is_directory(db))
        db /= "compile_commands.json";
    try {
        r = analyse(o.input);
        commands = load_commands(db.string(), [&] {
            if (!w.modules)
                w.modules = std::make_unique<Scratch>();
            return w.modules->dir();
        });
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return false;
    }
    for (const std::string& n : o.only)
        if (std::none_of(r.findings.begin(), r.findings.end(), [&](auto& f) { return f.first == n; }))
            r.gaps.push_back(n + " is not among the never-built options of these records");
    if (!r.gaps.empty()) {
        std::cerr << "INCOMPLETE, nothing was tried:\n";
        for (auto& g : r.gaps)
            std::cerr << "  " << g << "\n";
        return false;
    }

    if (std::any_of(commands.begin(), commands.end(), [](auto& c) { return !c.args.empty() && (c.style == Style::ClangCl || is_clang(c.args)); }))
        w.crashes = Scratch::for_crashes();

    // which command reads which file, and does it compile as it is
    const std::string build = build_folder(db.string(), root);
    commands.erase(std::remove_if(commands.begin(), commands.end(), [](const Command& c) { return c.skip; }), commands.end());
    if (commands.empty()) {
        std::cerr << "INCOMPLETE, nothing was tried:\n  " << db.string() << ": no C or C++ command in this file\n";
        return false;
    }
    std::map<std::string, std::vector<const Place*>> wanted;
    for (auto& [name, g] : r.findings)
        for (auto& p : g.places)
            wanted[p.file].push_back(&p);
    w.facts.reset(new Trier::Facts{r, root, build, std::move(commands), {}, {}, {}, {}, {}, {}, {}, {}, {}, {}});
    Trier::Facts& facts = *w.facts;
    const size_t n = facts.commands.size();
    try {
        if (std::any_of(facts.commands.begin(), facts.commands.end(), [](auto& c) { return c.style == Style::Cl; }))
            facts.marked = std::make_unique<Mirror>(root, build, true);
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: cannot copy the project into the folder for temporary files: " << e.what() << "\n";
        return false;
    }
    facts.bases = std::make_unique<Trier::Base[]>(n);
    facts.close.resize(n);
    facts.cost.resize(n);
    facts.own.resize(n);
    facts.reads.resize(n);
    facts.problems.resize(n);
    parallel(n, o.threads, [&](size_t i) {
        Preprocessed p = preprocess(facts.to_read(i), root, build, {}, true);
        facts.problems[i] = p.problem;
        for (auto& [f, l] : p.files)
            if (auto here = wanted.find(f); here != wanted.end()) {
                facts.reads[i].push_back(f);
                const Scan& s = r.project.sources.at(f);
                for (const Place* x : here->second) {
                    auto seen = [&lines = l](const Branch& b) {
                        return std::any_of(b.own.begin(), b.own.end(), [&](int line) { return size_t(line) < lines.size() && lines[size_t(line)]; });
                    };
                    int b = s.branches[x->branch].parent;
                    const bool sure = b < 0 || !s.branches[size_t(b)].own.empty();
                    while (b >= 0 && s.branches[size_t(b)].own.empty())
                        b = s.branches[size_t(b)].parent;
                    const int chain = s.branches[x->branch].chain;
                    if (std::any_of(s.branches.begin(), s.branches.end(), [&](const Branch& o) { return o.chain == chain && seen(o); }))
                        facts.close[i][{f, x->line}] = 2; // it takes another arm
                    else if (b < 0 || seen(s.branches[size_t(b)]))
                        facts.close[i][{f, x->line}] = sure ? 2 : 1;
                }
            }
        if (!facts.problems[i].empty())
            facts.reads[i].clear();
        if (!facts.reads[i].empty() || (whole && p.problem.empty()))
            facts.learn(facts.bases[i], p);
        facts.cost[i] = p.lines;
        facts.own[i] = p.files[facts.own_file(i)];
    });
    w.names = std::make_unique<Names>(r);
    w.results.resize(r.findings.size());
    parallel(r.findings.size(), o.threads, [&](size_t k) {
        if (o.only.empty() || std::find(o.only.begin(), o.only.end(), r.findings[k].first) != o.only.end())
            w.results[k] = Trier(facts, *w.names, r.findings[k].second).run();
    });
    if (whole)
        parallel(n, o.threads, [&](size_t i) { facts.weigh_warnings(i); });
    return true;
}

// Prints the commands that are no use, and says how many there are.
size_t say_unusable(Work& w)
{
    Trier::Facts& facts = *w.facts;
    w.modules.reset();
    w.crashes.reset();
    facts.marked.reset();
    facts.mirrors.clear(); // whoever reads the output may stop early, and that ends this program
    size_t bad = 0;
    for (size_t i = 0; i < facts.commands.size(); ++i)
        if (!facts.problems[i].empty()) {
            if (bad++ == 0)
                std::cerr << "INCOMPLETE, some files do not compile before any option is changed.\n"
                             "Build the project first, it may generate headers.\n";
            if (bad <= 5)
                std::cerr << "  " << facts.commands[i].file << ": " << facts.problems[i] << "\n";
        }
    return bad;
}

} // namespace

int run_try(const TryOptions& o)
{
    Work w;
    if (!try_all(o, false, w))
        return 2;
    const Analysis& r = w.r;
    const std::vector<Result>& results = w.results;
    auto asked = [&](size_t k) { return o.only.empty() || std::find(o.only.begin(), o.only.end(), r.findings[k].first) != o.only.end(); };
    const size_t bad = say_unusable(w);

    size_t count[states] = {};
    for (auto& x : results)
        if (x.commands)
            ++count[size_t(x.shown.state)];
    auto section = [&](State s, const char* title, size_t show) {
        if (!count[size_t(s)])
            return;
        std::cout << title << ": " << count[size_t(s)] << "\n";
        for (size_t k = 0; k < results.size(); ++k) {
            const Attempt& a = results[k].shown;
            if (!results[k].commands || a.state != s)
                continue;
            std::cout << "  " << r.findings[k].first;
            if (s != State::NotEntered)
                std::cout << "  (" << a.flags << ", entered " << a.entered << " of " << results[k].wanted << ")";
            else if (!a.flags.empty())
                std::cout << "  (" << a.flags << ")";
            std::cout << "\n";
            for (size_t i = 0; i < a.errors.size() && i < show; ++i)
                std::cout << "    " << a.errors[i] << "\n";
            if (show > 2 && a.errors.size() > show)
                std::cout << "    and " << a.errors.size() - show << " more\n";
        }
    };
    section(State::Broken, "DOES NOT COMPILE, errors inside code that no job builds", 5);
    section(State::Unnamed, "DOES NOT COMPILE, uses a name that this project never defines", 5);
    section(State::NeedsMore, "needs a second option, compiles with both", 0);
    section(State::Refused, "asks for something else, a header, a value or an #error", 2);
    section(State::Foreign, "written for another platform, a compiler or a library", 1);
    section(State::Elsewhere, "errors in other code, may need more options or a value", 1);
    section(State::NotEntered, "NOT TRIED, no switch was found that leads into the branch", 0);
    section(State::Compiles, "compiles", 0);
    size_t none = 0;
    for (size_t k = 0; k < results.size(); ++k)
        none += !results[k].commands && asked(k);
    if (none)
        std::cout << "NOT TRIED, this build does not compile the files: " << none << "\n";
    if (bad) {
        std::cout << "INCOMPLETE: " << plural(bad, "command") << " could not be used\n";
        return 2;
    }
    const size_t broken = count[size_t(State::Broken)] + count[size_t(State::Unnamed)];
    std::cout << plural(broken, "option does", "options do") << " not compile when switched on alone\n";
    return broken ? 1 : 0;
}

namespace {

struct Job {
    Settings settings;
    std::vector<const Way*> ways;
    bool change = false;           // is anything but flags allowed
    std::set<const Place*> places; // that no job before opens
    std::set<std::string> changes;
};

// Puts the ways into as few sets as it finds. All ways of a set are open at the
// same time, and every command of the build compiles with it.
class Planner {
public:
    Planner(Work& w, unsigned threads) : w_(w), threads_(threads)
    {
        for (auto& [name, g] : w.r.findings)
            for (auto& p : g.places) {
                all_.places.push_back(p);
                index_[&p] = all_.places.size() - 1;
            }
    }

    std::vector<Job> jobs;
    std::map<const Way*, std::string> alone; // does not go with this build at all, and why

    void run()
    {
        std::vector<const Way*> left;
        for (auto& x : w_.results)
            for (auto& way : x.good)
                left.push_back(&way);
        std::stable_sort(left.begin(), left.end(), [](auto* a, auto* b) { return a->places.size() > b->places.size(); });
        std::set<const Place*> open;
        while (!left.empty()) {
            // a job that needs nothing but flags is easier to add
            std::vector<const Way*> now;
            std::copy_if(left.begin(), left.end(), std::back_inserter(now), [](auto* x) { return !x->changes; });
            Job job = grow(now.empty() ? left : now, now.empty());
            if (job.ways.empty()) { // all of them stand in alone
                std::erase_if(left, [&](const Way* x) { return alone.count(x) != 0; });
                continue;
            }
            Trier::Together all = ask(job.settings, commands(), job.change);
            if (!all.failures.empty()) { // these are asked every time from now on
                const size_t before = witnesses_.size();
                for (size_t k = 0; k < all.failures.size() && k < 16; ++k)
                    witnesses_.insert(all.failures[k].first);
                if (witnesses_.size() == before) // asked before, and it had nothing to say then
                    alone[job.ways.back()] = all.failures[0].second;
                continue;
            }
            // one option can shut the branch of another, in a file that was not looked at for it
            const size_t before = witnesses_.size();
            std::map<const Way*, std::string> closed;
            for (auto* x : job.ways)
                for (const Place* p : x->places)
                    if (!all.places.count(at(p)) && !open.count(at(p))) {
                        closed[x] = p->file + ":" + std::to_string(p->line) + ": closed when all files are looked at";
                        witnesses_.insert(x->commands.begin(), x->commands.end());
                    }
            if (witnesses_.size() != before)
                continue;
            alone.insert(closed.begin(), closed.end()); // or the same job would come again
            for (const Place* p : all.places)
                if (open.insert(p).second)
                    job.places.insert(p);
            job.changes = std::move(all.changes);
            std::erase_if(left, [&](const Way* x) {
                return alone.count(x) || std::all_of(x->places.begin(), x->places.end(), [&](const Place* p) { return open.count(at(p)) != 0; });
            });
            if (!job.places.empty())
                jobs.push_back(std::move(job));
        }
    }

    const Place* at(const Place* of_finding) const { return &all_.places[index_.at(of_finding)]; }

private:
    Work& w_;
    unsigned threads_;
    Finding all_; // every place, so that one compiler call can answer for all
    std::map<const Place*, size_t> index_;
    std::set<size_t> witnesses_;

    std::vector<size_t> commands() const
    {
        std::vector<size_t> out(w_.facts->commands.size());
        for (size_t i = 0; i < out.size(); ++i)
            out[i] = i;
        return out;
    }

    static bool join_settings(Settings& to, const Settings& more)
    {
        for (auto& [n, v] : more)
            if (const auto x = to.find(n); x != to.end() && x->second != v)
                return false;
        to.insert(more.begin(), more.end());
        return true;
    }

    Trier::Together ask(const Settings& s, const std::vector<size_t>& which, bool change) const
    {
        constexpr size_t portion = 8;
        std::vector<Trier::Together> parts((which.size() + portion - 1) / portion);
        parallel(parts.size(), threads_, [&](size_t k) {
            const auto b = which.begin() + long(k * portion);
            parts[k] = Trier(*w_.facts, *w_.names, all_).together(s, {b, b + long(std::min(portion, which.size() - k * portion))}, change);
        });
        Trier::Together out;
        for (auto& p : parts) {
            out.places.insert(p.places.begin(), p.places.end());
            out.failures.insert(out.failures.end(), p.failures.begin(), p.failures.end());
            out.changes.insert(p.changes.begin(), p.changes.end());
        }
        return out;
    }

    // Do these go with what the job has? The answer is the reason why not.
    std::string fits(const Job& job, const std::vector<const Way*>& more) const
    {
        Settings s = job.settings;
        std::set<size_t> which = witnesses_;
        for (auto* x : more) {
            join_settings(s, x->settings);
            which.insert(x->commands.begin(), x->commands.end());
        }
        const Trier::Together t = ask(s, {which.begin(), which.end()}, job.change);
        if (!t.failures.empty())
            return t.failures[0].second;
        for (auto* list : {&more, &job.ways})
            for (auto* x : *list)
                if (std::all_of(x->commands.begin(), x->commands.end(), [&](size_t i) { return which.count(i) != 0; }))
                    for (const Place* p : x->places)
                        if (!t.places.count(at(p)))
                            return p->file + ":" + std::to_string(p->line) + ": closed when all files are looked at";
        return {};
    }

    void add(Job& job, std::vector<const Way*> more)
    {
        Settings s = job.settings;
        std::erase_if(more, [&](const Way* x) { return !join_settings(s, x->settings); });
        if (more.empty())
            return;
        const std::string why = fits(job, more);
        if (why.empty()) {
            job.settings = std::move(s);
            job.ways.insert(job.ways.end(), more.begin(), more.end());
        } else if (more.size() > 1) {
            const auto half = more.begin() + long(more.size() / 2);
            add(job, {more.begin(), half});
            add(job, {half, more.end()});
        } else if (job.ways.empty()) {
            alone[more[0]] = why;
        }
    }

    Job grow(std::vector<const Way*> from, bool change)
    {
        std::erase_if(from, [&](const Way* x) { return alone.count(x) != 0; });
        Job job;
        job.change = change;
        add(job, from);
        return job;
    }
};

} // namespace

int run_plan(const TryOptions& o)
{
    if (!o.json.empty() && !may_replace(o.json, "{\n\"format\":")) {
        std::cerr << "rsunbuilt: " << o.json << " is there and not from rsunbuilt, it was left as it is\n";
        return 2;
    }
    Work w;
    if (!try_all(o, true, w))
        return 2;
    Planner planner(w, o.threads);
    const bool usable = std::all_of(w.facts->problems.begin(), w.facts->problems.end(), [](auto& p) { return p.empty(); });
    if (usable)
        planner.run();
    if (const size_t bad = say_unusable(w)) {
        std::cout << "INCOMPLETE: " << plural(bad, "command") << " could not be used, there is no plan\n";
        return 2;
    }

    const Analysis& r = w.r;
    std::set<const Place*> open;
    std::ostringstream json;
    json << "{\n\"format\": 1,\n\"jobs\": [";
    size_t branches = 0;
    for (auto& [name, g] : r.findings)
        branches += g.places.size();
    for (size_t k = 0; k < planner.jobs.size(); ++k) {
        const Job& job = planner.jobs[k];
        std::vector<std::string> names;
        for (auto& [name, g] : r.findings)
            if (std::any_of(g.places.begin(), g.places.end(), [&](const Place& p) { return job.places.count(planner.at(&p)) != 0; }))
                names.push_back(name);
        open.insert(job.places.begin(), job.places.end());
        const std::string title = "extra-" + std::to_string(k + 1), flags = join(to_flags(job.settings));
        std::cout << title << "  " << plural(names.size(), "option") << ", " << plural(job.places.size(), "branch", "branches") << "\n  flags: " << flags << "\n";
        for (auto& c : job.changes)
            std::cout << "  change " << c << "\n";
        std::cout << "  opens:";
        for (auto& n : names)
            std::cout << " " << n << (&n == &names.back() ? "\n" : ",");
        json << (k ? "," : "") << "\n{\"name\": " << json_quote(title) << ", \"flags\": " << json_quote(flags) << ", \"branches\": " << job.places.size() << ", \"changes\": [";
        for (auto& c : job.changes)
            json << (&c == &*job.changes.begin() ? "" : ", ") << json_quote(c);
        json << "], \"options\": [";
        for (auto& n : names)
            json << (&n == &names[0] ? "" : ", ") << json_quote(n);
        json << "]}";
    }
    json << "],\n\"left\": [";

    size_t left = 0;
    for (size_t k = 0; k < r.findings.size(); ++k) {
        const auto& [name, g] = r.findings[k];
        const size_t closed = size_t(std::count_if(g.places.begin(), g.places.end(), [&](const Place& p) { return !open.count(planner.at(&p)); }));
        if (!closed || (!o.only.empty() && std::find(o.only.begin(), o.only.end(), name) == o.only.end()))
            continue;
        std::string why;
        const Result& x = w.results[k];
        for (auto& way : x.good)
            if (const auto a = planner.alone.find(&way); a != planner.alone.end())
                why = "breaks the build: " + a->second;
        if (why.empty() && !x.commands)
            why = "this build does not compile the files";
        if (why.empty())
            switch (x.shown.state) {
            case State::Broken:
            case State::Unnamed: why = "does not compile"; break;
            case State::Refused: why = "asks for something else"; break;
            case State::Foreign: why = "for another platform, a compiler or a library"; break;
            case State::Elsewhere: why = "errors in other code"; break;
            default: why = "no switch was found"; break;
            }
        if (!x.good.empty() && closed < g.places.size())
            why = std::to_string(closed) + " of " + plural(g.places.size(), "branch", "branches") + " stay closed, " + why;
        if (left == 0)
            std::cout << "in none of them, see rsunbuilt try:\n";
        std::cout << "  " << name << "  " << why << "\n";
        json << (left ? "," : "") << "\n{\"option\": " << json_quote(name) << ", \"why\": " << json_quote(why) << "}";
        ++left;
    }
    json << "]\n}\n";
    if (!planner.jobs.empty() || left)
        std::cout << "\n";
    if (planner.jobs.empty())
        std::cout << (left ? "no job would build more\n" : "no job is missing\n");
    else
        std::cout << plural(planner.jobs.size(), "more job") << " would build " << open.size() << " of " << plural(branches, "branch", "branches") << " that no job builds\n";
    if (!o.json.empty()) {
        std::ofstream f(o.json, std::ios::binary);
        f << json.str();
        f.close();
        if (!f) {
            std::cerr << "rsunbuilt: cannot write " << o.json << "\n";
            return 2;
        }
    }
    return planner.jobs.empty() && !left ? 0 : 1;
}

namespace {

// Looks for the commit that broke an option: the last one where its code
// compiles, and the next, where it does not.
class Search {
public:
    Search(const Work& w, History& h, const Finding& g, const Trace& t)
        : f_(*w.facts), h_(h), g_(g), t_(t), flags_(to_flags(t.settings))
    {
        prefix_ = f_.root == h.top() ? std::string() : f_.root.substr(h.top().size() + 1) + "/";
        std::istringstream in(g.option);
        for (std::string n; in >> n;)
            if (n != "+")
                names_.insert(n);
        lax_ = std::none_of(t.errors.begin(), t.errors.end(), [](auto& e) { return e.text.find("implicit") != e.text.npos || e.text.find("undeclared function") != e.text.npos; });
    }

    // The answer in words.
    std::vector<std::string> run()
    {
        const Commit head = h_.commit("HEAD");
        if (const State now = check(head.id); now.is != Is::Broken)
            return {"not in the last commit, so look at what is not committed yet" + (now.why.empty() ? "" : " (" + now.why + ")")};
        for (auto& [f, l] : preprocess(h_.inside(f_.commands[t_.command]), f_.root, f_.build, flags_).files)
            files_.insert(prefix_ + f);
        for (const Place& p : g_.places)
            files_.insert(prefix_ + p.file);

        Commit bad = head;
        State before;
        for (int again = 0; again < 50; ++again) { // once more for each name that the file had
            bad = oldest(h_.before(bad.id, files_), bad);
            if (bad.parents.empty())
                return h_.shallow() ? say("broken at least since", bad, ", this clone has no older commits. In GitHub Actions actions/checkout needs fetch-depth: 0")
                                    : say("came with the first commit,", bad, ", and did not compile then");
            before = check(bad.parents[0]);
            if (before.is == Is::Broken) { // a file that is no longer read made the difference
                bad = oldest(h_.before(bad.parents[0], {}, sound_), h_.commit(bad.parents[0]));
                if (bad.parents.empty())
                    continue;
                before = check(bad.parents[0]);
            }
            if (before.is != Is::Absent || !renamed(bad))
                break;
            before = check(bad.parents[0]);
            if (before.is != Is::Broken)
                break;
            bad = h_.commit(bad.parents[0]);
        }
        for (int depth = 0; depth < 4 && bad.parents.size() > 1 && before.is != Is::Broken; ++depth) { // which commit of the merged ones
            if (check(bad.parents[1]).is != Is::Broken)
                break;
            const Commit inner = oldest(h_.before(bad.parents[1], files_, bad.parents[0]), h_.commit(bad.parents[1]));
            if (inner.parents.empty())
                break;
            const State s = check(inner.parents[0]);
            if (s.is == Is::Broken)
                break;
            bad = inner;
            before = s;
        }
        if (before.is == Is::Works) {
            broke = true;
            std::vector<std::string> out = say("broke with", bad);
            if (!before.why.empty())
                out.push_back("before that the option adds no error, but the file has others: " + before.why);
            return out;
        }
        if (before.is == Is::Absent)
            return say("came with", bad, " and did not compile then");
        std::vector<std::string> out = say("broken at least since", bad);
        if (before.is == Is::Broken) // too many names, or a history that goes back and forth
            return out;
        out.push_back("older versions do not go with this build folder: " + before.why);
        for (const CompilerError& e : t_.errors)
            if (const Missing m = missing_names(e.text); !m.names.empty()) {
                if (const Commit c = h_.took_away(bad.parents[0], m.names[0], files_); !c.id.empty())
                    out.push_back(say("lines with " + m.names[0] + " were taken out with", c)[0]);
                break;
            }
        return out;
    }

    bool broke = false; // the commit is known, and it compiled before

private:
    enum class Is { Broken, Works, Absent, Unknown };
    struct State {
        Is is = Is::Unknown;
        std::string why;
    };

    static std::vector<std::string> say(const std::string& what, const Commit& c, const std::string& more = {})
    {
        return {what + " " + c.id.substr(0, 12) + " of " + c.date + more, "  " + c.subject};
    }

    // The oldest commit of the list that is broken and has only broken ones before it, as
    // far as they are looked at. The newest is known to be broken. Steps that double, then halves.
    Commit oldest(const std::vector<Commit>& all, const Commit& newest)
    {
        size_t lo = 0, hi = all.size(), step = 1;
        sound_.clear();
        if (all.empty())
            return newest;
        while (lo + 1 < hi) {
            const size_t k = hi == all.size() && lo + step < hi ? lo + step : hi == all.size() ? hi - 1 : (lo + hi) / 2;
            if (check(all[k].id).is == Is::Broken)
                lo = k, step *= 2;
            else
                hi = k;
        }
        if (hi < all.size())
            sound_ = all[hi].id;
        return all[lo];
    }

    std::string then(const std::string& file) const // relative to the repository
    {
        const auto x = old_.find(file);
        return x == old_.end() ? file : x->second;
    }

    // Did this commit give one of the files its name?
    bool renamed(const Commit& c)
    {
        bool any = false;
        std::set<std::string> wanted = {own_file()};
        for (const Place& p : g_.places)
            wanted.insert(prefix_ + p.file);
        for (const std::string& f : wanted)
            if (const std::string was = f.empty() ? f : h_.earlier_name(c, then(f)); !was.empty()) {
                old_[f] = was, ++renames_;
                files_.insert(was);
                any = true;
            }
        return any;
    }

    std::string own_file() const
    {
        const Command& c = f_.commands[t_.command];
        const std::string file = real_path(c, c.file);
        return file.rfind(h_.top() + "/", 0) == 0 ? file.substr(h_.top().size() + 1) : std::string();
    }

    bool about_option(const Scan& s, const Branch& b) const
    {
        for (const Branch* x = &b;; x = &s.branches[size_t(x->parent)]) {
            for (const Branch& arm : s.branches)
                if (arm.chain == x->chain && arm.line <= x->line)
                    for (auto& w : identifiers(arm.cond))
                        if (names_.count(w))
                            return true;
            if (x->parent < 0)
                return false;
        }
    }

    // What was said about a commit does not change, as long as the files have the same names.
    State check(const std::string& id)
    {
        const std::string key = id + std::to_string(renames_);
        if (const auto x = known_.find(key); x != known_.end())
            return x->second;
        return known_[key] = look(id);
    }

    State look(const std::string& id)
    {
        if (!h_.go_to(id))
            return {Is::Unknown, "git cannot write its files"};
        std::map<std::string, Scan> scans; // by the name that the compiler's messages will have
        auto scan = [&](const std::string& file) -> const Scan& {
            auto [x, fresh] = scans.try_emplace(file);
            std::string text;
            if (fresh && read_file(h_.place(h_.top() + "/" + prefix_ + file), text))
                x->second = scan_source(text);
            return x->second;
        };
        bool there = false;
        for (const Place& p : g_.places) {
            const std::string was = then(prefix_ + p.file);
            if (was.rfind(prefix_, 0) != 0)
                continue;
            const Scan& s = scan(was.substr(prefix_.size()));
            there |= std::any_of(s.branches.begin(), s.branches.end(), [&](auto& b) { return about_option(s, b); });
        }
        const std::string own = own_file();
        std::error_code ec;
        if (!there || (!own.empty() && !fs::exists(h_.place(h_.top() + "/" + then(own)), ec)))
            return {Is::Absent, {}};

        const Command& today = f_.commands[t_.command];
        Command c = h_.inside(today);
        if (!own.empty())
            c.file = h_.place(h_.top() + "/" + then(own));
        if (!own.empty() && then(own) != own)
            for (size_t i = 1; i < c.args.size(); ++i) {
                if (real_path(today, today.args[i]) == h_.top() + "/" + own)
                    c.args[i] = c.file;
                else
                    move_folder(own, then(own), c.args[i]);
            }
        // the older files are the real ones here, nothing may be looked up in those of today
        c.copied.clear();
        const std::string root = h_.place(f_.root), build = f_.build.empty() ? std::string() : h_.place(f_.build);
        bool strict = f_.bases[t_.command].strict;
        Errors errors = compile(c, {}, root, strict);
        if (!errors.empty() && strict && lax_)
            errors = compile(c, {}, root, strict = false);
        // other errors do not matter if the compiler goes on after them
        const Errors others = errors;
        if (others.size() > 50 || std::any_of(others.begin(), others.end(), [](auto& e) { return e.line == 0 || asks_for_file(e.text); }))
            return {Is::Unknown, print(errors[0])};

        std::vector<std::pair<std::string, std::string>> changed;
        const bool set = std::all_of(t_.lines.begin(), t_.lines.end(), [&](auto& x) { return change(x.first, x.second.first, x.second.second, changed); });
        bool entered = c.style == Style::Cl; // it only says so with marks
        if (set) {
            errors = compile(c, flags_, root, strict);
            std::erase_if(errors, [&](auto& e) { return std::any_of(others.begin(), others.end(), [&](auto& o) { return o.file == e.file && o.line == e.line && o.text == e.text; }); });
            if (errors.empty() && !entered)
                for (auto& [f, l] : preprocess(c, root, build, flags_).files) {
                    const Scan& s = scan(f);
                    for (const Branch& b : s.branches)
                        entered |= std::any_of(b.own.begin(), b.own.end(), [&, &lines = l](int n) { return size_t(n) < lines.size() && lines[size_t(n)]; }) && about_option(s, b);
                }
        }
        for (auto& [f, text] : changed)
            h_.write(f, text);
        if (!set)
            return {Is::Unknown, "the line that sets the option is another one"};
        if (errors.empty())
            return entered ? State{Is::Works, others.empty() ? std::string() : print(others[0])} : State{Is::Unknown, "the same switches do not open the branch"};
        for (const CompilerError& e : errors) {
            if (std::any_of(t_.errors.begin(), t_.errors.end(), [&](auto& x) { return x.text == e.text; }))
                return {Is::Broken, {}};
            if (absolute_path(e.file) || !others.empty()) // a new error can come from the others
                continue;
            const Scan& s = scan(e.file);
            if (const int b = Names::branch_at(s, e.line); b >= 0 && about_option(s, s.branches[size_t(b)]))
                return {Is::Broken, {}};
        }
        return {Is::Unknown, print(errors[0])};
    }

    // highs/a/x.c was src/a/x.c, so -I/p/highs was -I/p/src
    void move_folder(const std::string& now, const std::string& was, std::string& arg) const
    {
        size_t same = 0;
        while (same < now.size() && same < was.size() && now[now.size() - same - 1] == was[was.size() - same - 1])
            ++same;
        const size_t cut = now.find('/', now.size() - same);
        if (cut == now.npos || cut == 0)
            return;
        const std::string from = h_.place(h_.top()) + "/" + now.substr(0, cut), to = h_.place(h_.top()) + "/" + was.substr(0, was.size() - (now.size() - cut));
        const size_t at = arg.find(from);
        std::error_code ec;
        if (at == arg.npos || (at + from.size() < arg.size() && arg[at + from.size()] != '/') || fs::exists(arg.substr(at), ec))
            return;
        arg.replace(at, from.size(), to);
    }

    // The #define that try changes, in the older file. It can stand in another line there.
    bool change(const Site& at, const std::string& macro, std::optional<Value> value, std::vector<std::pair<std::string, std::string>>& changed) const
    {
        std::string file = at.file, text;
        if (file.rfind(h_.top() + "/", 0) == 0)
            file = h_.top() + "/" + then(file.substr(h_.top().size() + 1));
        if (!read_file(h_.place(file), text))
            return false;
        size_t found = 0, b = 0, e = 0;
        for (size_t i = 0; i < text.size();) {
            const size_t end = std::min(text.find('\n', i), text.size());
            std::string_view rest;
            const std::string_view line = std::string_view(text).substr(i, end - i), d = directive(line, &rest);
            if ((d == "define" || d == "undef") && rest.rfind(macro, 0) == 0 && (rest.size() == macro.size() || (!is_word(rest[macro.size()]) && rest[macro.size()] != '('))) {
                if (++found > 1 || line.find('\\') != line.npos || line.find("/*") != line.npos)
                    return false;
                b = i, e = end;
            }
            i = end + 1;
        }
        if (!found)
            return false;
        changed.emplace_back(file, text);
        text.replace(b, e - b, value ? "#define " + macro + " " + std::to_string(*value) : "");
        return h_.write(file, text);
    }

    const Trier::Facts& f_;
    History& h_;
    const Finding& g_;
    const Trace& t_;
    const Flags flags_;
    std::string prefix_;               // of the project in the repository
    std::set<std::string> names_;      // of the option
    std::set<std::string> files_;      // that the command reads, with the names that they had
    std::map<std::string, std::string> old_; // names of files today and then
    std::map<std::string, State> known_;
    int renames_ = 0;
    std::string sound_; // the commit next to the one that oldest found
    bool lax_ = false;  // calls of unknown functions do not matter here
};

} // namespace

int run_since(const TryOptions& o)
{
    Work w;
    if (!try_all(o, false, w))
        return 2;
    const size_t bad = say_unusable(w);
    std::unique_ptr<History> h;
    try {
        h = std::make_unique<History>(o.input.root, w.facts->build);
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: cannot read the history of the project: " << e.what() << "\n";
        return 2;
    }
    size_t alarms = 0, broke = 0;
    for (size_t k = 0; k < w.results.size(); ++k) {
        const Attempt& a = w.results[k].shown;
        if (!w.results[k].commands || a.state < State::Unnamed)
            continue;
        ++alarms;
        std::cout << w.r.findings[k].first << "  (" << a.flags << ")\n    " << a.errors[0] << "\n";
        if (a.trace.errors.empty()) {
            std::cout << "  the error is not in one place, see rsunbuilt try\n";
            continue;
        }
        Search s(w, *h, w.r.findings[k].second, a.trace);
        for (auto& l : s.run())
            std::cout << "  " << l << "\n";
        std::cout << std::flush;
        broke += s.broke;
    }
    if (bad) {
        std::cout << "INCOMPLETE: " << plural(bad, "command") << " could not be used\n";
        return 2;
    }
    std::cout << plural(alarms, "option does", "options do") << " not compile when switched on alone";
    if (alarms)
        std::cout << ", " << broke << " of them did before";
    std::cout << "\n";
    return alarms ? 1 : 0;
}
