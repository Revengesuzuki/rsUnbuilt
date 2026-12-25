// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "try.hpp"
#include "compdb.hpp"
#include "condition.hpp"
#include "mirror.hpp"
#include "names.hpp"
#include "preprocess.hpp"
#include "process.hpp"
#include "scan.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

// From harmless to certain.
enum class State { NotEntered, Compiles, Elsewhere, Foreign, Refused, NeedsMore, Unnamed, Broken };
constexpr size_t states = 8;

struct Attempt {
    State state = State::NotEntered;
    std::string flags;
    std::vector<std::string> errors;
    size_t entered = 0;
};

struct Result {
    Attempt shown;
    size_t wanted = 0, commands = 0;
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
    return e.file + (e.line ? ":" + std::to_string(e.line) : "") + ": " + e.text;
}

bool cplusplus(const Command& c)
{
    const std::string ext = fs::path(c.file).extension().string();
    return !(ext == ".c" || ext == ".m") || fs::path(c.args[0]).filename().string().find("++") != std::string::npos;
}

// Is there an #error in this line?
bool error_line(const std::string& file, int line)
{
    std::ifstream in(file, std::ios::binary);
    std::string l;
    for (int n = 0; n < line; ++n)
        if (!std::getline(in, l))
            return false;
    return directive(l) == "error";
}

// The errors without the lines around them. Empty when the file compiles.
// strict: calls of undeclared functions count, newer compilers refuse them in C.
std::vector<CompilerError> compile(const Command& c, const Flags& flags, const std::string& root, bool strict)
{
    std::vector<std::string> args = c.args;
    args.insert(args.end(), flags.begin(), flags.end());
    for (const char* a : {"-fsyntax-only", "-fdiagnostics-color=never", "-fmax-errors=0"})
        args.push_back(a);
    args.push_back(strict ? "-Werror=implicit-function-declaration" : "-w");
    ProcessResult p = run_process(args, c.dir, [](std::string_view) {});
    std::vector<CompilerError> out;
    if (p.status == 0)
        return out;
    auto place = [&](const std::string& f) {
        std::string s = real_path(c, f);
        return s.rfind(root + "/", 0) == 0 ? s.substr(root.size() + 1) : s;
    };
    std::istringstream in(p.errors);
    std::string first;
    for (std::string l; std::getline(in, l);) {
        CompilerError e;
        if (parse_error(l, e)) {
            // clang leaves the word away
            if (e.text.rfind("#error", 0) != 0 && error_line(real_path(c, e.file), e.line))
                e.text = "#error " + e.text;
            e.file = place(e.file);
            if (size_t w = e.text.find(" [-W"); w != l.npos)
                e.text.erase(w);
            out.push_back(e);
        } else if (size_t n = l.find(": note: "); n != l.npos && !out.empty()) {
            if (l.find("previous", n) != l.npos || l.find("originally", n) != l.npos)
                if (parse_error(l.replace(n, 8, ": error: "), e) && out.back().earlier.empty())
                    out.back().earlier = place(e.file);
        } else if (first.empty() && l.find("error") != l.npos) {
            first = l;
        }
    }
    if (out.empty())
        out.push_back({c.file, 0, first.empty() ? "the compiler failed without a message" : first, {}});
    return out;
}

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

