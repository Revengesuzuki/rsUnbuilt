// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "classify.hpp"
#include "system.hpp"
#include "condition.hpp"
#include "preprocess.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;

const char* kind_name(Kind k)
{
    switch (k) {
    case Kind::Option: return "option";
    case Kind::BuiltElsewhere: return "option built elsewhere";
    case Kind::Platform: return "platform or compiler";
    case Kind::Probe: return "configure check";
    case Kind::External: return "library or system value";
    case Kind::Derived: return "set by the source";
    case Kind::Fallback: return "default definition";
    case Kind::Constant: return "constant condition";
    case Kind::Docs: return "documentation only";
    }
    return "";
}

namespace {

bool contains(const std::string& s, const char* p) { return s.find(p) != s.npos; }
bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

// Names compilers and platforms used before the reserved underscore spelling,
// and names that build systems pass for a platform.
bool platform_name(const std::string& m)
{
    if (starts(m, "__") || (m.size() > 1 && m[0] == '_' && std::isupper(static_cast<unsigned char>(m[1]))))
        return true;
    static const std::set<std::string> names = {
        "aix", "amiga", "amigaos", "android", "apollo", "applec", "atari", "atarist", "beos", "bsd", "bsdi", "c_plusplus", "cbmc", "compiler_clang", "compiler_gcc", "compiler_msvc", "cplusplus", "cygwin", "darwin", "djgpp", "dos", "dos32", "dos32x", "emscripten",
        "freebsd", "haiku", "hpux", "i386", "i486", "i586", "i686", "ibmpc", "iris4d", "kernel", "linux", "lint", "mach", "macintosh", "macos", "macosx", "mieee", "mingw", "mingw32", "mips", "mpe", "msdos",
        "msvc", "netbsd", "next", "openbsd", "os2", "os400", "osx", "qnx", "rc_invoked", "riscos", "sgi", "sh3", "sh4", "solaris", "sparc", "sun",
        "sunos", "sunos4", "sunos5", "svr4", "swig", "symbian", "sys16bit", "ultrix", "under_ce", "unicode", "unix", "vax", "vms", "vxworks", "watcom", "win16", "win32", "win64", "wince",
        "windows", "winrt"};
    std::string l = lower(m);
    if (names.count(l) || l == "_cplusplus_" || l == "os_win" || l.ends_with("_os_win") || starts(m, "TARGET_OS_") || starts(m, "TARGET_CPU_") || starts(m, "WINAPI_"))
        return true;
    if (const size_t b = m.size() > 6 && m.ends_with("__") ? m.rfind("__", m.size() - 3) : m.npos; b != m.npos && names.count(l.substr(b + 2, l.size() - b - 4))) // LIB__UNIX__
        return true;
    for (const char* order : {"little_endian", "littleendian", "big_endian", "bigendian"}) // LIB_BIG_ENDIAN
        if (l.ends_with(order))
            return true;
    // hpux11, netbsd1: with the version of the system
    static const std::set<std::string> versioned = {"aix", "darwin", "freebsd", "hpux", "irix", "netbsd", "openbsd", "osf", "solaris", "sunos"};
    if (const size_t e = l.find_last_not_of("0123456789"); e != l.npos && e + 1 < l.size() && versioned.count(l.substr(0, e + 1)))
        return true;
    // AIX_CC, PROJECT_UNIX_OPENBSD, SENDFILE_IS_MACOSX: the platform is the first or last word
    static const std::set<std::string> words = {
        "aarch64", "arm", "arm64", "armv7", "armv8", "ia64", "loongarch", "loongarch64", "m68k", "mips", "mips64", "neon", "nios2", "power8", "power9", "powerpc", "ppc", "ppc32", "ppc64",
        "riscv", "riscv32", "riscv64", "s390", "s390x", "sparc", "sparc64", "altivec", "lasx", "lsx", "rvv", "sve", "sve2", "vsx", "esp32", "esp8266", "espidf", "stm32", "nrf51", "nrf52", "nrf53", "nrf91",
        "3ds", "dreamcast", "gamecube", "ps2", "ps3", "ps4", "ps5", "psp", "psp2", "vita", "wii", "wiiu", "xbox",
        "sunos", "ultrix", "aix", "android", "bsd", "cygwin", "cygwin32", "darwin", "djgpp", "dragonfly", "dragonflybsd", "dos", "dos32", "dos32x", "emscripten", "freebsd", "haiku", "hpux", "icc", "ios", "linux", "macos", "macosx",
        "freertos", "mingw", "msdos", "msvc", "netbsd", "nuttx", "openbsd", "osx", "palmos", "plan9", "qnx", "solaris", "swig", "threadx", "vxworks", "wasm", "watcom", "win32", "win64", "winapi", "wince", "windows", "winnt", "zephyr"};
    if (words.count(l.substr(0, l.find('_'))) || words.count(l.substr(l.rfind('_') + 1)))
        return true;
    // FOO_DLL_IMPORT, BUILD_DLL, USE_WIN32_IDN
    static const std::set<std::string> anywhere = {"dll", "win32", "win64", "wince", "winapi", "msvc", "mingw", "freertos", "nuttx", "vxworks", "watcom", "zephyr",
                                                   "aarch64", "arm", "arm32", "arm64", "neon", "loongarch", "mips", "powerpc", "ppc32", "ppc64", "riscv", "riscv32", "riscv64", "s390x",
                                                   "altivec", "lasx", "lsx", "rvv", "sve", "sve2", "vsx"};
    for (size_t b = 0; b != l.npos && b < l.size();) {
        size_t e = l.find('_', b);
        const std::string w = l.substr(b, e == l.npos ? e : e - b);
        if (anywhere.count(w))
            return true;
        for (const char* model : {"armv", "cortexa", "cortexm", "loongson", "neoverse", "ppc"}) // CORTEXA15, PPC970
            if (starts(w, model) && w.find_first_of("0123456789") != w.npos)
                return true;
        b = e == l.npos ? e : e + 1;
    }
    return false;
}

// #ifdef notdef is an old way to write #if 0
bool means_never(const std::string& m)
{
    static const std::set<std::string> names = {"notdef", "notyet", "not_yet", "notused", "not_used", "unused", "notneeded", "not_needed", "never", "deadcode", "dead_code", "deletedcode", "deleted_code", "comment", "comment_only"};
    const std::string l = lower(m);
    return names.count(l) || l.ends_with("_comment") || l.ends_with("do_not_compile");
}

// GL_VERSION_3_2, VK_VERSION_1_0, LIBRESSL_VERSION_NUMBER: how some libraries say what they offer
bool version_name(const std::string& m)
{
    if (m.ends_with("_VERSION") && m.find('_') + 8 == m.size()) // QT_VERSION
        return true;
    const size_t v = m.find("_VERSION_");
    if (v == m.npos || v == 0)
        return false;
    const std::string rest = m.substr(v + 9);
    if (rest == "NUMBER" || rest == "NUM" || rest == "HEX" || rest == "INT" || rest == "CODE")
        return true;
    return rest.find('_') != rest.npos && rest.find_first_not_of("0123456789_") == rest.npos;
}

// OPENSSL_IS_BORINGSSL gives OPENSSL_. Empty for prefixes that say nothing.
std::string library_prefix(const std::string& m)
{
    static const std::set<std::string> common = {"NO", "USE", "WITH", "WITHOUT", "ENABLE", "DISABLE", "DEBUG", "BUILD", "MAX", "MIN", "TEST"};
    size_t u = m.find('_');
    if (u == m.npos || u < 3 || common.count(m.substr(0, u)))
        return {};
    return m.substr(0, u + 1);
}

bool probe_name(const std::string& m)
{
    return starts(m, "HAVE_") || contains(m, "_HAVE_") || starts(m, "SIZEOF_") || contains(m, "_SIZEOF_") || starts(m, "HAS_") || starts(m, "NEED_");
}

// FOO_H, foo_hpp, FOO_INCLUDED. NO_STDIO_H and USE_UNISTD_H are switches.
bool guard_name(const std::string& m)
{
    std::string l = lower(m);
    while (!l.empty() && l.back() == '_')
        l.pop_back();
    if (!(l.ends_with("_h") || l.ends_with("_hh") || l.ends_with("_hpp") || l.ends_with("_included")))
        return false;
    static const std::set<std::string> verbs = {"no", "use", "with", "without", "enable", "disable", "lacks", "omit", "config", "need", "needs", "have", "has"};
    for (size_t b = 0; b != l.npos && b < l.size();) {
        size_t e = l.find('_', b);
        if (verbs.count(l.substr(b, e == l.npos ? e : e - b)))
            return false;
        b = e == l.npos ? e : e + 1;
    }
    return true;
}

// 0x30000000L > X, X >= 3: the macro is read as a number that somebody else sets.
bool compares(const std::string& cond)
{
    for (size_t i = 0; i < cond.size(); ++i) {
        char c = cond[i], n = i + 1 < cond.size() ? cond[i + 1] : '\0';
        if ((c == '<' || c == '>') && n == c) {
            ++i;
            continue;
        }
        if (c == '<' || c == '>' || (c == '=' && n == '='))
            return true;
    }
    return false;
}

// Is some use of the name in this condition followed by a parenthesis?
bool called(const std::string& cond, const std::string& name)
{
    for (size_t at = cond.find(name); at != cond.npos; at = cond.find(name, at + name.size())) {
        const size_t e = cond.find_first_not_of(' ', at + name.size());
        if ((at == 0 || !is_word(cond[at - 1])) && e != cond.npos && cond[e] == '(')
            return true;
    }
    return false;
}

bool negated(const Branch& b)
{
    if (b.kind == "ifndef" || b.kind == "elifndef")
        return true;
    for (size_t i = 0; i < b.cond.size(); ++i)
        if (b.cond[i] == '!' && (i + 1 >= b.cond.size() || b.cond[i + 1] != '='))
            return true;
    return false;
}

// Only names, "defined", parentheses and &&: entering it means every name is on.
bool plain(const std::string& cond)
{
    for (char c : cond)
        if (!is_word(c) && c != ' ' && c != '(' && c != ')' && c != '&')
            return false;
    return true;
}

bool source_name(const std::string& ext)
{
    static const std::set<std::string> e = {".c", ".cc", ".cpp", ".cxx", ".c++", ".h", ".hh", ".hpp", ".hxx", ".h++",
                                            ".inl", ".inc", ".ipp", ".tcc", ".tpp", ".m", ".mm"};
    return e.count(ext) != 0;
}

bool build_name(const std::string& name, const std::string& ext)
{
    return name == "CMakeLists.txt" || ext == ".cmake" || ext == ".mk" || ext == ".am" || ext == ".ac" || ext == ".gyp" || ext == ".gypi"
        || name == "meson.build" || starts(name, "Makefile") || starts(name, "makefile") || name == "GNUmakefile" || starts(name, "configure.");
}

// The name after #define and then those in its body, without the parameters.
// In __has_builtin(__builtin_##name) only __has_builtin counts.
std::vector<std::string> body_names(std::string_view define)
{
    std::vector<std::string> out;
    size_t n = 0;
    while (n < define.size() && is_word(define[n]))
        ++n;
    out.emplace_back(define.substr(0, n));
    std::vector<std::string> own;
    if (n < define.size() && define[n] == '(') {
        const size_t e = std::min(define.find(')', n), define.size());
        own = identifiers(define.substr(n, e - n));
        n = e;
    }
    const std::string body(define.substr(n));
    for (auto& w : identifiers(body)) {
        if (std::find(own.begin(), own.end(), w) != own.end())
            continue;
        bool pasted = true; // everywhere it stands
        for (size_t at = body.find(w); at != body.npos && pasted; at = body.find(w, at + w.size())) {
            size_t b = at, e = at + w.size();
            if ((b > 0 && is_word(body[b - 1])) || (e < body.size() && is_word(body[e])))
                continue;
            while (b > 0 && body[b - 1] == ' ')
                --b;
            while (e < body.size() && body[e] == ' ')
                ++e;
            pasted = (b > 0 && body[b - 1] == '#') || (e < body.size() && body[e] == '#');
        }
        if (!pasted)
            out.push_back(w);
    }
    return out;
}

} // namespace

void Project::read_build_file(const std::string& rel, const std::string& text)
{
    int line = 1;
    size_t counted = 0;
    auto where = [&](size_t at) {
        for (; counted < at; ++counted)
            line += text[counted] == '\n';
        return rel + ":" + std::to_string(line);
    };
    auto word_at = [&](size_t i) {
        size_t b = i;
        while (i < text.size() && is_word(text[i]))
            ++i;
        return text.substr(b, i - b);
    };
    const bool cmake = rel.ends_with("CMakeLists.txt") || rel.ends_with(".cmake");
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '#') { // comments hold plenty of old options
            while (i < text.size() && text[i] != '\n')
                ++i;
            continue;
        }
        if (text[i] == '-' && i + 2 < text.size() && text[i + 1] == 'D' && (i == 0 || !is_word(text[i - 1]))) {
            std::string w = word_at(i + 2);
            if (tested_.count(w))
                offered_.emplace(w, where(i));
            else if (const size_t e = i + 2 + w.size(); e < text.size() && text[e] == '=')
                values_.emplace(w, where(i));
            i += 1 + w.size();
            continue;
        }
        if (!cmake && is_word(text[i])) {
            const std::string w = word_at(i);
            i += w.size();
            if (w == "AC_DEFINE" || w == "AC_DEFINE_UNQUOTED")
                if (const size_t b = text.find_first_not_of("([ \t\n", i); b != text.npos && text[i] == '(')
                    autoconf_.insert(word_at(b));
            if ((w == "set" || w == "set10" || w == "set_quoted") && rel.ends_with("meson.build") && text.compare(i, 2, "('") == 0)
                autoconf_.insert(word_at(i + 2));
            --i;
            continue;
        }
        if (!cmake || !std::isalpha(static_cast<unsigned char>(text[i])))
            continue;
        const size_t at = i;
        std::string call = lower(word_at(i));
        i += call.size();
        size_t p = i;
        while (p < text.size() && (text[p] == ' ' || text[p] == '\t'))
            ++p;
        if (p >= text.size() || text[p] != '(') {
            --i;
            continue;
        }
        if (starts(call, "check_")) { // check_c_source_compiles("int main(void) {}" NAME)
            static const std::set<std::string> after = {"LANGUAGE", "FAIL_REGEX", "SRC_EXT", "BUILTIN_TYPES_ONLY", "OUTPUT_VARIABLE"};
            std::string last;
            bool options = false; // what may follow the name
            size_t k = p + 1;
            for (int depth = 1; k < text.size() && depth > 0; ++k) {
                if (text[k] == '"')
                    while (++k < text.size() && text[k] != '"')
                        k += text[k] == '\\';
                else if (is_word(text[k]))
{
                    const std::string w = word_at(k);
                    k += w.size() - 1;
                    options |= after.count(w) != 0;
                    if (!options)
                        last = w;
                }
                else
                    depth += text[k] == '(' ? 1 : text[k] == ')' ? -1 : 0;
            }
            results_.insert(last);
            i = std::min(k, text.size()) - 1;
            continue;
        }
        size_t close = p + 1; // the end of the call, "(default on)" in a text is not
        for (int depth = 1; close < text.size(); ++close) {
            if (text[close] == '"')
                while (++close < text.size() && text[close] != '"')
                    close += text[close] == '\\';
            else if (text[close] == '#')
                close = std::min(text.find('\n', close), text.size());
            else if ((depth += text[close] == '(' ? 1 : text[close] == ')' ? -1 : 0) == 0)
                break;
        }
        if (close >= text.size()) // no CMake would read that
            close = text.find(')', p);
        std::string body = text.substr(p + 1, close == text.npos ? text.npos : close - p - 1);
        auto ids = identifiers(body);
        if (ids.empty())
            continue;
        for (size_t k = 0; k < body.size();) { // my_definition(FOLDER="${FOLDER}"), whatever the function is called
            if (!is_word(body[k])) {
                ++k;
                continue;
            }
            const size_t b = k;
            while (k < body.size() && is_word(body[k]))
                ++k;
            if (const std::string w = body.substr(b, k - b); k < body.size() && body[k] == '=' && (b == 0 || std::string_view(" \t\n\"").find(body[b - 1]) != std::string_view::npos) && !tested_.count(w))
                values_.emplace(w, where(at));
        }
        if (call == "option" || call == "cmake_dependent_option" || (call == "set" && std::find(ids.begin(), ids.end(), "CACHE") != ids.end() && std::find(ids.begin(), ids.end(), "INTERNAL") == ids.end())) {
            if (tested_.count(ids[0]))
                offered_.emplace(ids[0], where(at)), asked_.insert(ids[0]);
        } else if (call == "target_compile_definitions" || call == "add_compile_definitions") {
            for (auto& w : ids)
                if (tested_.count(w))
                    offered_.emplace(w, where(at));
        }
    }
}