bool inside(const Finding& g, const CompilerError& e)
{
    return std::any_of(g.places.begin(), g.places.end(), [&](const Place& p) { return p.file == e.file && p.line < e.line && e.line <= p.end; });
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
    struct Facts {
        const Analysis& a;
        std::string root, build;
        std::vector<Command> commands;
        std::vector<char> strict; // may the command be compiled in the strict way
        std::vector<std::vector<std::string>> reads;
        std::vector<std::string> problems;
        std::mutex lock;
        std::vector<std::unique_ptr<Mirror>> mirrors;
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
        for (size_t i : chosen_)
        {
            const Preprocessed p = preprocess(f_.commands[i], f_.root, f_.build, {}, true);
            for (auto& [f, l] : p.files)
                read_.insert(f);
            for (auto& [n, d] : p.definitions) {
                if (!d.gone)
                    bodies_.emplace(n, d.body);
                if (!d.file.empty() && (d.file.rfind(f_.root + "/", 0) == 0 || (!f_.build.empty() && d.file.rfind(f_.build + "/", 0) == 0)))
                    from_project_.insert(n);
            }
        }

        std::set<std::string> done;
        auto go = [&](const Settings& s) {
            const Flags flags = to_flags(s);
            if (flags.empty() || done.size() >= most_attempts || !done.insert(join(flags)).second)
                return;
            keep(r, attempt(s));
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
                all[n] = g_.off ? std::optional<long>(0) : std::optional<long>(1);
            go(all);
        }
        if (entered_.empty()) {
            collect(true);
            for (auto& [p, s] : todo)
                if (entered_.empty())
                    go(s);
        }
        r.shown.entered = entered_.size();
        give_back();
        return r;
    }

private:
    static constexpr size_t most_attempts = 6, most_candidates = 12, most_rounds = 5;
    static constexpr int most_depth = 3; // macros that set macros

    Facts& f_;
    Names& names_;
    const Finding& g_;
    std::vector<size_t> chosen_;
    std::map<std::string, std::string> bodies_; // macros before anything is changed
    std::set<std::string> from_project_;        // those that a project file sets or takes away
    std::set<std::string> read_;                // project files that the commands read
    std::unique_ptr<Mirror> mirror_;
    std::set<const Place*> entered_;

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

    // a few commands that together read every place
    void choose()
    {
        for (auto& p : g_.places) {
            auto has = [&](size_t i) { return f_.problems[i].empty() && std::find(f_.reads[i].begin(), f_.reads[i].end(), p.file) != f_.reads[i].end(); };
            if (std::any_of(chosen_.begin(), chosen_.end(), has))
                continue;
            size_t pick = f_.commands.size();
            for (size_t i = 0; i < f_.commands.size(); ++i)
                if (has(i) && (pick == f_.commands.size() || f_.commands[i].file.ends_with(p.file)))
                    pick = i;
            if (pick < f_.commands.size())
                chosen_.push_back(pick);
        }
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
        std::vector<Settings> out;
        for (auto& way : w) {
            std::set<std::string> change;
            bool possible = true;
            for (const Need& n : way) {
                const bool mine = for_option && std::find(names.begin(), names.end(), n.name) != names.end();
                if (!mine && holds(n, now(n.name)) && !(suspicious && from_project_.count(n.name)))
                    continue;
                change.insert(n.name);
                const Kind k = f_.a.project.macro_kind(n.name, f_.a.origins, false);
                possible &= mine || !(k == Kind::Platform || k == Kind::Docs || (k == Kind::External && f_.a.origins.count(n.name)));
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

    // The needs of a branch and of the branches around it.
    Ways path(const Scan& s, int branch, int depth)
    {
        Ways w = {{}};
        for (int i = branch; i >= 0; i = s.branches[size_t(i)].parent) {
            const Branch& b = s.branches[size_t(i)];
            if (i != branch && (b.entered || header_guard(s, b)))
                continue;
            for (const Branch& x : s.branches) {
                if (x.chain != b.chain || x.line > b.line || x.kind == "else")
                    continue;
                const bool want = x.line == b.line;
                const bool def = x.kind == "ifdef" || x.kind == "elifdef", undef = x.kind == "ifndef" || x.kind == "elifndef";
                if (def || undef) {
                    if (auto ids = identifiers(x.cond); !ids.empty())
                        w = both(w, {{Need{ids[0], def == want ? Need::Defined : Need::Undefined, 0}}});
                } else {
                    w = both(w, solve(x.cond, want));
                }
            }
        }
        if (depth >= most_depth)
            return w;
        // a macro that the source sets from other conditions is no switch, those conditions are
        const std::vector<std::string> names = option_names();
        const MacroTable now = table(bodies_);
        Ways out;
        for (auto& way : w) {
            Ways here = {{}};
            for (const Need& n : way) {
                Ways origin;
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

    // The ways not to enter a branch: its own condition is false or an earlier arm is taken.
    static Ways avoid(const Scan& s, int branch)
    {
        const Branch& b = s.branches[size_t(branch)];
        Ways out;
        for (const Branch& x : s.branches) {
            if (x.chain != b.chain || x.line > b.line || x.kind == "else")
                continue;
            const bool want = x.line != b.line;
            Ways w;
            if (x.kind == "ifdef" || x.kind == "elifdef" || x.kind == "ifndef" || x.kind == "elifndef") {
                const bool def = x.kind == "ifdef" || x.kind == "elifdef";
                if (auto ids = identifiers(x.cond); !ids.empty())
                    w = {{Need{ids[0], def == want ? Need::Defined : Need::Undefined, 0}}};
            } else {
                w = solve(x.cond, want);
            }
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

    Command command(size_t i, bool copy) const { return copy ? mirror_->inside(f_.commands[i]) : f_.commands[i]; }

    Look look(const Settings& s, bool copy, const std::vector<size_t>& which) const
    {
        Look l;
        const Flags flags = to_flags(s);
        for (size_t i : which) {
            const Command c = command(i, copy);
            Preprocessed p = preprocess(c, f_.root, f_.build, flags);
            bool here = false;
            for (auto& pl : g_.places)
                if (seen_inside(p.files, pl, scan(pl)))
                    l.places.insert(&pl), here = true;
            l.starts.push_back(l.errors.size());
            for (auto& e : compile(c, flags, f_.root, f_.strict[i]))
                if ((here || inside(g_, e) || asks_for_file(e.text) || hash_error(e.text)) && !l.has(e)) {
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

    // A header of the project may set a macro again after the command line did.
    // Changes those lines in a copy of the project. False if there are none.
    bool change_headers(const Settings& s, std::set<std::string>& where, const std::vector<size_t>& which)
    {
        if (std::none_of(s.begin(), s.end(), [&](auto& x) { return from_project_.count(x.first); }))
            return false;
        const Flags flags = to_flags(s);
        try {
            if (mirror_)
                mirror_->reset();
            for (int round = 0; round < 4; ++round) {
                bool changed = false;
                for (size_t i : which) {
                    const Preprocessed p = preprocess(command(i, mirror_ != nullptr), f_.root, f_.build, flags, true);
                    const auto bodies = bodies_of(p);
                    for (auto& [n, v] : s) {
                        const MacroState is = macro_state(bodies, n);
                        auto d = p.definitions.find(n);
                        if (d == p.definitions.end() || d->second.file.empty() || (v ? is.number == v : !is.defined))
                            continue;
                        const std::string ext = fs::path(d->second.file).extension().string();
                        if (ext != ".h" && ext != ".hh" && ext != ".hpp" && ext != ".hxx")
                            continue; // a source file sets it for its own use
                        borrow();
                        if (mirror_->redefine(d->second.file, d->second.line, n, v)) {
                            changed = true;
                            where.insert(d->second.file.substr(d->second.file.rfind('/') + 1) + ":" + std::to_string(d->second.line));
                        }
                    }
                }
                if (!changed)
                    break;
            }
        } catch (const std::exception&) {
            mirror_.reset(); // the folder for temporary files is full or not writable
            return false;
        }
        return !where.empty();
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
        mirror_ = std::make_unique<Mirror>(f_.root, f_.build);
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
        Look l = look(s, false, chosen_);
        std::set<std::string> where;
        if ((l.places.empty() || !l.errors.empty()) && change_headers(s, where, chosen_) && copy_works()
            && change_headers(s, where, chosen_)) {
            Look n = look(s, true, chosen_);
            if (n.places.size() >= l.places.size() && !(n.places.empty() && n.errors.empty())) {
                l = std::move(n);
                l.where = where;
            }
        }
        entered_.insert(l.places.begin(), l.places.end());
        return judge(s, std::move(l));
    }

    // A build system can depend on the place of the project in a way that a copy
    // breaks. Takes all changes out of the copy.
    bool copy_works()
    {
        mirror_->reset();
        if (!copy_checked_) {
            copy_checked_ = true;
            copy_works_ = std::all_of(chosen_.begin(), chosen_.end(), [&](size_t i) { return preprocess(command(i, true), f_.root, f_.build).problem.empty(); });
        }
        return copy_works_;
    }
    bool copy_checked_ = false, copy_works_ = false;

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
        a.flags = describe(s, s, l);
        if (l.errors.empty()) {
            a.state = l.places.empty() ? State::NotEntered : State::Compiles;
            return a;
        }
        if (!l.asks()) {
            Settings all = s;
            std::string wish;
            look_for_more(all, l, wish);
            a.flags = describe(s, all, l);
            if (l.errors.empty()) {
                a.state = State::NeedsMore;
                return a;
            }
            if (!wish.empty()) {
                a.state = State::Refused;
                a.errors = {wish};
                return a;
            }
            if (std::set<std::string> same; !l.where.empty() && !l.refusals)
                change_headers(all, same, chosen_); // the last thing tried may be another one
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
        for (int pass = 0; pass < 2; ++pass) // those that explain the state first
            for (auto& e : l.errors) {
                const bool fits = a.state == State::Refused ? asks_for_file(e.text) || hash_error(e.text) : inside(g_, e);
                if (fits == (pass == 0))
                    a.errors.push_back(print(e));
            }
        return a;
    }

    // What kind of trouble one command's errors are.
    State weigh(const Settings& s, const Look& l, size_t begin, size_t end)
    {
        const std::vector<CompilerError>& all = l.errors;
        State first = State::NotEntered;
        for (size_t i = begin; i < end; ++i)
            if (hash_error(all[i].text) || asks_for_file(all[i].text))
                return State::Refused;
        for (size_t i = begin; i < end; ++i) {
            const CompilerError& e = all[i];
            if (!inside(g_, e))
                continue;
            State now = State::Broken;
            const Missing m = missing_names(e.text);
            if (uses_value(s, e))
                now = State::Refused;
            else if (!e.earlier.empty() && e.earlier != e.file)
                now = State::Elsewhere;
            else if (!m.owner.empty())
                now = names_.definitions(m.owner).empty() && m.owner.find('<') == m.owner.npos ? State::Foreign : State::Broken;
            else if (!m.names.empty() && std::all_of(m.names.begin(), m.names.end(), [&](auto& n) { return names_.definitions(n).empty(); }))
                now = names_.foreign(m.names[0]) ? State::Foreign : State::Unnamed;
            else if (!m.names.empty() && other_header(m.names[0], l))
                now = State::Refused;
            else if (!m.names.empty() && out_of_reach(m.names[0]))
                now = State::Foreign;
            if (first == State::NotEntered)
                first = now;
            else if (first == State::Unnamed && now == State::Broken && !m.owner.empty())
                first = now;
        }
        return first == State::NotEntered && end > begin ? State::Elsewhere : first;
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
                bool copy = change_headers(with, where, probe);
                Look n = look(with, copy, probe);
                if (!n.asks() && !n.better(before) && n.refusals <= before.refusals)
                    continue;
                if (!n.asks() && chosen_.size() > 1 && n.refusals <= before.refusals) {
                    where.clear();
                    copy = change_headers(with, where, chosen_);
                    n = look(with, copy, chosen_);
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
    };

    std::vector<Candidate> candidates(const Look& l, const Settings& have, std::set<std::string>& done)
    {
        std::map<std::string, Candidate> found;
        std::string about, home;
        auto offer = [&](const std::vector<Settings>& list, int rank) {
            for (const Settings& c : list) {
                bool clash = false;
                Settings news;
                for (auto& [n, v] : c) {
                    auto h = have.find(n);
                    if (h == have.end())
                        news[n] = v;
                    clash |= (h != have.end() && h->second != v) || (!v && f_.a.project.macro_kind(n, f_.a.origins, false) != Kind::Option);
                }
                if (clash || news.empty())
                    continue;
                const std::string key = join(to_flags(news));
                if (done.count(key))
                    continue;
                const int r = rank * 8 + int(std::min<size_t>(news.size(), 7));
                auto [it, fresh] = found.try_emplace(key, Candidate{r, news, {}, {}});
                it->second.rank = std::min(it->second.rank, r);
                it->second.names.insert(about);
                it->second.files.insert(home);
            }
        };
        auto add = [&](const Site& at, int rank) {
            const Scan& s = f_.a.project.sources.at(at.file);
            if (const int b = Names::branch_at(s, at.line); b >= 0)
                offer(plan(s, b, false, false, true), rank + (read_.count(at.file) ? 0 : 2));
        };
        std::set<std::string> asked;
        for (size_t i = 0; i < l.errors.size() && i < 24; ++i) {
            const CompilerError& e = l.errors[i];
            if (hash_error(e.text)) { // whatever takes the compiler past it
                auto it = f_.a.project.sources.find(e.file);
                if (it == f_.a.project.sources.end())
                    continue;
                const Scan& s = it->second;
                about = e.text;
                home = e.file;
                int rank = 0;
                for (int b = Names::branch_at(s, e.line); b >= 0 && rank < 3; b = s.branches[size_t(b)].parent, ++rank)
                    offer(settings(avoid(s, b), false), rank);
                continue;
            }
            if (l.refusals)
                continue; // first things first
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
                for (const Site& d : names_.definitions(n)) {
                    if (++looked > 200)
                        break;
                    home = d.file;
                    add(d, (i == 0 ? 0 : 1) + (k < sure ? 0 : 3) + (homes.empty() || homes.count(d.file) ? 0 : 4));
                    if (d.file != e.file && looked <= 40 && m.owner.empty())
                        for (const Site& x : names_.includes(d.file))
                            add(x, 4);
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
        if (c.files.count(e.file))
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
            if (compile(c, flags, f_.root, f_.strict[i]).empty())
                continue;
            const std::string std = cplusplus(c) ? "-std=gnu++20" : "-std=gnu17";
            Flags more = flags;
            more.push_back(std);
            if (!compile(c, more, f_.root, f_.strict[i]).empty())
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
    e = {l.substr(0, line), std::stoi(n), l.substr(at + skip), {}};
    return true;
}

int run_try(const TryOptions& o)
{
    Mirror::clean_up_on_signals();
    const std::string& root = o.input.root;
    Analysis r;
    std::vector<Command> commands;
    fs::path db = o.build;
    if (fs::is_directory(db))
        db /= "compile_commands.json";
    try {
        r = analyse(o.input);
        commands = load_commands(db.string());
    } catch (const std::exception& e) {
        std::cerr << "rsunbuilt: " << e.what() << "\n";
        return 2;
    }
    for (const std::string& n : o.only)
        if (std::none_of(r.findings.begin(), r.findings.end(), [&](auto& f) { return f.first == n; }))
            r.gaps.push_back(n + " is not among the never-built options of these records");
    if (!r.gaps.empty()) {
        std::cerr << "INCOMPLETE, nothing was tried:\n";
        for (auto& g : r.gaps)
            std::cerr << "  " << g << "\n";
        return 2;
    }

    // which command reads which file, and does it compile as it is
    const std::string build = build_folder(db.string(), root);
    commands.erase(std::remove_if(commands.begin(), commands.end(), [](const Command& c) { return c.skip; }), commands.end());
    std::set<std::string> wanted;
    for (auto& [name, g] : r.findings)
        for (auto& p : g.places)
            wanted.insert(p.file);
    Trier::Facts facts{r, root, build, std::move(commands), {}, {}, {}, {}, {}};
    const size_t n = facts.commands.size();
    facts.strict.resize(n);
    facts.reads.resize(n);
    facts.problems.resize(n);
    parallel(n, o.threads, [&](size_t i) {
        const Command& c = facts.commands[i];
        Preprocessed p = preprocess(c, root, build);
        facts.problems[i] = p.problem;
        for (auto& [f, l] : p.files)
            if (wanted.count(f))
                facts.reads[i].push_back(f);
        if (!facts.problems[i].empty() || facts.reads[i].empty())
            return;
        if (!cplusplus(c) && compile(c, {}, root, true).empty())
            facts.strict[i] = 1;
        else if (auto e = compile(c, {}, root, false); !e.empty())
            facts.problems[i] = print(e[0]);
    });
    size_t bad = 0;
    for (size_t i = 0; i < n; ++i)
        if (!facts.problems[i].empty()) {
            if (bad++ == 0)
                std::cerr << "INCOMPLETE, some files do not compile before any option is changed.\n"
                             "Build the project first, it may generate headers.\n";
            if (bad <= 5)
                std::cerr << "  " << facts.commands[i].file << ": " << facts.problems[i] << "\n";
        }

    Names names(r);
    std::vector<Result> results(r.findings.size());
    auto asked = [&](size_t k) { return o.only.empty() || std::find(o.only.begin(), o.only.end(), r.findings[k].first) != o.only.end(); };
    parallel(r.findings.size(), o.threads, [&](size_t k) {
        if (asked(k))
            results[k] = Trier(facts, names, r.findings[k].second).run();
    });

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
    section(State::Foreign, "written for another platform or compiler", 1);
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