void Project::note_origin(const Scan& s, int branch, const std::string& m, std::string_view define)
{
    std::set<std::string>& by = made_by_[m];
    bool bare = true;
    for (int b = branch; b >= 0; b = s.branches[size_t(b)].parent) {
        const Branch& g = s.branches[size_t(b)];
        if (header_guard(s, g))
            continue;
        bare = false;
        for (const Branch& x : s.branches)
            if (x.chain == g.chain && x.line <= g.line)
                for (auto& w : identifiers(x.cond))
                    by.insert(w);
    }
    if (!bare)
        return;
    const std::vector<std::string> ids = body_names(define);
    if (ids.size() < 2) // a plain value that somebody chose
        by.insert("");
    else
        by.insert(ids.begin() + 1, ids.end());
}

void Project::load(const std::string& root)
{
    std::vector<std::pair<std::string, std::string>> build, templates;
    std::vector<std::string> configure;
    std::error_code ec;
    auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path& p = it->path();
        const std::string name = p.filename().string();
        if (it->is_directory(ec)) {
            if (name[0] == '.' || is_link(p) || fs::exists(p / "CMakeCache.txt", ec) || fs::exists(p / ".rsunbuilt-lock", ec)) // or a copy of ours
                it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec) || it->is_symlink(ec))
            continue;
        const std::string ext = lower(p.extension().string());
        const std::string rel = slashes(p).substr(root.size() + 1);
        const bool source = source_name(ext), builds = build_name(name, ext), tmpl = ext == ".in" || ext == ".cmake" || ext == ".cmakein";
        std::string text;
        // PREDEFINED = NO_PORT DOC_HIDDEN: the second is for Doxygen alone, the first may be a real one
        if (const std::string l = lower(name); (starts(l, "doxy") || ext == ".dox" || ext == ".cfg" || l.ends_with(".cfg.in")) && read_file(p.string(), text))
            for (size_t b = text.find("PREDEFINED"), e = b; b != text.npos && e != text.npos && b < text.size(); b = e + 1) {
                e = text.find('\n', b);
                const std::string line = text.substr(b, e == text.npos ? e : e - b);
                for (auto& w : identifiers(line))
                    if (starts(w, "DOC") || contains(w, "_DOC"))
                        docs_.insert(w);
                if (line.find('\\') == line.npos)
                    break;
            }
        if (name == "configure" && read_file(p.string(), text) && text.find("GNU Autoconf") == text.npos)
            configure.push_back(std::move(text));
        if (!(source || builds || tmpl) || !read_file(p.string(), text))
            continue;
        if (source) {
            Scan s = scan_source(text);
            for (const Branch& b : s.branches)
                for (auto& w : identifiers(b.cond)) {
                    tested_.insert(w);
                    if (called(b.cond, w))
                        called_.insert(w);
                }
            hashes[rel] = source_hash(text);
            sources.emplace(rel, std::move(s));
        }
        if (tmpl)
            templates.emplace_back(rel, text);
        if (builds)
            build.emplace_back(rel, std::move(text));
    }
    if (ec) // half a project would give half an answer
        throw std::runtime_error("cannot read all folders below " + root + ": " + ec.message());

    for (auto& t : configure)
        for (auto& w : identifiers(t))
            if (tested_.count(w))
                scripted_.insert(w);

    // Macros that tested ones are made of: #define X ARCH(x), #define ARCH(x) __has_x(x)
    std::map<std::string, std::vector<std::vector<std::string>>> bodies;
    for (auto& [rel, s] : sources)
        for (auto& l : s.lines)
            if (std::string_view rest; directive(l, &rest) == "define")
                if (std::vector<std::string> ids = body_names(rest); ids.size() > 1)
                    bodies[ids[0]].push_back({ids.begin() + 1, ids.end()});
    std::set<std::string> parts;
    std::vector<std::string> todo(tested_.begin(), tested_.end());
    while (!todo.empty()) {
        const auto x = bodies.find(todo.back());
        todo.pop_back();
        if (x == bodies.end())
            continue;
        for (auto& ids : x->second)
            for (auto& w : ids)
                if (!tested_.count(w) && parts.insert(w).second)
                    todo.push_back(w);
    }

    struct Default {
        const Scan* scan;
        int branch;
        std::string_view define;
        std::vector<std::string> between; // names in the conditions between #ifndef X and its #define X
    };
    std::multimap<std::string, Default> defaults;
    for (auto& [rel, s] : sources) {
        std::vector<int> owner(s.lines.size() + 2, -1);
        for (size_t k = 0; k < s.branches.size(); ++k)
            for (int l = s.branches[k].body; l <= s.branches[k].end; ++l)
                owner[size_t(l)] = int(k);
        std::map<std::string, int> asked; // name to the first line that wants it
        for (const Branch& b : s.branches)
            if (const auto ids = identifiers(b.cond); ids.size() == 1 && !negated(b))
                asked.emplace(ids[0], b.line);
        for (size_t i = 0; i < s.lines.size(); ++i) {
            std::string_view rest;
            std::string_view d = directive(s.lines[i], &rest);
            if (d.empty()) {
                if (std::binary_search(s.conditions.begin(), s.conditions.end(), int(i) + 1))
                    continue; // #if A && \, and B in the next line
                for (auto& w : identifiers(s.lines[i]))
                    if (tested_.count(w))
                        in_code_.insert(w);
                continue;
            }
            if (d == "undef" && rel.ends_with(".inc"))
                if (auto ids = identifiers(rest); !ids.empty())
                    if (auto x = asked.find(ids[0]); x != asked.end() && x->second <= int(i))
                        parts_.insert(ids[0]);
            if (d != "define")
                continue;
            size_t n = 0;
            while (n < rest.size() && is_word(rest[n]))
                ++n;
            std::string m(rest.substr(0, n));
            for (auto& w : identifiers(rest.substr(n))) // a value handed on through another macro
                if (tested_.count(w) && w != m)
                    in_code_.insert(w);
            if (!tested_.count(m)) {
                if (parts.count(m))
                    note_origin(s, owner[i + 1], m, rest);
                continue;
            }
            bool guarded = false, computed = false;
            std::vector<std::string> between;
            for (int b = owner[i + 1]; b >= 0 && !guarded; b = s.branches[size_t(b)].parent) {
                const Branch& g = s.branches[size_t(b)];
                auto ids = identifiers(g.cond);
                guarded = negated(g) && std::find(ids.begin(), ids.end(), m) != ids.end();
                if (guarded) { // #if defined(_WIN32) && !defined(X)
                    const Ways ways = solve_unclear(g, true);
                    computed |= ids.size() > 1 && !ways.empty() && std::all_of(ways.begin(), ways.end(), [&](auto& way) {
                        return std::any_of(way.begin(), way.end(), [&](const Need& n) { return n.name != m && platform_name(n.name); });
                    });
                    break;
                }
                // the default itself is picked by the platform
                for (const Branch& x : s.branches)
                    if (x.chain == g.chain && x.line <= g.line)
                        for (auto& w : identifiers(x.cond))
                            computed |= platform_name(w) || probe_name(w), between.push_back(w);
            }
            // an include guard: #ifndef X, #define X and then the whole header
            const int in = owner[i + 1];
            const bool guards = in >= 0 && rest.substr(n).empty() && negated(s.branches[size_t(in)]) && identifiers(s.branches[size_t(in)].cond) == std::vector<std::string>{m}
                && !s.branches[size_t(in)].own.empty() && s.branches[size_t(in)].own[0] == int(i) + 1
                && (guard_name(m) || s.branches[size_t(in)].end - s.branches[size_t(in)].line > 20);
            // a function-like macro is not a switch
            if (guarded && !computed && !guards && !(n < rest.size() && rest[n] == '(')) {
                defaults_.emplace(m, rel + ":" + std::to_string(i + 1));
                defaults.emplace(m, Default{&s, in, rest, between});
            } else {
                fixed_.insert(m);
                note_origin(s, in, m, rest);
            }
        }
    }
    find_parts();
    // #ifndef USE_WIDE, #ifdef CPU_WIDE, #define USE_WIDE, and __AVX__ decides about CPU_WIDE
    for (auto& [m, d] : defaults)
        if (std::any_of(d.between.begin(), d.between.end(), [&, &m = m](auto& w) { return w != m && platform_made(w, 0); })) {
            defaults_.erase(m);
            fixed_.insert(m);
            note_origin(*d.scan, d.branch, m, d.define);
        }
    for (auto& [rel, text] : templates) {
        Scan s = scan_source(text);
        for (auto& l : s.lines) {
            std::string_view rest;
            std::string_view d = directive(l, &rest);
            if (d == "cmakedefine" || d == "cmakedefine01" || d == "undef" || d == "mesondefine")
                if (auto ids = identifiers(rest); !ids.empty())
                    configured_.insert(ids[0]);
        }
    }
    for (auto& [rel, text] : build)
        read_build_file(rel, text);
}

// #define FOR_cat, #include "flags.h", and so on in each source file. The header
// has a part for every one of them. Parts that no file asks for are left over,
// often from a script that writes the header. Nobody switches them on.
void Project::find_parts()
{
    std::set<std::string> chosen; // by a source file, for the headers below
    for (auto& [rel, s] : sources) {
        if (const std::string ext = lower(fs::path(rel).extension().string()); starts(ext, ".h") || ext == ".inc" || ext == ".inl")
            continue;
        std::set<int> inner;
        for (const Branch& b : s.branches)
            for (int l = b.body; l <= b.end; ++l)
                inner.insert(l);
        for (size_t i = 0; i < s.lines.size(); ++i)
            if (std::string_view rest; directive(s.lines[i], &rest) == "define" && !inner.count(int(i) + 1))
                if (const auto ids = identifiers(rest); ids.size() == 1 && tested_.count(ids[0]))
                    chosen.insert(ids[0]);
    }
    if (chosen.size() < 10)
        return;
    for (auto& [rel, s] : sources) {
        std::map<std::string, std::set<std::string>> with, without; // by the first word of the name
        for (const Branch& b : s.branches)
            if (const auto ids = identifiers(b.cond); ids.size() == 1 && b.parent < 0 && !negated(b))
                if (const size_t u = ids[0].find('_'); u != std::string::npos && u > 0)
                    (chosen.count(ids[0]) ? with : without)[ids[0].substr(0, u)].insert(ids[0]);
        for (auto& [word, names] : without)
            if (const size_t n = with[word].size(); n >= 10 && n > 2 * names.size())
                parts_.insert(names.begin(), names.end());
    }
}

bool Project::platform_made(const std::string& m, int depth) const
{
    if (platform_name(m))
        return true;
    const auto by = made_by_.find(m);
    return depth < 6 && !defaults_.count(m) && by != made_by_.end() && !by->second.empty()
        && std::all_of(by->second.begin(), by->second.end(), [&](auto& w) { return w == m || (!w.empty() && platform_made(w, depth + 1)); });
}

bool Project::set_for_platform(const std::string& m) const
{
    const auto by = made_by_.find(m);
    return fixed_.count(m) && by != made_by_.end() && std::any_of(by->second.begin(), by->second.end(), [&](auto& w) { return platform_made(w, 0); });
}

std::string Project::value_from(const std::string& m) const
{
    const auto it = values_.find(m);
    return it == values_.end() ? std::string() : it->second;
}

std::string Project::declared(const std::string& m) const
{
    if (auto it = offered_.find(m); it != offered_.end())
        return it->second;
    if (auto it = defaults_.find(m); it != defaults_.end())
        return it->second;
    return {};
}

// IS_ENABLED in #if IS_ENABLED(MY_TRACE), where MY_TRACE has a default
bool Project::wraps_option(const std::string& cond, const std::string& name) const
{
    if (!called_.count(name))
        return false;
    for (size_t at = cond.find(name); at != cond.npos; at = cond.find(name, at + name.size())) {
        const size_t b = cond.find_first_not_of(' ', at + name.size());
        if (b == cond.npos || cond[b] != '(' || (at > 0 && is_word(cond[at - 1])))
            continue;
        const auto ids = identifiers(std::string_view(cond).substr(b, cond.find(')', b) - b));
        if (ids.size() == 1 && !declared(ids[0]).empty())
            return true;
    }
    return false;
}

bool Project::names_platforms(const std::string& prefix) const
{
    for (auto x = tested_.lower_bound(prefix); x != tested_.end() && x->rfind(prefix, 0) == 0; ++x)
        if (platform_name(*x))
            return true;
    return false;
}

Kind Project::macro_kind(const std::string& m, const std::map<std::string, int>& origins, bool compared) const
{
    auto o = origins.find(m);
    const int from = o == origins.end() ? 0 : o->second;
    if (contains(lower(m), "doxygen") || (docs_.count(m) && !from))
        return Kind::Docs;
    if (means_never(m) && !from && !offered_.count(m) && !defaults_.count(m) && !fixed_.count(m))
        return Kind::Constant;
    if (platform_name(m) || (from & FromCompiler))
        return Kind::Platform;
    if (from & FromOutside)
        return Kind::External;
    if (asked_.count(m))
        return Kind::Option;
    // FOO_TAKES_2ARGS is often handed on as PROJECT_FOO_TAKES_2ARGS
    if (results_.count(m) || (offered_.count(m) && results_.count(m.substr(m.find('_') + 1))))
        return Kind::Probe;
    if (called_.count(m)) // it takes arguments, that is no switch
        return Kind::Derived;
    if (offered_.count(m) && !probe_name(m))
        return Kind::Option;
    if (probe_name(m) || configured_.count(m))
        return Kind::Probe;
    // MY_IS_32BITS: 1 for some processors, or else 0
    if (auto by = made_by_.find(m); contains(m, "_IS_") && fixed_.count(m) && by != made_by_.end() && !by->second.empty()
        && std::all_of(by->second.begin(), by->second.end(), [&](auto& w) { return w == m || platform_name(w); }))
        return Kind::Derived;
    // a guarded default means "override me", even if one config header does
    if (defaults_.count(m))
        return Kind::Option;
    if (fixed_.count(m) || parts_.count(m))
        return Kind::Derived;
    // Nobody in the project defines it. Its value is used, so it is a constant
    // or a hook from somewhere else. A name that is only tested is a switch.
    if (compared || in_code_.count(m) || guard_name(m) || version_name(m))
        return Kind::External;
    // OPENSSL_VERSION_NUMBER came from a system header, so OPENSSL_NO_RSA would too
    if (const std::string p = library_prefix(m); !p.empty())
        for (auto x = origins.lower_bound(p); x != origins.end() && starts(x->first, p.c_str()); ++x)
            if ((x->second & FromOutside) && !fixed_.count(x->first) && !defaults_.count(x->first))
                return Kind::External;
    return Kind::Option;
}

bool Project::numbered(const std::string& m) const
{
    const auto by = made_by_.find(m);
    if (!fixed_.count(m) || by == made_by_.end())
        return false;
    if (std::any_of(by->second.begin(), by->second.end(), platform_name))
        return true;
    for (size_t u = m.rfind('_'); u != m.npos && u > 0; u = m.rfind('_', u - 1))
        if (by->second.count("") && tested_.count(m.substr(0, u)))
            return true;
    return false;
}

bool Project::fixed(const std::string& m, const std::map<std::string, int>& origins, int depth) const
{
    const Kind k = macro_kind(m, origins, false);
    if (k == Kind::Platform)
        return true;
    if (k == Kind::External)
        return origins.count(m) != 0;
    auto by = made_by_.find(m);
    return (k == Kind::Derived || !tested_.count(m)) && depth < 6 && by != made_by_.end()
        && std::all_of(by->second.begin(), by->second.end(), [&](auto& w) { return w == m || (!w.empty() && fixed(w, origins, depth + 1)); });
}

bool header_guard(const Scan& s, const Branch& b)
{
    if (!negated(b) || b.own.empty())
        return false;
    std::string_view rest;
    if (directive(s.lines[size_t(b.own[0]) - 1], &rest) != "define")
        return false;
    auto tested = identifiers(b.cond), defined = identifiers(rest);
    return tested.size() == 1 && defined.size() == 1 && tested[0] == defined[0];
}

// #ifndef X, #define X my_x, and then my_x itself: nobody switches X off
static bool supplies(const Scan& s, const Branch& b)
{
    if (!negated(b) || b.own.empty())
        return false;
    std::string_view rest;
    if (directive(s.lines[size_t(b.own[0]) - 1], &rest) != "define")
        return false;
    const auto tested = identifiers(b.cond), defined = identifiers(rest);
    return tested.size() == 1 && defined.size() > 1 && tested[0] == defined[0];
}

// A file that holds nothing but #undef X, #ifdef X and code that is there to be
// read. Nobody switches X on.
static bool only_to_read(const Scan& s, const Branch& b)
{
    if (b.kind != "ifdef" || b.parent >= 0)
        return false;
    bool undefined = false;
    for (int n = 1; size_t(n) <= s.lines.size(); ++n) {
        const std::string& l = s.lines[size_t(n) - 1];
        if (n == b.line)
            n = b.end + 1; // to the #endif
        else if (std::string_view rest; directive(l, &rest) == "undef" && n < b.line && identifiers(rest) == identifiers(b.cond))
            undefined = true;
        else if (l.find_first_not_of(" \t\r") != l.npos)
            return false;
    }
    return undefined;
}

// #if defined(_WIN32) || defined(USE_X): one side is out of reach, the other is
// an option. #if defined(__linux__) && defined(USE_X): the platform is there,
// only the option is missing. A way counts if it asks for options and for
// nothing else that is not so already in some job.
Project::Verdict Project::another_way(const Branch& b, const std::vector<const Branch*>& tests, Verdict otherwise, const std::map<std::string, int>& origins,
                                      const std::set<std::string>& on, const std::set<std::string>& off) const
{
    Ways ways = {{}};
    for (const Branch* t : tests)
        ways = both(ways, solve_unclear(*t, b.kind != "else"));
    if (ways.size() >= most_ways)
        return otherwise;
    // Records do not hold values, so MY_ON_LINUX can be a macro with a 0 in it.
    auto is_so = [&](const Need& n) {
        const auto o = origins.find(n.name);
        switch (n.op) {
        case Need::Defined: return o != origins.end();
        case Need::Undefined: return o == origins.end();
        case Need::True: return o != origins.end() && ((o->second & ~FromProject) || on.count(n.name));
        case Need::False: return o == origins.end() || off.count(n.name) != 0;
        case Need::Unclear: return (n.value ? on : off).count(n.name) != 0; // AT_LEAST(9), another branch says so
        default: return false;
        }
    };
    std::set<std::string> missing[2]; // to switch on, to switch off
    bool built = false;
    for (auto& way : ways) {
        std::set<std::string> want[2], positive;
        bool possible = true, pure = true, mine = false;
        for (const Need& n : way) {
            const bool less = n.op == Need::Undefined || n.op == Need::False;
            if (n.op == Need::Unclear) { // defined(AT_LEAST) && AT_LEAST(9) is believed, somebody did think of it
                possible &= is_so(n) || (!(n.value ? off : on).count(n.name) && std::any_of(way.begin(), way.end(), [&](const Need& d) { return d.op == Need::Defined && is_so(d) && starts(n.name, (d.name + " (").c_str()); }));
                pure = false;
                continue;
            }
            if (macro_kind(n.name, origins, n.op >= Need::Eq) != Kind::Option) {
                possible &= is_so(n);
                pure = false;
                continue;
            }
            mine = true;
            if (!less) {
                positive.insert(n.name);
                if (!on.count(n.name))
                    want[0].insert(n.name);
            } else if (origins.count(n.name) && !off.count(n.name)) {
                want[1].insert(n.name);
                possible &= !declared(n.name).empty() && !b.defines_only;
            }
        }
        if (!possible || !mine || (!pure && !want[1].empty())) // HAS_X off is no choice where a check found X
            continue;
        if (want[0].empty() && want[1].empty()) {
            built |= positive.size() < 2;
            want[0] = positive; // each of them is built, but not together
        }
        for (int k : {0, 1})
            if (want[1 - k].empty())
                missing[k].insert(want[k].begin(), want[k].end());
    }
    Verdict v{built ? Kind::BuiltElsewhere : Kind::Option, {}, missing[0].empty()};
    for (auto& n : missing[v.off])
        v.option += (v.option.empty() ? "" : " + ") + n;
    return built || !v.option.empty() ? v : otherwise;
}

Project::Verdict Project::judge(const Scan& s, size_t index, const std::map<std::string, int>& origins,
                                const std::set<std::string>& on, const std::set<std::string>& off) const
{
    // The enclosing #if was not entered either, or it would have been seen
    // through another inner branch. If its option is off, that is the reason.
    std::vector<size_t> around = {index};
    for (;;) {
        const Branch& b = s.branches[around.back()];
        if (b.parent < 0 || b.entered || !s.branches[size_t(b.parent)].own.empty() || s.branches[size_t(b.parent)].entered)
            break;
        around.push_back(size_t(b.parent));
    }
    Verdict v{};
    do { // from the outside in
        v = judge_alone(s, around.back(), origins, on, off);
        around.pop_back();
    } while (!around.empty() && (v.kind == Kind::BuiltElsewhere || v.kind == Kind::Derived));
    return v;
}

Project::Verdict Project::judge_alone(const Scan& s, size_t index, const std::map<std::string, int>& origins,
                                      const std::set<std::string>& on, const std::set<std::string>& off) const
{
    const Branch& b = s.branches[index];
    if (header_guard(s, b))
        return {Kind::Derived, {}, false};
    if (supplies(s, b))
        return {Kind::Fallback, {}, false};
    if (only_to_read(s, b))
        return {Kind::Constant, {}, false};

    std::vector<const Branch*> tests; // the conditions that decide this arm
    if (b.kind == "else") {
        for (const Branch& x : s.branches)
            if (x.chain == b.chain && x.line < b.line)
                tests.push_back(&x);
    } else {
        tests.push_back(&b);
    }

    Verdict v{Kind::Option, {}, negated(b)};
    if (b.kind == "else") // the #else of #ifndef X is the arm with X on
        v.off = !std::all_of(tests.begin(), tests.end(), [](const Branch* t) { return negated(*t); });
    std::vector<std::string> names;
    int worst = -1;
    // the first reason in this order wins
    static const Kind order[] = {Kind::Constant, Kind::Docs, Kind::Platform, Kind::Probe, Kind::External, Kind::Derived, Kind::Option};
    for (const Branch* t : tests) {
        if (t->cond.find_first_of("01") != t->cond.npos && (solve_unclear(*t, true).empty() || solve_unclear(*t, false).empty()))
            continue; // #if !1 && !defined(X): X does not matter
        for (auto& w : identifiers(t->cond)) {
            if (wraps_option(t->cond, w))
                continue;
            Kind k = macro_kind(w, origins, compares(t->cond));
            int rank = int(std::find(std::begin(order), std::end(order), k) - std::begin(order));
            if (worst < 0 || rank < worst)
                worst = rank;
            if (std::find(names.begin(), names.end(), w) == names.end())
                names.push_back(w);
        }
    }
    if (names.empty()) {
        v.kind = Kind::Constant;
        return v;
    }
    v.kind = order[worst];
    if (v.kind != Kind::Option)
        return v.kind == Kind::Constant || v.kind == Kind::Docs ? v : another_way(b, tests, v, origins, on, off);
    if (v.off && b.defines_only) {
        v.kind = Kind::Fallback;
        return v;
    }

    if (v.off) {
        // "never off" only means something for an option the project offers
        for (auto& n : names)
            if (declared(n).empty()) {
                v.kind = Kind::Derived;
                return v;
            }
        // #ifndef X, code, #define X: for the case that no line above did it
        if (names.size() == 1 && fixed_.count(names[0]) && !offered_.count(names[0]))
            for (int l = b.body; l <= b.end; ++l)
                if (std::string_view rest; directive(s.lines[size_t(l) - 1], &rest) == "define")
                    if (const auto ids = identifiers(rest); !ids.empty() && ids[0] == names[0]) {
                        v.kind = Kind::Derived;
                        return v;
                    }
        if (names.size() == 1 && off.count(names[0]))
            v.kind = Kind::BuiltElsewhere;
    } else {
        // blame only the options that no job switched on
        std::vector<std::string> missing;
        for (auto& n : names)
            if (!on.count(n))
                missing.push_back(n);
        if (!missing.empty() && b.cond.find("||") == b.cond.npos)
            names = missing;
        else if (missing.empty() && names.size() == 1)
            v.kind = Kind::BuiltElsewhere;
    }
    std::sort(names.begin(), names.end());
    for (auto& n : names)
        v.option += (v.option.empty() ? "" : " + ") + n;
    return v;
}

void learn_states(const Scan& s, std::set<std::string>& on, std::set<std::string>& off)
{
    for (const Branch& b : s.branches) {
        if (!b.entered)
            continue;
        // AT_LEAST(9): no value is known, but what this arm needs is so
        for (const Branch& x : s.branches) {
            if (x.chain != b.chain || x.line > b.line || x.kind == "else" || x.cond.find('(') == x.cond.npos)
                continue;
            const Ways ways = solve_unclear(x, x.line == b.line);
            if (ways.empty() || ways.size() >= most_ways)
                continue;
            for (const Need& n : ways[0])
                if (n.op == Need::Unclear && std::all_of(ways.begin(), ways.end(), [&](auto& way) { return std::find(way.begin(), way.end(), n) != way.end(); }))
                    (n.value ? on : off).insert(n.name);
        }
        if (b.kind == "else") {
            const Branch* only = nullptr;
            int arms = 0;
            for (const Branch& x : s.branches)
                if (x.chain == b.chain && x.line < b.line)
                    only = &x, ++arms;
            auto ids = arms == 1 && plain(only->cond) ? identifiers(only->cond) : std::vector<std::string>();
            if (ids.size() == 1)
                (only->kind == "ifndef" ? on : off).insert(ids[0]);
        } else if (plain(b.cond)) {
            auto ids = identifiers(b.cond);
            if (!negated(b))
                on.insert(ids.begin(), ids.end());
            else if (ids.size() == 1 && !b.defines_only)
                off.insert(ids[0]);
        }
    }
}
