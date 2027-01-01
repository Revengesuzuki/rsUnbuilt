// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "classify.hpp"
#include "compdb.hpp"
#include "condition.hpp"
#include "json.hpp"
#include "mirror.hpp"
#include "names.hpp"
#include "preprocess.hpp"
#include "process.hpp"
#include "record.hpp"
#include "sandbox.hpp"
#include "scan.hpp"
#include "try.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#ifndef _WIN32
#include <unistd.h>
#endif

// what compiles the projects in here, on macOS Clang is called gcc
#ifdef __clang__
static const bool with_clang = true;
#else
static const bool with_clang = std::string(CXX).find("clang") != std::string::npos;
#endif

// The tests are written for Linux, where _WIN32 is the other platform, and for compilers that
// define __GNUC__. Clang for Windows does not.
static std::string for_here(std::string text)
{
#ifdef _WIN32
    std::vector<std::pair<std::string, std::string>> words = {{"_WIN32", "@"}, {"__linux__", "_WIN32"}, {"@", "__linux__"}};
    if (with_clang)
        words.insert(words.end(), {{"__GNUC__", "__clang__"}, {"_MSC_VER", "__SUNPRO_CC"}});
    for (auto& [from, to] : words)
        for (size_t p = 0; (p = text.find(from, p)) != text.npos; p += to.size())
            text.replace(p, from.size(), to);
#endif
    return text;
}

static void record_one(const Sandbox& b)
{
    const auto o = b.run({"record", "-p", "one", "--job", "one"});
    CHECK(o.code == 0);
    if (o.code)
        std::cerr << o.text;
}

static void test_json()
{
    Json j = Json::parse(R"({"a": [1, -2.5, true, null], "b": "x\"\\\u00e7\ud83d\ude00"})");
    CHECK(j["a"].items.size() == 4);
    CHECK(j["a"].items[1].number == -2.5);
    CHECK(j["b"].str == "x\"\\\xc3\xa7\xf0\x9f\x98\x80");
    CHECK(Json::parse(json_quote("a\"\\\n\x01")).str == "a\"\\\n\x01");
    for (const char* bad : {"", "{", "[1,]", "{\"a\" 1}", "\"abc", "[1] x", "nul"}) {
        bool threw = false;
        try {
            Json::parse(bad);
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
    }
}

static void test_split()
{
    auto a = split_command(R"(g++ -DA=\"x\ y\" '-DB=1 2' "-DC=\"q\"" "" -c a.c)");
    CHECK(a.size() == 7);
    CHECK(a[1] == "-DA=\"x y\"");
    CHECK(a[2] == "-DB=1 2");
    CHECK(a[3] == "-DC=\"q\"");
    CHECK(a[4].empty());
}

static void test_scan()
{
    // the first line behind the mark of UTF-8, and a file in UTF-16
    CHECK(scan_source("\xEF\xBB\xBF#ifdef A\nint a;\n#endif\n").branches.size() == 1);
    Sandbox u;
    std::string wide = "\xFF\xFE", text;
    for (char c : std::string("#ifdef A\r\nint a;\r\n#endif\r\n"))
        (wide += c) += '\0';
    u.write("wide.h", wide + std::string("\x3D\xD8\x00\xDE\xE7\x00", 6));
    CHECK(read_file(slashes(u.dir / "wide.h"), text) && text == "\xEF\xBB\xBF#ifdef A\r\nint a;\r\n#endif\r\n\xF0\x9F\x98\x80\xC3\xA7");
    Scan s = scan_source("#if A \\\n && B // note\n"
                         "int a;\n"
                         "#  ifdef C /* x\n y */\n"
                         "#error no\n"
                         "#  endif\n"
                         "#elif D\n"
                         "/* only\n"
                         "a comment #if 0 */\n"
                         "#else\n"
                         "const char* t = \"#endif\"; char q = '\"';\n"
                         "auto r = R\"x(\n#endif\n)x\";\n"
                         "#define E 1\n"
                         "#endif\n");
    CHECK(s.branches.size() == 4);
    CHECK(s.branches[0].cond == "A && B");
    CHECK(s.branches[0].line == 1 && s.branches[0].body == 3 && s.branches[0].end == 7);
    CHECK(s.branches[0].own == std::vector<int>{3});
    CHECK(s.branches[1].parent == 0 && s.branches[1].own.empty()); // #error proves nothing
    CHECK(s.branches[2].kind == "elif" && s.branches[2].own.empty());
    CHECK(s.branches[3].kind == "else" && s.branches[3].chain == 1);
    CHECK(s.branches[3].own.size() == 5);
    CHECK(!s.branches[3].defines_only);

    std::vector<bool> seen(20);
    seen[3] = true;
    mark_entered(s, seen);
    CHECK(s.branches[0].entered && !s.branches[3].entered);

    CHECK(source_hash("a\r\nb") == source_hash("a\nb"));
    CHECK(source_hash("a") != source_hash("b"));
    CHECK(identifiers("defined(A) && 0x20L < B_2 && A") == (std::vector<std::string>{"A", "B_2"}));
    CHECK(scan_source("#line 5 \"x.y\"\n").line_directive == 1);
    CHECK(scan_source("#endif\n#else\n#if A\n").branches.size() == 1); // broken input does not crash
}

// One command for a.c in the folder build, as it is given.
static void one_command(const Sandbox& b, const std::vector<std::string>& args)
{
    std::string j = "[{\"directory\": " + json_quote(slashes(b.dir / "build")) + ", \"file\": \"../a.c\", \"arguments\": [";
    for (size_t i = 0; i < args.size(); ++i)
        j += (i ? "," : "") + json_quote(args[i]);
    b.write("build/compile_commands.json", j + "]}]");
}

static void script(const Sandbox& b, const std::string& name, const std::string& text)
{
    b.write(name, "#!/bin/sh\n" + text);
    fs::permissions(b.dir / name, fs::perms::owner_all);
}

static void test_commands()
{
    Sandbox b;
    b.write("flags.rsp", "-DFROM_FILE -o keep.o");
    b.write("db/compile_commands.json",
            "[{\"directory\": \"..\", \"file\": \"a.c\", \"arguments\": [\"gcc\", \"@flags.rsp\", \"-MD\", \"-MF\", \"a.d\", \"-Wp,-MD,x.d\", \"-Wp,-DP\", \"-c\", \"a.c\"]},"
            " {\"directory\": \"..\", \"file\": \"b.c\", \"command\": \"C:/x/CL.exe /c b.c\"},"
            " {\"directory\": \"..\", \"file\": \"c.rc\", \"command\": \"windres c.rc\"}]");
    auto c = load_commands(slashes(b.dir / "db") + "/compile_commands.json");
    CHECK(c.size() == 3);
    CHECK(c[0].args == (std::vector<std::string>{"gcc", "-DFROM_FILE", "-Wp,-DP", "a.c"}));
    CHECK(c[1].style == Style::Cl && c[1].args == (std::vector<std::string>{"C:/x/CL.exe", "b.c"}));
    CHECK(c[2].skip);

    // what CMake writes for C++ modules, and options that would leave files behind
    b.write("there.modmap", "-x c++-module\n");
    b.write("mod/compile_commands.json",
            "[{\"directory\": \"..\", \"file\": \"a.cpp\", \"command\": \"g++ -fmodules-ts -fmodule-mapper=a.o.modmap -MD -fdeps-format=p1689r5 -x c++ -c a.cpp\"},"
            " {\"directory\": \"..\", \"file\": \"b.cpp\", \"command\": \"g++ -fmodule-mapper=there.modmap @there.modmap @b.o.modmap -c -- b.cpp\"},"
            " {\"directory\": \"..\", \"file\": \"c.c\", \"command\": \"gcc --coverage -ftime-trace=x -fstack-usage -fdump-tree-all -fdiagnostics-format=json -aux-info c.txt -c c.c\"},"
            " {\"directory\": \"..\", \"file\": \"d.F95\", \"command\": \"gfortran -c d.F95\"},"
            " {\"directory\": \"..\", \"file\": \"e.c\", \"command\": \"/usr/bin/cmake -E env X=1 gcc -c e.c\"},"
            " {\"directory\": \"..\", \"file\": \"f.c\", \"command\": \"gcc -O2 -da -dynamic -dumpbase f -fopt-info-all=x -aux-info=y -emit-interface-stubs -index-store-path z"
            " -Xclang -fixit -Xclang -Wno-all -Xclang -serialize-diagnostic-file -Xclang s -Xclang -S -Xclang -disable-free -c f.c\"},"
            " {\"directory\": \"..\", \"file\": \"g.c\", \"command\": \"clang-cl /c /clang:-MF /clang:x.d /clang:-emit-interface-stubs /clang:-O3 -Xclang -fixit -Xclang -Wno-all -Xclang -disable-free g.c\"}]");
    c = load_commands(slashes(b.dir / "mod") + "/compile_commands.json");
    CHECK(c.size() == 7);
    CHECK(c[6].args == (std::vector<std::string>{"clang-cl", "-clang:-O3", "-Xclang", "-disable-free", "g.c"}));
    CHECK(c[5].args == (std::vector<std::string>{"gcc", "-O2", "-dumpbase", "f", "-Xclang", "-disable-free", "f.c"}));
    CHECK(c[4].args == (std::vector<std::string>{"/usr/bin/cmake", "-E", "env", "X=1", "gcc", "e.c"}));
    CHECK(c[0].args == (std::vector<std::string>{"g++", "-fmodules-ts", "-x", "c++", "a.cpp"}));
    CHECK(c[1].args == (std::vector<std::string>{"g++", "-fmodule-mapper=there.modmap", "-x", "c++-module", "b.cpp"}));
    CHECK(c[2].args == (std::vector<std::string>{"gcc", "c.c"}));
    CHECK(c[3].skip);

    // Apple builds for two processors in one command
    b.write("fat/compile_commands.json",
            "[{\"directory\": \"..\", \"file\": \"a.c\", \"command\": \"clang -arch x86_64 -DP -arch arm64 -c a.c\"},"
            " {\"directory\": \"..\", \"file\": \"b.c\", \"command\": \"clang -arch arm64 -arch arm64 -c b.c\"}]");
    c = load_commands(slashes(b.dir / "fat") + "/compile_commands.json");
    CHECK(c.size() == 3);
    CHECK(c[0].args == (std::vector<std::string>{"clang", "-arch", "x86_64", "-DP", "a.c"}));
    CHECK(c[1].args == (std::vector<std::string>{"clang", "-arch", "arm64", "-DP", "a.c"}));
#ifdef __APPLE__
    b.write("two.cpp", "#ifdef __x86_64__\nint intel;\n#endif\n#ifdef __arm64__\nint arm;\n#endif\n"
                       "#ifdef EXTRA\nint extra = missing;\n#endif\n");
    b.database("two", {"two.cpp"}, "-arch x86_64 -arch arm64");
    CHECK(b.run({"record", "-p", "two", "--job", "two"}).code == 0);
    auto o = b.run({"report", "two.rsu.json", "--all"});
    CHECK(o.code == 1 && o.has("EXTRA") && !o.has("__x86_64__") && !o.has("__arm64__"));
    CHECK(b.run({"try", "two.rsu.json", "-p", "two"}).code == 1);
#endif
}

// The header is read again for each file. The precompiled one hides its
// branches, and it is not there before a build.
static void test_precompiled()
{
    Sandbox b;
    b.write("pch/all.h", "#pragma once\n#include \"../more.h\"\n#ifdef __cplusplus\n#define ALL 1\n#endif\n");
    b.write("more.h", "#ifdef IN_HEADER\nint h;\n#endif\n");
    b.write("a.cpp", "#ifndef ALL\n#error no header\n#endif\n#ifdef TRACE\nint t = \"x\";\n#endif\nint a;\n");
    auto entry = [&](const std::string& file, const std::string& flags) {
        return "{\"directory\": \"..\", \"file\": " + json_quote(file) + ", \"command\": " + json_quote(CXX " " + flags + " -c " + file) + "}";
    };
#ifdef __clang__
    const std::vector<std::string> make = {"-x c++-header -o p/all.h.pch", "-Xclang -emit-pch -x c++-header -o p/all.h.pch"}; // Meson, CMake
    const std::string use = "-include-pch p/all.h.pch";
#else
    const std::vector<std::string> make = {"-x c++-header -o p/all.h.gch"};
    const std::string use = "-Ip -fpch-preprocess -include all.h";
#endif
    for (auto& flags : make) {
        b.write("db/compile_commands.json", "[" + entry("pch/all.h", flags) + "," + entry("a.cpp", use) + "]");
        CHECK(b.run({"record", "-p", "db", "--job", "one"}).code == 0);
        auto o = b.run({"report", "one.rsu.json"});
        CHECK(o.code == 1 && o.has("IN_HEADER  1 branch") && o.has("2 options never built"));
        o = b.run({"try", "one.rsu.json", "-p", "db"});
        CHECK(o.code == 1 && o.has("a.cpp:5: ") && o.has("IN_HEADER  (-DIN_HEADER, entered 1 of 1)"));
        CHECK(!fs::exists(b.dir / "p"));
    }
    // CMake has a header of its own that includes the others, next to an empty source file
    b.write("db/pch.hxx", "#include \"" + slashes(b.dir / "pch/all.h") + "\"\n");
    b.write("db/pch.hxx.cxx", "/* made by CMake */\n");
    const std::string pch = "-include " + slashes(b.dir / "db/pch.hxx");
#ifdef __clang__
    const std::string flags = "-Xclang -emit-pch -Xclang -include -Xclang db/pch.hxx -x c++-header -o db/pch.hxx.pch";
#else
    const std::string flags = "-x c++-header -include db/pch.hxx -o db/pch.hxx.gch";
#endif
    b.write("db/compile_commands.json", "[" + entry("db/pch.hxx.cxx", flags) + "," + entry("a.cpp", pch) + "]");
    CHECK(b.run({"record", "-p", "db", "--job", "one"}).code == 0);
    CHECK(b.run({"try", "one.rsu.json", "-p", "db"}).has("IN_HEADER  (-DIN_HEADER, entered 1 of 1)"));
}

static void test_rule()
{
    Sandbox b;
    b.write("CMakeLists.txt", "option(WITH_X \"x\" OFF)\n# option(OLD \"x\" OFF)\nadd_definitions(-DUSE_Y)\n"
                              "check_c_source_compiles(\"int main(void) { return f(\\\"x\\\"); }\" F_TAKES_TEXT)\nadd_definitions(-DMY_F_TAKES_TEXT)\n");
    b.write("a.c",
            "#ifndef LEVEL\n#define LEVEL 0\n#endif\n"
            "#ifndef WIDE\n# ifdef __x86_64__\n#  define WIDE 1\n# else\n#  define WIDE 0\n# endif\n#endif\n"
            "#define FIXED 0\n"
            "#if LEVEL\nint a1;\n#endif\n"            // 12
            "#ifdef SWITCH\nint a2;\n#endif\n"        // 15
            "#ifdef O_THING\nint a3 = O_THING;\n#endif\n" // 18, used as a value
            "#if LIB_VERSION >= 3\nint a4;\n#endif\n" // 21, compared
            "#ifdef HAVE_FOO\nint a5;\n#endif\n"      // 24
            "#ifdef _WIN32\nint a6;\n#endif\n"        // 27
            "#if FIXED\nint a7;\n#endif\n"            // 30
            "#if !WIDE\nint a8;\n#endif\n"            // 33
            "#ifdef WITH_X\nint a9;\n#endif\n"        // 36
            "#ifndef USE_Y\nint b1;\n#endif\n"        // 39
            "#if 0\nint b2;\n#endif\n"                // 42
            "#ifdef __sun\n#ifdef INNER\nint b3;\n#endif\n#endif\n" // 45, 46
            "#ifdef IN_DOXYGEN\nint b4;\n#endif\n"   // 50
            "#ifdef GET_NAMES\nint b5;\n#endif\n#ifdef LOUD\nint b6;\n#endif\n#undef LOUD\n" // 53, 56
            "#ifdef notdef\nint b7;\n#endif\n" // 60
            "#ifdef MY_F_TAKES_TEXT\nint b8;\n#endif\n" // 63
            "#ifdef GL_VERSION_3_2\nint b9;\n#endif\n" // 66
            "#ifdef __mips__\n#define CPU_IS_BIG 1\n#endif\n#ifndef CPU_IS_BIG\n#define CPU_IS_BIG 0\n#endif\n"
            "#if CPU_IS_BIG\nint c1;\n#endif\n" // 75
            "#ifdef TOOLKIT_VERSION\nint c2;\n#endif\n" // 78
            "#ifdef ENABLE_CARD_DOS\nint c3;\n#endif\n#ifdef ENABLE_VFS_3DS\nint c4;\n#endif\n#ifdef NRF52_SERIES\nint c5;\n#endif\n" // 81, 84, 87
            "#ifdef __AVX__\n#define CPU_WIDE\n#endif\n#ifndef USE_WIDE\n#ifdef CPU_WIDE\n#define USE_WIDE\n#endif\n#endif\n"
            "#ifdef USE_WIDE\nint c6;\n#endif\n" // 98
            "#ifdef APPLE_IOS\nint c7;\n#endif\n#ifdef LIB_MIPS_OPT\nint c8;\n#endif\n#ifdef CORTEXA15\nint c9;\n#endif\n#ifdef LIB_OS_WIN\nint d1;\n#endif\n#ifdef LIB_BIG_ENDIAN\nint d2;\n#endif\n" // 101, 104, 107, 110, 113
            "#if !1 && !defined SMALL\n#define SMALL int\n#else\n#ifndef EOF\nint d3;\n#endif\n#endif\n" // 119
            "#ifdef hpux11\nint d4;\n#endif\n#ifdef SYS_WINNT\nint d5;\n#endif\n#ifdef SCAN_DO_NOT_COMPILE\nint d6;\n#endif\n" // 123, 126, 129
            "#if defined _WIN32 && !defined USE_PAGES\n#define USE_PAGES 1\n#endif\n#if USE_PAGES\nint d7;\n#endif\n" // 135
            "#if !defined QUEUE || defined __DOXYGEN__\n#define QUEUE 0\n#endif\n#if QUEUE\nint d8;\n#endif\n" // 141
            "#ifdef apollo\nint d9;\n#endif\n#ifdef R_SWIG\nint e1;\n#endif\n#ifdef LIB__UNIX__\nint e2;\n#endif\n" // 144, 147, 150
            "#ifdef DOC_HIDDEN\nint e3;\n#endif\n#ifdef LIB_M68K\nint e4;\n#endif\n" // 153, 156
            "#ifdef SH4\nint e5;\n#endif\n#if SYS_SunOS\nint e6;\n#endif\n#ifdef KERNEL\nint e7;\n#endif\n" // 159, 162, 165
            "#ifdef IBMPC\nint e8;\n#endif\n#ifdef USE_KERNEL_TIMER\nint e9;\n#endif\n" // 168, 171
            "#ifdef TLSLIB_VERSION_NUMBER\nint f1;\n#endif\n"); // 174
    b.write("doc/Doxyfile.in", "INPUT = .\nPREDEFINED = LOUD \\\n  \"DOC_HIDDEN\"\n");
    std::string parts = "#ifdef NOISE\nint noise;\n#endif\n"; // a script wrote them
    for (std::string w : {"cat", "cp", "ls", "mv", "rm", "tr", "wc", "dd", "du", "df", "id"}) {
        parts += "#ifdef FOR_" + w + "\n#define TT this." + w + "\n#endif\n";
        if (w != "id")
            b.write("tools/" + w + ".c", "#define FOR_" + w + "\n#include \"parts.h\"\n");
    }
    b.write("parts.h", parts);
    b.write("table.inc", "#ifdef GET_NAMES\nint c;\n#endif\n#undef GET_NAMES\n");
    Project p;
    p.load(slashes(b.dir));
    const Scan& s = p.sources.at("a.c");
    auto at = [&](int line) {
        for (size_t i = 0; i < s.branches.size(); ++i)
            if (s.branches[i].line == line)
                return p.judge(s, i, {}, {}, {});
        throw std::runtime_error("no branch at line " + std::to_string(line));
    };
    CHECK(at(12).kind == Kind::Option && at(12).option == "LEVEL" && !at(12).off);
    CHECK(at(15).kind == Kind::Option);
    CHECK(at(18).kind == Kind::External);
    CHECK(at(21).kind == Kind::External);
    CHECK(at(24).kind == Kind::Probe);
    CHECK(at(27).kind == Kind::Platform);
    CHECK(at(30).kind == Kind::Derived);
    CHECK(at(33).kind == Kind::Derived);
    CHECK(at(36).kind == Kind::Option);
    CHECK(at(39).kind == Kind::Option && at(39).off);
    CHECK(at(42).kind == Kind::Constant);
    CHECK(at(46).kind == Kind::Platform); // the empty outer #ifdef is the reason
    CHECK(at(50).kind == Kind::Docs);
    CHECK(at(53).kind == Kind::Derived); // set right before the #include
    CHECK(at(56).kind == Kind::Option);
    CHECK(at(60).kind == Kind::Constant);
    CHECK(at(63).kind == Kind::Probe);
    CHECK(at(66).kind == Kind::External);
    CHECK(at(75).kind == Kind::Derived);
    CHECK(at(78).kind == Kind::External);
    CHECK(at(81).kind == Kind::Platform);
    CHECK(at(84).kind == Kind::Platform);
    CHECK(at(87).kind == Kind::Platform);
    CHECK(at(98).kind == Kind::Derived);
    CHECK(at(119).kind == Kind::Constant);
    CHECK(at(129).kind == Kind::Constant);
    CHECK(at(135).kind == Kind::Derived);
    CHECK(at(153).kind == Kind::Docs);
    CHECK(at(141).kind == Kind::Option);
    CHECK(at(171).kind == Kind::Option);
    CHECK(at(174).kind == Kind::External);
    const Scan& h = p.sources.at("parts.h");
    CHECK(p.judge(h, 0, {}, {}, {}).kind == Kind::Option);
    CHECK(p.judge(h, h.branches.size() - 1, {}, {}, {}).kind == Kind::Derived);
    for (int line : {101, 104, 107, 110, 113, 123, 126, 144, 147, 150, 156, 159, 162, 165, 168})
        CHECK(at(line).kind == Kind::Platform);
    b.write("abstract.h", "// how it looks\n#undef LIB_ABSTRACT_\n#ifdef LIB_ABSTRACT_\nclass list;\n#ifdef INNER\nint i;\n#endif\n\n#endif // LIB_ABSTRACT_\n\n");
    b.write("switch.c", "#undef NOISY\n#ifdef NOISY\nint n;\n#endif\nint code;\n");
    Project q;
    q.load(slashes(b.dir));
    CHECK(q.judge(q.sources.at("abstract.h"), 0, {}, {}, {}).kind == Kind::Constant);
    CHECK(q.judge(q.sources.at("switch.c"), 0, {}, {}, {}).kind == Kind::Option);
    CHECK(p.declared("WITH_X") == "CMakeLists.txt:1");
    CHECK(p.declared("OLD").empty());
}

static void test_run()
{
    Sandbox b;
    b.write("src/a.cpp", "#include \"b.h\"\n#ifdef FAST\nint f = 1;\n#else\nint f = 2;\n#endif\n#ifdef TRACE\nint broken = nothing;\n#endif\n");
    b.write("src/b.h", "#pragma once\n#ifdef __cplusplus\n#include <cstddef>\n#endif\n#ifdef FAST\n#include <cstddef>\n#endif\n");
    b.database("one", {"src/a.cpp"}, "");
    b.database("two", {"src/a.cpp"}, "-DFAST");

    CHECK(b.run({"record", "-p", "one", "--job", "one", "-o", "r/one.rsu.json"}).code == 2); // no folder r
    fs::create_directories(b.dir / "r");
    CHECK(b.run({"record", "-p", "one", "--job", "one", "-o", "r/one.rsu.json"}).code == 0);
    CHECK(!fs::exists(b.dir / "src/a.cpp.o"));

    auto o = b.run({"report", "r"});
    CHECK(o.code == 1);
    CHECK(o.has("TRACE  1 branch, 1 line"));
    CHECK(o.has("FAST  2 branches, 2 lines"));
    CHECK(o.has("src/a.cpp:7"));

    // the second job builds FAST, also the include that was read once before
    CHECK(b.run({"record", "-p", "two", "--job", "two", "-o", "r/two.rsu.json"}).code == 0);
    o = b.run({"report", "r", "--expect", "one,two", "--json", "out.json"});
    CHECK(o.code == 1);
    CHECK(!o.has("FAST"));
    CHECK(o.has("1 option never built"));
    std::string text;
    CHECK(read_file(slashes(b.dir / "out.json"), text));
    Json j = Json::parse(text);
    CHECK(j["complete"].boolean && j["findings"].items.size() == 1 && j["findings"].items[0]["option"].str == "TRACE");

    // allow list
    b.write(".rsunbuilt-allow", "TRACE\n");
    CHECK(b.run({"report", "r"}).code == 2); // no reason
    b.write(".rsunbuilt-allow", "TRACE # needs a tracing kernel\nGONE # old\n");
    o = b.run({"report", "r"});
    CHECK(o.code == 0);
    CHECK(o.has("allowed: TRACE (needs a tracing kernel)"));
    CHECK(o.has("matches nothing: GONE"));
    b.write(".rsunbuilt-allow", "path src/* # vendored\n");
    CHECK(b.run({"report", "r"}).code == 0);

    // nothing incomplete may look clean, the allow list still hides TRACE here
    CHECK(b.run({"report", "r", "--expect", "3"}).code == 2);
    CHECK(b.run({"report", "r", "--expect", "one,three"}).code == 2);
    CHECK(b.run({"report", "r", "--expect", ""}).code == 2); // an empty variable in a script
    CHECK(b.run({"report", "r/one.rsu.json", "r/one.rsu.json"}).code == 2); // the same job twice
    CHECK(b.run({"report", "missing.rsu.json"}).code == 2);
    fs::create_directories(b.dir / "empty");
    CHECK(b.run({"report", "empty"}).code == 2);

    CHECK(read_file(slashes(b.dir / "r/two.rsu.json"), text));
    b.write("r/two.rsu.json", text.substr(0, text.size() / 2));
    o = b.run({"report", "r"});
    CHECK(o.code == 2 && o.has("INCOMPLETE") && !o.has("no never-built option"));
    b.write("r/two.rsu.json", text);
    CHECK(b.run({"report", "r"}).code == 0);

    b.write("src/b.h", "#pragma once\n");
    o = b.run({"report", "r"});
    CHECK(o.code == 2 && o.has("changed between"));

    // commands that fail
    b.write("src/c.cpp", "#include \"not-there.h\"\n");
    b.database("bad", {"src/a.cpp", "src/c.cpp"}, "");
    o = b.run({"record", "-p", "bad", "--job", "bad"});
    CHECK(o.code == 2 && o.has("not-there.h"));
    CHECK(b.run({"report", "bad.rsu.json"}).code == 2);
#ifndef _WIN32
    b.database("cl", {"src/a.cpp"}, "", "cl.exe");
    CHECK(b.run({"record", "-p", "cl", "--job", "cl"}).code == 2);
#endif
    b.database("none", {"src/a.cpp"}, "", "/no/such/compiler");
    CHECK(b.run({"record", "-p", "none", "--job", "none"}).code == 2);
    b.write("void/compile_commands.json", "[]");
    CHECK(b.run({"record", "-p", "void", "--job", "void"}).code == 2);

    // wrong use
    CHECK(b.run({}).code == 2);
    CHECK(b.run({"record", "-p", "one"}).code == 2);
    CHECK(b.run({"report"}).code == 2);
    CHECK(b.run({"report", "r", "--what"}).code == 2);
}

// gcc prints a line marker behind the spaces of the directive that it follows
static void test_indented()
{
    Sandbox b;
    b.write("a.cpp", "#ifndef A\n  #ifdef B\n" + std::string(12, '\n') + "  int b;\n  #endif\n#endif\n#ifdef C\n#define D 1\n#endif\n"
                     "#if __cplusplus\n#define E 1\n#endif\nint a;\n");
    b.database("one", {"a.cpp"}, "");
    b.database("two", {"a.cpp"}, "-DC");
    record_one(b);
    auto o = b.run({"report", "one.rsu.json", "--all"});
    CHECK(o.code == 1 && o.has("a.cpp:18  #ifdef C") && !o.has("__cplusplus"));
    CHECK(b.run({"record", "-p", "two", "--job", "two"}).code == 0);
    o = b.run({"report", "one.rsu.json", "two.rsu.json"});
    CHECK(o.code == 0);
}

// GCC cannot keep the macros and count at the same time.
static void test_counter()
{
    Sandbox b;
    b.write("a.cpp", "#define NOTHING(x)\n#define TWICE(a, b) a b\n"
                     "#if defined(__COUNTER__) && (__COUNTER__ + 1 == __COUNTER__ + 0)\n#define UNIQUE __COUNTER__\nNOTHING(0)\n#else\n#define UNIQUE __LINE__\n#endif\n"
                     "#ifdef __cplusplus\n#ifndef QUIET\nNOTHING(1)\n#endif\n#endif\n"
                     "#ifdef QUIET\nNOTHING(2)\n#endif\n#ifdef LOUD\nint loud;\n#endif\n"
                     "TWICE(int a =,\n      UNIQUE;)\n"
                     "#if __COUNTER__ < 0\nNOTHING(3)\n#endif\n"
                     "#ifndef PLAIN\nNOTHING(4)\n#else\nint plain;\n#endif\n");
    b.database("one", {"a.cpp"}, "");
    b.database("two", {"a.cpp"}, "-DPLAIN");
    record_one(b);
    auto o = b.run({"report", "one.rsu.json", "--all"});
    CHECK(o.code == 1 && o.has("3 options never built"));
    CHECK(o.has("a.cpp:14  #ifdef QUIET") && o.has("a.cpp:17  #ifdef LOUD") && o.has("a.cpp:27  #else"));
    CHECK(!o.has("a.cpp:3 ") && !o.has("a.cpp:9 ") && !o.has("a.cpp:10 ") && !o.has("a.cpp:25 "));
    CHECK(o.has("a.cpp:6  #else") && o.has("a.cpp:22  #if"));
    CHECK(b.run({"record", "-p", "two", "--job", "two"}).code == 0);
    o = b.run({"report", "two.rsu.json", "--all"});
    CHECK(o.has("a.cpp:25  #ifndef PLAIN") && !o.has("a.cpp:27 "));
    CHECK(b.run({"try", "one.rsu.json", "-p", "one"}).code == 0);

    // two more files that GCC reads wrongly in that mode, without the counter
    b.write("c.cpp", "/* ends with *\\/ and doesn't */\n#ifdef __cplusplus\nint c;\n#endif\n#ifdef LOUD\nint loud;\n#endif\n");
    b.database("three", {"c.cpp"}, "");
    CHECK(b.run({"record", "-p", "three", "--job", "three"}).code == 0);
    o = b.run({"report", "three.rsu.json"});
    CHECK(o.code == 1 && o.has("1 option never built"));
#if __GNUC__ >= 14 && !defined(__clang__) && defined(__x86_64__) // GCC 13 does not know better in C++
    b.write("d.cpp", "#pragma GCC target(\"avx2\")\n#ifndef __AVX2__\n#error no\n#endif\nint d;\n");
    b.write("e.cpp", "#pragma GCC target(\"avx2\")\n#ifdef __AVX2__\nint a;\n#else\nint b;\n#endif\n");
    b.database("four", {"d.cpp", "e.cpp"}, "");
    CHECK(b.run({"record", "-p", "four", "--job", "four"}).code == 0);
    o = b.run({"report", "four.rsu.json", "--all"});
    CHECK(o.code == 0 && o.has("e.cpp:4  #else") && !o.has("e.cpp:2 "));
#endif
}

// #if defined(_WIN32) || defined(USE_X): the platform is one way in, the option another.
static void test_either()
{
    Sandbox b;
    b.write("CMakeLists.txt", "option(WITH_PIPES x)\noption(WITH_THREADS x)\nadd_definitions(-DWITH_THREADS)\n");
    b.write("a.cpp", for_here("#if defined(_WIN32) || defined(USE_WIDE)\nint wide = \"x\";\n#endif\n"          // 1
                     "#if (defined(__sun) && defined(OLD_SUN)) || TRACE_LEVEL\nint trace;\n#endif\n"      // 4
                     "#ifdef _WIN32\nint w;\n#elif defined(HAVE_PIPE) || defined(WITH_PIPES)\nint p;\n#endif\n" // 7, 9
                     "#if !defined(_WIN32) && !defined(QUIET)\nint loud;\n#else\nint quiet;\n#endif\n"  // 12, 14
                     "#if defined(_WIN32) || defined(__sun)\nint s;\n#endif\n"                         // 17
                     "#if defined(_WIN32) || !defined(NO_CACHE)\nint cache;\n#endif\n"                  // 20
                     "#if defined(_WIN32) || (defined(__sun) && defined(SUN_ONLY))\nint so;\n#endif\n"  // 23
                     "#if defined(_WIN32) || !defined(WITH_THREADS)\nint single;\n#endif\n"             // 26
                     "#if defined(_WIN32) || !defined(NEVER_OFFERED)\nint n;\n#endif\n"                  // 29
                     "#if defined(__linux__) || defined(__APPLE__) || defined(UNUSED_HERE)\nint u;\n#endif\n" // 32
                     "#if defined(_WIN32) || (AT_LEAST(9) && defined(TOO_NEW))\nint tn;\n#endif\n#if AT_LEAST(9) || defined(NEWEST)\nint ne;\n#endif\n"
                     "#if defined(__cplusplus) && !defined(_WIN32)\nint l;\n#elif defined(c_plusplus)\nint c;\n#endif\n"
                     "#if defined(__cplusplus) && defined(HAVE_FAST) && defined(WITH_FAST)\nint f;\n#endif\n#if defined(HAVE_FAST) && !defined(__cplusplus)\n#ifdef IN_C\nint in;\n#endif\n#endif\n"
                     "#if defined(HAVE_FAST) && !defined(WITH_THREADS)\nint ft;\n#endif\n#if defined(HAVE_SLOW) && defined(WITH_SLOW)\nint sl;\n#endif\n"
                     "#define ON_VMS 0\n#define ON_ELF 1\n#if ON_VMS && defined(FOR_VMS)\nint vm;\n#endif\n#if ON_ELF\nint el;\n#endif\n#if ON_ELF && defined(FOR_ELF)\nint fe;\n#endif\n"
                     "#if defined(_WIN32) || defined(BUILT_HERE)\nint x;\n#endif\n#ifdef BUILT_HERE\nint y;\n#endif\n")); // 35, 38
    b.database("one", {"a.cpp"}, "-DWITH_THREADS -DNEVER_OFFERED -DHAVE_FAST=1 \"-DAT_LEAST(x)=(x<3)\"");
    record_one(b);
    auto o = b.run({"report", "one.rsu.json"});
    CHECK(o.code == 1);
    for (const char* x : {"USE_WIDE  1 branch", "TRACE_LEVEL  1 branch", "WITH_PIPES  1 branch", "QUIET  1 branch", "NEWEST  1 branch", "WITH_FAST  1 branch", "FOR_ELF  1 branch", "WITH_THREADS off  1 branch", "BUILT_HERE  2 branches"})
        CHECK(o.has(x));
    for (const char* x : {"__sun", "SUN_ONLY", "OLD_SUN", "NO_CACHE", "NEVER_OFFERED", "UNUSED_HERE", "TOO_NEW", "AT_LEAST", "c_plusplus", "IN_C", "WITH_SLOW", "HAVE_FAST", "FOR_VMS"})
        CHECK(!o.has(std::string(x) + "  "));
    CHECK(o.has("9 options never built"));
    o = b.run({"try", "one.rsu.json", "-p", "one"});
    CHECK(o.code == 1 && o.has("USE_WIDE  (-DUSE_WIDE, entered 1 of 1)") && o.has("1 option does not compile"));
    CHECK(o.has("QUIET  (-DQUIET, entered 1 of 1)") && o.has("WITH_THREADS off  (-UWITH_THREADS") && o.has("WITH_PIPES  (-DWITH_PIPES"));
}

// Nobody works out AT_LEAST(9). Other branches say whether it is so.
static void test_unclear()
{
    Sandbox b;
    b.write("a.cpp", "#if AT_LEAST(2)\nint two;\n#endif\n#if AT_LEAST(9)\nint nine;\n#else\nint less;\n#endif\n"
                     "#if AT_LEAST( 2 ) && defined(KNOWN)\nint k;\n#endif\n"
                     "#if AT_LEAST(9) && defined(TOO_NEW)\nint tn;\n#endif\n"
                     "#if !AT_LEAST(9) && defined(STILL_OLD)\nint so;\n#endif\n"
                     "#if AT_LEAST(1) && defined(NOT_SURE)\nint ns;\n#endif\n"
                     "#if defined(EITHER_WAY) && (!defined(__sun) || AT_LEAST(1))\nint ew;\n#endif\n"
                     "#if defined(ZERO_IN_IT) || (0 && defined(__sun))\nint z;\n#endif\n"
                     "#if defined(AT_LEAST) && AT_LEAST(9) && defined(ASKED_IN_VAIN)\nint av;\n#endif\n"
                     "#if defined(AT_LEAST) && AT_LEAST(0) && defined(ASKED_FIRST)\nint af;\n#endif\n"
                     "#define IS_ON(x) x\n#ifndef MY_TRACE\n#define MY_TRACE 0\n#endif\n#if IS_ON(MY_TRACE)\nint mt;\n#endif\n#if IS_ON(NOBODY_SAID)\nint nb;\n#endif\n");
    b.database("one", {"a.cpp"}, "\"-DAT_LEAST(x)=(x<3)\"");
    record_one(b);
    auto o = b.run({"report", "one.rsu.json"});
    for (const char* x : {"KNOWN", "STILL_OLD", "EITHER_WAY", "ZERO_IN_IT", "ASKED_FIRST", "MY_TRACE"})
        CHECK(o.has(std::string(x) + "  1 branch"));
    CHECK(o.code == 1 && o.has("6 options never built"));
    CHECK(b.run({"try", "one.rsu.json", "-p", "one"}).code == 0);
}

static void test_baseline()
{
    Sandbox b;
    b.write("a.cpp", "#ifdef OLD_ONE\nint a;\n#endif\n#ifdef OLD_TWO\nint b;\n#endif\n");
    b.database("one", {"a.cpp"}, "");
    record_one(b);
    CHECK(b.run({"report", "one.rsu.json", "--expect", "2", "--write-baseline", ".rsunbuilt-baseline"}).code == 2);
    CHECK(!fs::exists(b.dir / ".rsunbuilt-baseline")); // not from half the jobs
    CHECK(b.run({"report", "one.rsu.json", "--write-baseline", ".rsunbuilt-baseline"}).code == 0);
    auto o = b.run({"report", "one.rsu.json"});
    CHECK(o.code == 0 && o.has("still never built: 2") && o.has("no new never-built option"));

    b.write("a.cpp", "#ifdef OLD_ONE\nint a;\n#endif\n#ifdef FRESH\nint c;\n#endif\n");
    record_one(b);
    o = b.run({"report", "one.rsu.json"});
    CHECK(o.code == 1);
    CHECK(o.has("FRESH  1 branch") && !o.has("OLD_ONE  1 branch"));
    CHECK(o.has("no longer found: OLD_TWO") && o.has("1 new option never built"));
    CHECK(b.run({"report", "one.rsu.json", "--baseline", "not-there"}).code == 2);
}

// "A=1 B" for the settings of one way, "-B" for a macro that must not be there
static std::string first_way(const std::string& cond, bool want = true)
{
    std::string out;
    Ways w = solve(cond, want);
    Settings s;
    if (w.empty() || !settle(w[0], s))
        return "none";
    for (auto& [n, v] : s)
        out += (out.empty() ? "" : " ") + (v ? n + "=" + std::to_string(*v) : "-" + n);
    return out;
}

static void test_conditions()
{
    CHECK(first_way("defined(A) && !defined(B)") == "A=1 -B");
    CHECK(first_way("defined A && B == 3") == "A=1 B=3");
    CHECK(first_way("(LEVEL > 0x10) && LEVEL != 17") == "LEVEL=18");
    CHECK(first_way("2 >= X && X && defined(X)") == "X=1");
    CHECK(first_way("A || B", false) == "-A -B");
    CHECK(first_way("!(A || defined(B))") == "-A -B");
    CHECK(first_way("defined(A) && !A") == "A=0");
    CHECK(first_way("A && !A") == "none");
    CHECK(first_way("0 && A") == "none");
    CHECK(first_way("A + B > 2") == "");
    CHECK(first_way("__has_include(<x.h>) && A") == "A=1");
    CHECK(first_way("(A ? 1 : 2) && B") == "B=1");
    CHECK(first_way("A < -1") == "A=-2");
    CHECK(first_way("A && A < 1") == "A=-1");
    CHECK(first_way("A > 0x7fffffffffff") == "A=140737488355328"); // long has 32 bits on Windows
    CHECK(first_way("A >= 0x80000000 && A < 0x80000001") == "A=2147483648");
    CHECK(first_way("A == 0b101") == "A=5");
    CHECK(solve("A || B || C", true).size() == 3);
    CHECK(solve("", true).size() == 1);
    CHECK(solve("((((", true).size() == 1);
    auto moved = [](const char* cond, std::map<std::string, Value> values) {
        std::string out;
        for (auto& way : solve(cond, true, [&](const std::string& n) { return values.count(n) ? MacroState{true, values.at(n)} : MacroState{}; }))
            for (auto& n : way)
                out += n.name + "=" + std::to_string(n.value) + ";";
        return out;
    };
    CHECK(moved("(ALIGN & (ALIGN - 1)) != 0", {{"ALIGN", 8}}) == "ALIGN=3;");
    CHECK(moved("SIZE*10>10000", {{"SIZE", 70}}) == "SIZE=1001;");
    CHECK(moved("FLAGS & WIDE", {{"FLAGS", 1}, {"WIDE", 4}}) == "FLAGS=4;WIDE=1;");
    CHECK(moved("BITS % 8", {}) == "BITS=1;");
    CHECK(moved("BITS % 8 == 0", {{"BITS", 16}}) == "BITS=16;"); // it is so already
    CHECK(moved("SIZE / 0 > F(1)", {{"SIZE", 1}}).empty());
    auto unclear = [](const char* cond, bool want) {
        std::string out;
        Branch b;
        b.kind = "if";
        b.cond = cond;
        for (auto& way : solve_unclear(b, want)) {
            out += out.empty() ? "" : " | ";
            for (auto& n : way)
                out += (n.op == Need::Unclear ? n.value ? "" : "!" : "$") + n.name + ";";
        }
        return out;
    };
    CHECK(unclear("A&&F( 1,2 )", true) == "$A;F ( 1 , 2 );");
    CHECK(unclear("A && !(B + C > 2)", true) == "$A;!B + C > 2;");
    CHECK(unclear("A == B || 1", true) == "A == B; | ");
    CHECK(unclear("F(1) && !F(1)", true).empty());
    CHECK(macro_state({{"A", "B"}, {"B", "(4u)"}}, "A").number == 4);
    CHECK(!macro_state({{"A", "\"x\""}}, "A").number);
    CHECK(!macro_state({}, "A").defined);

    Missing m = missing_names("'T' {aka 'struct S'} has no member named 'm'; did you mean 'n'?");
    CHECK(m.owner == "S" && m.names == std::vector<std::string>{"m"});
    m = missing_names("no member named 'm' in 'struct S'");
    CHECK(m.owner == "S" && m.names == std::vector<std::string>{"m"});
    m = missing_names("no member named '_isnan' in namespace 'std'");
    CHECK(m.owner.empty() && m.names == std::vector<std::string>{"_isnan"});
    m = missing_names("no type named 'Lib' in namespace 'our::inner'");
    CHECK(m.owner.empty() && m.names == std::vector<std::string>{"Lib"});
    m = missing_names("use of undeclared identifier 'x'");
    CHECK(m.owner.empty() && m.names == std::vector<std::string>{"x"});
    CHECK(missing_names("expected ';' before 'x'").names.empty());
    CHECK(missing_names("'::down_cast' has not been declared; did you mean 'DownCast_'?").names == std::vector<std::string>{"down_cast"});
    CHECK(missing_names("no type named 'string' in the global namespace").names == std::vector<std::string>{"string"});
    CHECK(missing_names("'RE' has not been declared in '::'").names == std::vector<std::string>{"RE"});
}

static void test_arithmetic()
{
    Sandbox b;
    b.write("a.cpp", "#define ALIGN 8\n#if (ALIGN & (ALIGN - 1)) != 0\nint odd = \"x\";\n#endif\n"
                     "#ifndef SIZE\n#define SIZE 70\n#endif\n#if defined(LARGEST)\nint largest;\n#elif SIZE*10>10000\nint large = \"x\";\n#endif\n"
                     "#ifndef DIGITS\n#define DIGITS 7\n#endif\n#if DIGITS & 8\nint digits;\n#endif\n"
                     "#define BUILT_BY_CUDA 4\n#define BUILT_BY_GCC 2\n#ifdef HIDE_COMPILER\n#define BUILT_BY 0\n#elif defined(__CUDACC__)\n#define BUILT_BY BUILT_BY_CUDA\n#else\n#define BUILT_BY BUILT_BY_GCC\n#endif\n"
                     "#if BUILT_BY & BUILT_BY_CUDA\n#ifdef ON_THE_CARD\nint v;\n#endif\n#endif\n");
    b.database("one", {"a.cpp"}, "");
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
    CHECK(o.code == 1 && o.has("SIZE  (-DSIZE=1001, entered 1 of 1)") && o.has("a.cpp:11: ") && o.has("DIGITS  (-DDIGITS=8, entered 1 of 1)"));
    CHECK(o.has("1 option does not compile") && o.has("leads into the branch: 1\n  ON_THE_CARD"));
}

// The header is open to the one file whose command defines a macro.
static void test_right_command()
{
    Sandbox u;
    u.write("a.cpp", "#ifndef WITH_DOUBLE\n#ifndef NO_DOUBLE\n#define NO_DOUBLE\n#endif\n#endif\n"
                     "#ifdef NO_DOUBLE\nint none;\n#ifdef WITH_DOUBLE\nint both;\n#endif\n#endif\n"); // the default goes away with the option
    u.database("one", {"a.cpp"}, "");
    CHECK(u.run({"record", "-p", "one", "--job", "one"}).code == 0);
    CHECK(u.run({"try", "one.rsu.json", "-p", "one"}).has("  WITH_DOUBLE  (-DNO_DOUBLE -DWITH_DOUBLE, entered 1 of 1)"));

    Sandbox b;
    b.write("CMakeLists.txt", "option(FORTRAN_WAY x)\noption(BLAS_WAY x)\n");
    b.write("one.h", "#if FORTRAN_WAY && defined(__one_float__)\ndouble one = 1;\n#endif\n#ifdef USE_BLAS\nextern int blas;\n#if BLAS_WAY && defined(__one_float__)\ndouble two = 1;\n#endif\n#endif\n");
    std::string all;
    for (const char* f : {"a", "b", "c", "d", "e"}) {
        b.write(f + std::string(".cpp"), "#include \"one.h\"\nint " + std::string(f) + ";\n");
        all += (all.empty() ? "[" : ",") + std::string("{\"directory\": \"..\", \"file\": \"") + f + ".cpp\", \"command\": \"" CXX " -c " + (*f == 'd' ? "-D__one_float__ " : *f == 'c' ? "-DUSE_BLAS " : "") + f + ".cpp\"}";
    }
    b.write("one/compile_commands.json", all + "]");
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
    CHECK(o.code == 0 && o.has("compiles: 2") && o.has("FORTRAN_WAY  (-DFORTRAN_WAY, entered 1 of 1)") && o.has("BLAS_WAY  (-DBLAS_WAY -DUSE_BLAS, entered 1 of 1)"));
}

static void test_try_harder()
{
    Sandbox b;
    b.write("config.h", "#ifndef CONFIG_H\n#define CONFIG_H\n"
                        "#define SPEED 1 /* 1 to 3 */\n"
                        "/* #undef old */\n#undef WITH_LOG\n#define WITH_RED 1\n#endif\n");
    b.write("CMakeLists.txt", "set(SPEED 1 CACHE STRING x)\nset(BUFFER 1 CACHE STRING x)\noption(ALPHA x)\noption(BETA x)\noption(WITH_RED x)\noption(WITH_BLUE x)\n");
    b.write("types.h", "#ifdef WITH_TREE\ntypedef struct { int left; } tree;\n#endif\n"
                        "#ifdef FOR_SCREENS\nvoid show(screen_t *s);\n#endif\n" // screen.h has to come first
                        "#ifdef REMOTE\n#define near_open far_open\n#endif\nint near_open(int a);\nint far_open(long b);\n");
    b.write("screen.h", "typedef int screen_t;\n");
    b.write("a.c", for_here("#include \"config.h\"\n#include \"types.h\"\n"
                   "#ifdef WITH_WALK\nint walk(tree *t) { return t->left; }\n#endif\n" // needs WITH_TREE
                   "#if SPEED == 3\nint fast = missing_fast;\n#endif\n"                  // set in config.h
                   "#ifdef WITH_LOG\nint log_level;\n#endif\n"                           // taken away in config.h
                   "#ifdef BUFFER\nchar buffer[4] = { BUFFER \"\" };\n#endif\n"          // a value
                   "#ifdef PID\nconst char *pid = PID_PATH;\n#endif\n"                    // nobody defines it
                   "#if defined(ALPHA) && !defined(BETA)\nint alpha;\n#endif\n"
                   "#ifdef STRICT\n#ifndef CHECKS\n#error \"STRICT needs CHECKS\"\n#endif\nint strict;\n#endif\n"
                   "#ifdef EXPLORER\nDWORD window;\n#endif\n#ifdef _WIN32\nstatic DWORD other(void);\n#endif\n"
                   "#ifdef CALLS\nint calls(void) { return not_declared(); }\n#endif\n"
                   "#ifdef FUNCTION_mul_fast\nint product(void) { return mul_fast(2, 3); }\n#endif\n" // the option is a promise
                   "#undef BY_HAND\n#ifdef BY_HAND\nint by_hand;\n#endif\n" // switched in the file itself
                   "#ifdef __STDC__\n#ifndef OTHER_THIRD\n#define THIRD 1\n#endif\n#endif\n"
                   "#if THIRD\nint third;\n#elif defined(FOURTH)\nint fourth = missing_fourth;\n#endif\n"
                   "#define FIRST\n#ifdef FIRST\nint first;\n#elif defined(SECOND)\nint second = missing_second;\n#endif\n"
                   "#ifndef MODE_SAFE\n#define MODE_SAFE 7\n#endif\n#ifndef MODE\n#define MODE 1\n#endif\n#if MODE == MODE_SAFE\nint safe;\n#endif\n"
                   "#if WITH_RED\nint lamp = 1;\n#elif WITH_BLUE\nint blue;\n#endif\n#if WITH_BLUE\nchar lamp = 2;\n#endif\n" // one of them
                   "#ifdef NESTED\nint outer(void)\n{\n    int inner(void) { return 1; }\n    return inner();\n}\n#endif\n" // GCC has that
                   "int main(void) { return 0; }\n"));
    const std::string cc = std::string(CXX).find("clang") != std::string::npos ? "clang" : "gcc";
    b.database("one", {"a.c"}, "-std=c99", cc);
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
    CHECK(o.code == 1);
    CHECK(o.has("  WITH_WALK  (-DWITH_WALK with -DWITH_TREE, entered 1 of 1)"));
    CHECK(o.has("  WITH_BLUE  (-DWITH_BLUE with -UWITH_RED in a copy of config.h:6, entered "));
    CHECK(o.has("  STRICT  (-DSTRICT with -DCHECKS, entered 1 of 1)"));
    CHECK(o.has("  SPEED  (-DSPEED=3 in a copy of config.h:3, entered 1 of 1)\n    a.c:7: "));
    CHECK(o.has("  WITH_LOG  (-DWITH_LOG in a copy of config.h:5, entered 1 of 1)"));
    CHECK(o.has("  ALPHA + BETA off  (-DALPHA -UBETA, entered 1 of 1)"));
    CHECK(o.has("  BY_HAND  (-DBY_HAND in a copy of a.c:39, entered 1 of 1)"));
    CHECK(o.has("  SECOND  (-UFIRST -DSECOND in a copy of a.c:53, entered 1 of 1)\n    a.c:57: "));
    CHECK(o.has("  FOURTH  ("));
    CHECK(o.has("  MODE + MODE_SAFE  (-DMODE=7, entered 1 of 1)"));
    auto after = [&](const char* title, const char* what) {
        const size_t t = o.text.find(title), w = o.text.find(what);
        return t != o.text.npos && w != o.text.npos && t < w && o.text.find("\n", t) + 1 <= w && o.text.find(": ", o.text.find("\n", t)) != o.text.npos;
    };
    CHECK(after("uses a name that this project never defines", "  PID  (-DPID"));
    CHECK(after("uses a name that this project never defines", "  CALLS  (-DCALLS"));
    CHECK(after("asks for something else", "  BUFFER  (-DBUFFER"));
    CHECK(after("asks for something else", "  FUNCTION_mul_fast  (-DFUNCTION_mul_fast"));
    CHECK(after("asks for something else", "  FOR_SCREENS  (-DFOR_SCREENS") && o.has("screen_t is in screen.h, which is not included"));
    CHECK(after("errors in other code", "  REMOTE  (-DREMOTE"));
    CHECK(after("written for another platform", "  EXPLORER  (-DEXPLORER"));
    if (with_clang)
        CHECK(after("written for another platform", "  NESTED  (-DNESTED"));
    else
        CHECK(o.text.find("  NESTED  (-DNESTED") > o.text.find("\ncompiles: "));

    // the project was not touched and the copy is gone
    std::string text;
    CHECK(read_file(slashes(b.dir / "config.h"), text) && text.find("#define SPEED 1 /*") != text.npos);
}

// What is missing has to come from the user, a configure script or another place.
static void test_not_ours()
{
    Sandbox b;
    b.write("configure.ac", "# AC_DEFINE([NOT_THIS])\nAC_DEFINE_UNQUOTED( [UDF_FUNC], [$f], [x])\nAC_DEFINE([USE_UDF], [1], [x])\n");
    b.write("meson.build", "conf = configuration_data()\n# conf.set('NOR_THIS', 1)\nconf.set10('IN_THE_LAB', true)\n");
    b.write("state.h", "#if !defined(GENERIC) && !defined(FIELDS)\n#define GENERIC\n#endif\n#ifdef GENERIC\n#define FIELDS\n#endif\n"
                       "struct state {\n    int a;\n#ifndef GENERIC\n    FIELDS\n#endif\n};\n");
    b.write("a.cpp", "#include \"state.h\"\n#define UDF_FORMAT 1\n#ifdef USE_UDF\nint udf = UDF_FUNC;\n#endif\n#ifdef FUZZING\nint fuzzing = IN_THE_LAB;\n#endif\n"
                     "#ifdef USES_PCRE\nusing ::Regex;\n#else\nclass Regex {};\n#endif\nRegex *regex;\n"
                     "#ifdef APP_PLATFORM_CONSOLE\nint ask() { return prompt_user(); }\n#elif defined(APP_PLATFORM_WINDOWS)\nint window;\n#endif\n"
                     "#undef LOCAL\n#ifdef LOCAL\nint local_a;\n#endif\n"
                     "#if defined(OLD) && !defined(UNSAFE)\nint none;\n#else\nint some;\n#ifdef OLD\nint old;\n#endif\n#endif\n");
    // the second file sets a macro for a header, the comment in there does not
    b.write("inner.h", "/* to be fast:\n   #define INNER 1\n*/\n#ifndef INNER\n#define INNER 1\n#endif\n#if INNER\nint inner;\n#endif\n#if defined(INNER_BAD)\nint inner_bad = missing_inner;\n#endif\n");
    b.write("rules.h", "#if defined(CACHED) && !defined(ROOMY)\n#undef CACHED\n#endif\n");
    b.write("b.cpp", "\n#undef LOCAL\n#ifdef LOCAL\nint local_b;\n#endif\n"
                     "#undef INNER_BAD\n#define INNER 0\n#include \"inner.h\"\n#include \"rules.h\"\n"
                     "#ifdef CACHED\nint cached;\n#endif\n"
                     "/* or define LIMIT_LOW and LIMIT_HIGH */\n#ifndef OWN_LIMITS\n#define LIMIT_LOW 1\n#endif\n#ifdef OWN_LIMITS\nint low = LIMIT_LOW;\n#endif\n"
                     "#ifdef SIMD\nvoid wide() { __declspec(align(16)) int w; }\n#endif\n"
                     "#ifdef THROWS\nvoid throws() { throw 1; }\n#endif\n"
                     "#ifndef TEST_AND_SET\n#define TEST_AND_SET test_and_set\nint test_and_set();\n#endif\n"
                     "#ifndef PACKED\n#define PACKED\n#endif\n#ifdef PACKED\nint packed;\n#else\nint loose;\n#endif\n"
                     "#if !defined(ENDIAN_BIG) && !defined(ENDIAN_LITTLE)\n#define ENDIAN_LITTLE 1\n#endif\n"
                     "#ifdef ENDIAN_LITTLE\nint little;\n#else\nint big;\n#endif\n");
    b.database("one", {"a.cpp", "b.cpp"}, "-DENDIAN_LITTLE=1 -DTEST_AND_SET -fno-exceptions");
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
    CHECK(o.code == 0);
    CHECK(o.has("UDF_FUNC is set by the configure script"));
    CHECK(o.has("IN_THE_LAB is set by the configure script"));
    CHECK(o.has("FIELDS is for you to define, see state.h:1"));
    const size_t foreign = o.text.find("written for another platform, a compiler or a library: ");
    CHECK(foreign != o.text.npos && o.text.find("  USES_PCRE  (", foreign) != o.text.npos && o.text.find("  APP_PLATFORM_CONSOLE  (", foreign) != o.text.npos);
    CHECK(o.has("  LOCAL  (-DLOCAL in a copy of a.cpp:20, b.cpp:2, entered 2 of 2)"));
    CHECK(o.has("  OLD  (-DOLD -DUNSAFE, entered 1 of 1)"));
    CHECK(o.has("  CACHED  (-DCACHED -DROOMY, entered 1 of 1)"));
    CHECK(o.has("  ENDIAN_LITTLE off  (-DENDIAN_BIG -UENDIAN_LITTLE, entered 1 of 1)"));
    CHECK(o.has("LIMIT_LOW is for you to define, see the comment in b.cpp:13"));
#ifndef _WIN32 // there both know the word
    CHECK(o.text.find("  SIMD  (") < o.text.find("compiles: ")); // GCC does not know it, Clang names a flag
#endif
    CHECK(o.text.find("  THROWS  (") < foreign);
    CHECK(!o.has("TEST_AND_SET"));
    CHECK(o.has("  INNER  (-DINNER in a copy of b.cpp:7, entered 1 of 1)"));
    CHECK(o.has("INNER_BAD is set by b.cpp:6\n"));
    CHECK(o.has("  PACKED off  (-UPACKED in a copy of b.cpp:31, entered 1 of 1)"));
}

// Errors that say nothing about the option: another program, half a library, Windows.
static void test_not_the_option()
{
    Sandbox b;
    b.write("check.c", "#ifndef FRAMEWORK\nint main(void) { return alone(); }\n#endif\n");
    b.write("gnu.cpp", "int gnu;\n"
                       "#ifdef SHOW_ALL\nint all = show_all (1);\n#endif\n"
                       "#ifdef MY_USER_MALLOC\nvoid* mine = my_user_malloc(1);\n#endif\n"
                       "#ifdef MY_USER_CALLOC\nvoid* cleared = my_calloc_of_mine(1);\n#endif\n");
    b.write("wide.cpp", "#ifdef FAST_WIDE\nint wide(__m256i a) { return use((const __m256i) a); }\n#endif\n"
                        "#ifndef NO_WORDS\n#define NO_WORDS\n#endif\nstruct Code {\n#ifndef NO_WORDS\n    void and(int a, int b) {}\n    bool not (int a) { return a; }\n#endif\n};\n");
    b.write("CMakeLists.txt", "option(FRAMEWORK x)\noption(USE_PLUS x)\noption(BUILD_TEXT x)\noption(NO_WORDS x)\nset(CELL_BITS 32 CACHE STRING x)\n");
    b.write("options.cmake", "add_definitions(-DBIG_PAGES -DPAGE_FOLDER=${FOLDER} -DLOCK_STYLE=1)\nmy_definition(PAGE_PLACE=\"${PLACE}\")\n");
    std::string many;
    for (int n = 0; n < 250; ++n)
        many += "struct Named" + std::to_string(n) + " { const char* name; };\n";
    b.write("a_names.h", many);
    b.write("opcodes.cpp", "#include \"a_names.h\"\nstruct Opcode {\n    int size;\n#ifdef KEEP_NAMES\n    const char* name;\n#endif\n};\n"
                           "#ifdef DUMP_CODE\nconst char* first(Opcode* o) { return o->name; }\n#endif\n");
    std::string texts, list = "/* Do not edit this file, make creates it. */\n";
    for (const char* w : {"one", "two", "three", "four", "five", "six", "seven"}) {
        texts += std::string("char text_") + w + "[] = \"x\";\n";
        list += std::string("extern char text_") + w + "[];\n";
    }
    b.write("texts.cpp", "#include \"texts.h\"\n" + texts + "#ifdef USE_COLOR\nchar text_red[] = \"red\";\n#endif\n");
    b.write("texts.h", list);
    b.write("print.cpp", "#include \"texts.h\"\n#ifdef USE_COLOR\nchar* red = text_red;\n#endif\n#ifdef NO_SUCH_TEXT\nchar* blue = text_blue;\n#endif\n"
                         "#ifdef WITH_DIRECTORY\n#include <ldap.h>\n#endif\n#ifdef LDAP_FEATURE_X\nLDAPURLDesc* url;\n#endif\n");
    b.write("ban.cpp", "#include <string.h>\n#ifdef BAN_COPY\n#define strcpy strcpy_is_banned\n#endif\nvoid ban(char* a) { strcpy(a, \"\"); }\n");
    b.write("engine.cpp", "#ifdef WITH_SSL\nstruct engine { int ssl; };\n#endif\n#ifdef WITH_TLS\nstruct engine { long tls; };\n#endif\nengine* e;\n"
                            "struct outer { union { int a; } in; };\n#ifdef NO_NAME\nint no_name(outer* o) { return o->in.b; }\n#endif\n");
    b.write("old.cpp", "#ifdef TRACE_REFS\n#define take(p) take_it(p, __func__)\n#endif\nint take(int p) { return p; }\n"
                          "#ifdef OLD_FLOATS\nlong old_float(float* f) { return *(int_32*)f; }\n#endif\n");
    b.write("gpg.h", "#include <gpg_is_not_there.h>\nint gpg_decrypt(int a);\n");
    b.write("module.h", "#ifdef WITH_GPG\n#include <gpg_is_not_there.h>\n#endif\n");
    b.write("crypt.cpp", "#include \"module.h\"\n#ifdef WITH_GPG\n#include \"gpg.h\"\n#endif\n#ifdef USE_AUTOCRYPT\nint letter = gpg_decrypt(1);\n#endif\n");
    b.write("asm.h", "#ifndef FOR_ASM\ntypedef long word;\n#endif\nextern int some;\n#ifdef LONG_WORDS\n#ifndef FOR_ASM\nextern word w;\n#endif\n#endif\n"
                       "#ifdef FOR_ASM\n#ifdef LONG_WORDS\nextern word v;\n#endif\n#endif\n");
    b.write("asm2.cpp", "#define FOR_ASM\n#include \"asm.h\"\n");
    b.write("asm.cpp", "#include \"asm.h\"\nword more_words;\n"
                       "#ifdef BIG_PAGES\nconst char* folder = PAGE_FOLDER;\n#endif\n#ifdef OTHER_PAGES\nconst char* place = PAGE_PLACE;\n#endif\n#ifndef LOCK_STYLE\n#ifdef __HAIKU__\n#define LOCK_STYLE 1\n#else\n#define LOCK_STYLE 0\n#endif\n#endif\n#if LOCK_STYLE\nint lock(struct statfs& f) { return f.f_flags; }\n#endif\n"
                       "#ifdef __mips__\n#define SMALL_CPU 1\n#endif\n#if SMALL_CPU\n#define HALF_WORDS 1\n#endif\n#ifndef HALF_WORDS\n#define HALF_WORDS 0\n#endif\n#if HALF_WORDS\nint half = high_half;\n#endif\n"
                       "struct Tail { int zz_seek; };\n#define TAIL_SEEK(t) ((t)->seek)\n#ifdef HARDEN\nint harden(Tail* t) { return TAIL_SEEK(t); }\n#endif\n"
                       "#ifdef MAKE_X64_MASM\nhalf @ half\n#endif\n"
                       "#ifdef LIB_MODULE\n#define LIB_BEGIN export {\n#define LIB_END }\n#else\n#define LIB_BEGIN\n#define LIB_END\n#endif\nLIB_BEGIN int in_module; LIB_END\n#ifdef ON_MACS\nint add() { return vDSP_vadd(1); }\n#endif\n");
    b.write("deep.h", "#ifdef DEEP\n#include \"not_there.h\"\n#endif\n");
    b.write("deep.cpp", "#include \"deep.h\"\nstruct Decoder {\n    int a;\n#ifdef DEEP\n    Deep state;\n#endif\n};\n"
                        "#ifdef LOAD_WEIGHTS\nint load(Decoder& d) { return d.state.load(); }\n#endif\n");
    b.write("gnu.h", "#ifdef FONT_DEBUG\nstatic int\nshow_all (int a)\n{\n    return a;\n}\n#endif\n");
    b.write("gnu2.cpp", "#include \"gnu.h\"\n#include \"gnu.cpp\"\n");
    b.write("wrap.cpp", "#include \"check.c\"\nint main(void) { return 1; }\n");
    b.write("third_party/libtiny/include/tiny.h", "int Shrink(int a);\n");
    b.write("tiny.cpp", "#ifdef WITH_LIBTINY\n#include <tiny.h>\nint tiny = Stretch(1);\n#endif\n"
                        "#ifdef WITH_OWN\n#include \"own.h\"\nint own = Vanished(1);\n#endif\n"
                        "#ifdef PLUGIN\nvoid attach(HINSTANCE h) {}\n#endif\n"
                        "#ifdef OLD_SOCKETS\nint shut(int s) { return closesocket(s); }\n#endif\n"
                        "#ifdef TYPO\nvoid detach(misspelt h) {}\n#endif\n"
                        "#ifdef BREAKS\nvoid breaks() { __asm int 3; }\n#endif\n"
                        "#ifdef SHADER\nStructuredBuffer<float3> points;\n#endif\n"
                        "#ifdef STRICT_SIZE\nstatic_assert(sizeof(int) == 1, \"no\");\n#endif\n"
                        "struct Problem { int code; };\n#include <typeinfo>\n#ifdef TYPES\nconst char* type = typeid(Problem).name();\n#endif\n"
                        "#ifdef CATCHES\nint catches()\n{\n    try {\n        return 1;\n    } catch (const Problem& problem) {\n        return problem.code;\n    }\n}\n#endif\n");
    b.write("plus.h", "#if defined(__cplusplus) && !defined(USE_PLUS)\n#define USE_PLUS\n#endif\n#ifdef USE_PLUS\nextern int plus;\n#else\nextern int minus;\n#endif\n");
    b.write("own.h", "int Present(int a);\n");
    b.write("api.h", "#ifndef API\n#ifdef AS_STATIC\n#define API static\n#else\n#define API extern\n#endif\n#endif\nAPI int api;\n");
    b.write("cells.h", "#ifndef CELL_BITS\ntypedef unsigned cell;\n#define CELL_BITS 32\n#endif\nextern cell cells;\n"
                       "#if CELL_BITS == 64\nextern int wide_cells;\n#endif\n#if CELL_BITS == 16\nextern int small_cells;\n#endif\n");
    b.write("facts.cpp", "#include \"cells.h\"\n#include <sys/stat.h>\nstruct lib_stat { int a; };\nlib_stat f(struct lib_stat stat)\n{\n    return stat;\n}\n"
                         "const char* const text[] = {\n#ifdef BUILD_TEXT\n    BUILD_TEXT\n    \"more\"\n#endif\n    \"end\"};\n"
                         "#ifdef FSTYPE_IN_STAT\nconst char* type(const struct stat& s) { return s.st_fstype_name; }\n#endif\n"
                         "#ifdef SORT_S\nerrno_t\nsort_s(rsize_t n);\n#endif\n#ifdef USE_CUDA\ndouble2 pair;\n#endif\n");
    b.write("hash1.h", "#ifdef OTHER_BENCH\nREGISTER_HASH(one, 1);\n#endif\n"); // the framework is in the other header
    b.write("hash2.h", "#ifdef OTHER_BENCH\n#include \"OtherBench.h\"\n#endif\n");
    b.write("hash.cpp", "#include \"hash1.h\"\n#ifdef NEW_BENCH\nREGISTER_NEW(one, 1);\n#endif\n");
    b.write("hash2.cpp", "#include \"hash2.h\"\nint hash2;\n");
    for (const char* f : {"one.cpp", "two.cpp", "three.cpp", "four.cpp"}) // more than try looks at
        b.write(f, "#define API extern\n#include \"api.h\"\n");
    b.write("open.cpp", "#include \"api.h\"\n#include \"plus.h\"\nint more,\n    and_more,\n    a_lot;\n");
    b.database("one", {"wrap.cpp", "old.cpp", "tiny.cpp", "one.cpp", "two.cpp", "three.cpp", "four.cpp", "open.cpp", "hash.cpp", "hash2.cpp", "facts.cpp", "gnu2.cpp", "deep.cpp", "wide.cpp", "asm.cpp", "asm2.cpp", "crypt.cpp", "opcodes.cpp", "texts.cpp", "print.cpp", "ban.cpp", "engine.cpp"}, "-DWITH_SSL -DFRAMEWORK -DUSE_PLUS -fno-exceptions -fno-rtti -Ithird_party/libtiny/include");
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
#ifdef _WIN32 // MASM is no other platform there
    const char* const broken = "10 options do not compile";
#else
    const char* const broken = "9 options do not compile";
#endif
    CHECK(o.code == 1 && o.has(broken));
    if (!o.has(broken))
        std::cerr << o.text;
    auto under = [&](const char* title, const char* option) {
        const size_t w = o.text.find(option), t = w == o.text.npos ? w : o.text.rfind("\n" + std::string(title), w);
        return t != o.text.npos && o.text.find("\n  ", t + 1) != o.text.npos && [&] {
            for (size_t l = t + 1; (l = o.text.find('\n', l)) < w; ++l)
                if (o.text[l + 1] != ' ')
                    return false; // another title in between
            return true;
        }();
    };
    o.text = "\n" + o.text;
    CHECK(under("errors in other code", "  FRAMEWORK off  ("));
    CHECK(under("written for another platform", "  WITH_LIBTINY  ("));
    CHECK(under("written for another platform", "  PLUGIN  ("));
    CHECK(under("written for another platform", "  FAST_WIDE  ("));
    CHECK(under("asks for something else", "  NO_WORDS off  (") && o.has("wants -fno-operator-names, see wide.cpp:"));
    CHECK(under("written for another platform", "  OLD_SOCKETS  ("));
    CHECK(under("DOES NOT COMPILE, uses a name", "  WITH_OWN  ("));
    CHECK(under("DOES NOT COMPILE, uses a name", "  TYPO  ("));
    CHECK(under("DOES NOT COMPILE, uses a name", "  NEW_BENCH  ("));
    CHECK(under("asks for something else", "  OTHER_BENCH  ("));
    CHECK(under("needs a second option", "  SHOW_ALL  ("));
    CHECK(under("asks for something else", "  LOAD_WEIGHTS  (") && o.has("with -DDEEP: deep.h:2: "));
    CHECK(under("asks for something else", "  MY_USER_MALLOC  (") && o.has("my_user_malloc is for you to supply, MY_USER_MALLOC says so"));
    CHECK(under("DOES NOT COMPILE, uses a name", "  MY_USER_CALLOC  ("));
    CHECK(under("asks for something else", "  CELL_BITS  ("));
    CHECK(under("asks for something else", "  LONG_WORDS  (") && o.has("does not compile with the other switches alone"));
    CHECK(under("asks for something else", "  BIG_PAGES  (") && o.has("PAGE_FOLDER is set in options.cmake:1"));
    CHECK(under("needs a second option", "  DUMP_CODE  (-DDUMP_CODE with -DKEEP_NAMES"));
    CHECK(under("asks for something else", "  USE_COLOR  (") && o.has("text_red is in texts.cpp, and a script lists such names in texts.h"));
    CHECK(under("DOES NOT COMPILE, uses a name", "  NO_SUCH_TEXT  ("));
    CHECK(under("written for another platform", "  LDAP_FEATURE_X  ("));
    CHECK(under("asks for something else", "  BAN_COPY  (") && o.has("the name strcpy_is_banned is there to stop the compiler"));
    CHECK(under("DOES NOT COMPILE, errors inside", "  NO_NAME  ("));
    CHECK(under("DOES NOT COMPILE, errors inside", "  TRACE_REFS  ("));
    CHECK(under("DOES NOT COMPILE, uses a name", "  OLD_FLOATS  ("));
    CHECK(under("needs a second option", "  WITH_TLS  (-DWITH_TLS with -UWITH_SSL"));
    CHECK(under("asks for something else", "  OTHER_PAGES  (") && o.has("PAGE_PLACE is set in options.cmake:2"));
    CHECK(under("asks for something else", "  USE_AUTOCRYPT  (") && o.has("with -DWITH_GPG: module.h:2: "));
    CHECK(under("written for another platform", "  ON_MACS  ("));
    CHECK(under("written for another platform", "  LOCK_STYLE  ("));
    CHECK(under("DOES NOT COMPILE, errors inside", "  HARDEN  ("));
    CHECK(under("written for another platform", "  HALF_WORDS  ("));
#ifndef _WIN32
    CHECK(under("written for another platform", "  MAKE_X64_MASM  ("));
    CHECK(under("written for another platform", "  SORT_S  ("));
    CHECK(under("written for another platform", "  BREAKS  ("));
#endif
    CHECK(under("asks for something else", "  LIB_MODULE  (") && o.has("belongs into a C++20 module"));
    CHECK(under("asks for something else", "  BUILD_TEXT  ("));
    CHECK(under("written for another platform", "  FSTYPE_IN_STAT  ("));
    CHECK(under("written for another platform", "  USE_CUDA  ("));
    CHECK(under("written for another platform", "  SHADER  ("));
    CHECK(under("asks for something else", "  STRICT_SIZE  ("));
    CHECK(under("asks for something else", "  CATCHES  ("));
    CHECK(under("asks for something else", "  TYPES  ("));
    CHECK(under("compiles", "  USE_PLUS off  (-UUSE_PLUS in a copy of plus.h:2, entered 1 of 1)"));
    CHECK(under("compiles", "  AS_STATIC  (-DAS_STATIC, entered 1 of 1)"));
}

static void test_wants_more()
{
    Sandbox b;
    b.write("sys/library.h", "int lib_init(int a);\n");
    std::string words = "#include \"words.h\"\n", generated = "#define W(a) a\nenum {";
    for (int i = 0; i < 50; ++i) {
        generated += "W(SPOKEN_" + std::to_string(i) + "),";
        words += "int w" + std::to_string(i) + " = SPOKEN_" + std::to_string(i) + ";\n";
    }
    b.write("p/words.h", generated + "};\n");
    b.write("p/ssl.h", "#ifdef LIB_CRYPTO\nstruct Session { int id; };\n#endif\nstruct Peer {\n    int fd;\n#if LIB_SSL || LIB_COMPAT\n    Session* session;\n#endif\n};\n");
    b.write("p/a.cpp", "#include \"ssl.h\"\n#include <library.h>\n#ifdef HAVE_WCTYPE_H\n#include <wctype.h>\n#endif\n"
                       "#if WEB_SSL\nSession one;\nint web(Peer& p) { return p.session->id; }\n#endif\n"
                       "#ifdef NEW_LIBRARY\nint init() { return lib_init(1, 2); }\n#endif\n"
                       "#ifdef WIDE_TEXT\nint wide(int a) { return towupper(a); }\n#endif\n"
                       "#if defined(WINDOW_GTK) || defined(WINDOW_MOTIF)\n#define WINDOW\n#endif\n#ifdef WINDOW\nint window() { return open_window(); }\n#endif\n"
                       "#ifdef WINDOW\nint box() { return 1; }\n#endif\n#ifdef POPUP\nint popup() { return box() + open_window(); }\n#endif\n"
                       "#ifdef FAST_EXIT\nvoid leave(const Codec::Frame& f) { static_cast<const Codec::Frame&>(f).stop(); }\n#endif\n#ifdef USE_CODEC\n#include <Codec/Frame.h>\n#endif\n"
                       "#ifdef __mips__\n#define CARD_LOCK 1\n#endif\n#ifndef CARD_LOCK\n#define CARD_LOCK 0\n#endif\nint card_open();\nint card_close();\nint card_read();\n#if CARD_LOCK\nint card() { return card_raed(); }\n#endif\n"
                       "namespace fine { int least(int, int); int least(int, int, int); }\n#ifdef TWO_WAYS\nint two() { return fine::least(1); }\n#endif\n"
                       "#include <atomic>\n#ifdef PLAIN_ATOMIC\natomic<int> counter;\n#endif\n"
                       // words that a script writes
                       + words + "#ifdef NEW_WORDS\nint fresh = SPOKEN_FRESH;\n#endif\n"
                       "struct State {\n#include \"members.inc\"\n};\n#ifdef NEW_MEMBER\nint member(State& s) { return s.fresh; }\n#endif\n"
                       "#ifdef WITH_MOUNTS\nint mounts() { return listmounts(); }\n#endif\n"
                       "#ifdef WRONG\nint own(int);\nint wrong() { return own(1, 2); }\n#endif\n");
    b.write("p/members.inc", "int old;\n");
    b.write("p/configure", "#!/bin/sh\nsymbol WITH_MOUNTS\n");
    b.write("p/Makefile", "DEPEND = -DWINDOW -DFAST_EXIT -DCARD_LOCK\n");
    b.database("p/one", {"p/a.cpp"}, "-std=c++17 -Isys");
    CHECK(b.run({"record", "--root", "p", "-p", "p/one", "--job", "one"}).code == 0);
    auto o = b.run({"try", "one.rsu.json", "--root", "p", "-p", "p/one"});
    CHECK(o.code == 1 && o.has("  WRONG  (") && o.has("  CARD_LOCK  (") && o.has("  TWO_WAYS  (") && o.has("  PLAIN_ATOMIC  ("));
    CHECK(o.has("  WEB_SSL  (-DWEB_SSL with -DLIB_COMPAT -DLIB_CRYPTO, ") || o.has("  WEB_SSL  (-DWEB_SSL with -DLIB_CRYPTO -DLIB_SSL, "));
    if (fs::exists("/usr/include/wctype.h")) { // not on macOS
        CHECK(o.has("4 options do not compile"));
        CHECK(o.has("towupper is in <wctype.h>, and HAVE_WCTYPE_H is not set"));
    }
    CHECK(o.has("the build generates the names with SPOKEN_") && o.has("State takes members from another file") && o.has("WITH_MOUNTS is set by the configure script"));
    CHECK(o.has("WINDOW comes with one of those in a.cpp:16"));
    const size_t popup = o.text.find("  POPUP  (-DPOPUP with -DWINDOW");
    CHECK(popup != o.text.npos && o.text.find("WINDOW comes with one of those in a.cpp:16", popup) != o.text.npos);
    if (!o.has("written for another platform, a compiler or a library: 2")) {
        std::cerr << o.text;
        ++failed;
    }
}

// The build folder stands next to the project and holds its config.h.
static void test_build_next_door()
{
    Sandbox b;
    b.write("out/config.h", "#define LIB_THREADS 1\n");
    b.write("lib/a.cpp", "#include \"config.h\"\n#ifdef LIB_EXTRA\nint extra;\n#endif\n#ifdef LIB_THREADS\nint threads;\n#endif\n");
    b.database("out", {"lib/a.cpp"}, "-Iout");
    CHECK(b.run({"record", "-p", "out", "--root", "lib", "--job", "one"}).code == 0);
    auto o = b.run({"report", "one.rsu.json", "--root", "lib"});
    CHECK(o.code == 1 && o.has("LIB_EXTRA  1 branch") && !o.has("LIB_THREADS"));

    // headers and sources that the build system wrote
    Sandbox w;
    w.write("out/config.h", "#define LEVEL 2\n");
    w.write("out/upper.cpp", "#define UPPER\n#include \"../lib/kernel.h\"\n");
    w.write("lib/CMakeLists.txt", "option(UPPER x)\nset(LEVEL 2 CACHE STRING x)\n");
    w.write("lib/kernel.h", "#include \"config.h\"\n#ifndef UPPER\nint lower;\n#endif\n#if LEVEL == 3\nint three;\n#endif\n");
    w.database("out", {"out/upper.cpp"}, "-Iout");
    CHECK(w.run({"record", "-p", "out", "--root", "lib", "--job", "one"}).code == 0);
    o = w.run({"try", "one.rsu.json", "--root", "lib", "-p", "out"});
    CHECK(o.code == 0 && o.has("compiles: 2") && o.has("LEVEL  (-DLEVEL=3 in a copy of config.h:1,") && o.has("UPPER off  (-UUPPER in a copy of upper.cpp:1,"));
}

static void test_closed()
{
    Sandbox b;
    b.write("a.cpp", for_here("#ifdef __cplusplus\n#define ARCH_CPP 1\n#endif\n"
                     "#if ARCH_CPP\nint a;\n#elif defined(BOARD)\nint b;\n#endif\n"           // the compiler takes the first arm
                     "#ifdef _MSC_VER\nint c;\n#elif defined(SMALL)\nint d;\n#endif\n"           // not here
                     "#if ARCH_CPP && !defined(NO_FAST)\nint e;\n#elif defined(SLOW)\nint f;\n#endif\n" // -DNO_FAST opens it
                     "#ifdef EXPORTS\n#ifdef _MSC_VER\nint g;\n#elif defined(__has_builtin)\nint h;\n#endif\n#endif\n"
                     "#if defined(LATER) && 0\nint i;\n#endif\n"
                     "#ifdef __GNUC__\n#define KNOWS(x) 1\n#else\n#define KNOWS(x) 0\n#endif\n"
                     "#if KNOWS(ctz)\nint j;\n#elif defined(BY_COUNTING)\nint k;\n#endif\n"
                     "#define ASKS(x) ASKS_FOR(x)\n#define ASKS_FOR(name) KNOWS(__builtin_##name)\n" // no #if tests the second one
                     "#if ASKS(clz)\nint l;\n#elif defined(BY_GUESSING)\nint m;\n#endif\n"
                     "#ifndef TASTE\n#define TASTE 1\n#endif\n#define PICK TASTE\n"
                     "#if PICK\nint n;\n#elif defined(BY_HAND)\nint o;\n#endif\n"             // TASTE can be changed
                     "#if DUO\nint p;\n#elif DUO && TRIO\nint q;\n#elif defined(TRIO)\nint r;\n#endif\n"
                     "#ifdef LIB_SVE_WIDTH\nint s = svcntw();\n#endif\n#ifdef LIB_ZEPHYR_PORT\nint t;\n#endif\n#ifdef NOT_NEEDED\nint u;\n#endif\n"));
    b.database("one", {"a.cpp"}, "");
    record_one(b);
    auto o = b.run({"report", "one.rsu.json", "--all"});
    CHECK(!o.has("BOARD  1 branch") && o.has("a.cpp:6 "));
    CHECK(o.has("SMALL  1 branch") && o.has("SLOW  1 branch"));
    CHECK(o.has("EXPORTS  1 branch, 1 line"));
    CHECK(!o.has("LATER  1 branch"));
    CHECK(!o.has("BY_COUNTING  1 branch"));
    CHECK(!o.has("BY_GUESSING  1 branch") && o.has("BY_HAND  1 branch"));
    CHECK(!o.has("DUO + TRIO  ") && o.has("DUO  1 branch") && o.has("TRIO  1 branch"));
    CHECK(!o.has("LIB_SVE_WIDTH  1 branch") && !o.has("LIB_ZEPHYR_PORT  1 branch") && !o.has("NOT_NEEDED  1 branch"));
}

static void test_try()
{
    CompilerError e;
    CHECK(parse_error("/a/b:c.h:12:3: error: no x", e) && e.file == "/a/b:c.h" && e.line == 12 && e.text == "no x");
    CHECK(parse_error("a.c:1:10: fatal error: x.h: No such file", e) && e.text == "x.h: No such file");
    CHECK(!parse_error("cc1: error: bad flag", e));
    CHECK(!parse_error("a.c:3: note: x", e));

    Sandbox b;
    b.write("h.h", "#ifndef LIMIT\n#define LIMIT 1\n#endif\n"
                   "#ifdef IN_HEADER\ninline int h() { return missing_h; }\n#endif\n"
                   "#ifdef STUCK\n#endif\n");
    b.write("a.cpp", "#include \"h.h\"\n"
                     "#ifdef BAD\nint a = missing_a;\n#endif\n"
                     "#ifdef GOOD\nint b = 1;\n#endif\n"
                     "#ifdef ASKS\n#include \"nowhere.h\"\n#endif\n"
                     "#if !LIMIT\nint c = missing_c;\n#endif\n"
                     "#if defined(STUCK) && '\\0'\nint d;\n#endif\n"
                     "#ifdef RENAME\n#define value other\n#endif\nint value = 1;\nint e = ::value + 0;\n"
                     "#ifdef FAR\n#define FAR_TYPE nothing\n#else\n#define FAR_TYPE int\n#endif\nFAR_TYPE f;\n");
    b.database("one", {"a.cpp"}, "");
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
    CHECK(o.code == 1);
    CHECK(o.has("BAD  (-DBAD, entered 1 of 1)\n    a.cpp:3: "));
    CHECK(o.has("IN_HEADER  (-DIN_HEADER, entered 1 of 1)\n    h.h:5: "));
    CHECK(o.has("LIMIT off  (-DLIMIT=0, entered 1 of 1)\n    a.cpp:12: "));
    CHECK(o.has("do not compile when switched on alone"));
    CHECK(o.has("asks for something else, a header, a value or an #error: 1\n  ASKS"));
    CHECK(o.has("leads into the branch: 1\n  STUCK"));
    const size_t ok = o.text.find("\ncompiles: ");
    CHECK(ok != o.text.npos && o.text.find("  GOOD", ok) != o.text.npos && o.text.find("  BAD", ok) == o.text.npos);
    CHECK(o.has("FAR  (-DFAR, entered 1 of 1)\n    a.cpp:23: ")); // where the macro is, not where it is used
    CHECK(o.text.find("  FAR", ok) == o.text.npos);
    CHECK(!fs::exists(b.dir / "a.cpp.o"));

    CHECK(b.run({"try", "one.rsu.json", "-p", "one", "--option", "GOOD"}).code == 0);
    CHECK(b.run({"try", "one.rsu.json", "-p", "one", "--option", "BAD"}).code == 1);
    CHECK(b.run({"try", "one.rsu.json", "-p", "one", "--option", "TYPO"}).code == 2);
    CHECK(b.run({"try", "one.rsu.json", "-p", "one", "--expect", "2"}).code == 2);
    b.database("fails", {"a.cpp"}, "-Dint=nope");
    CHECK(b.run({"try", "one.rsu.json", "-p", "fails"}).code == 2); // broken before we touch it
}

static void test_line_directive()
{
    Sandbox b;
    b.write("p.cpp", "int a;\n#line 1 \"p.y\"\nint b;\n#ifdef TRACE\nint c;\n#endif\n");
    b.database("one", {"p.cpp"}, "");
    record_one(b);
    auto o = b.run({"report", "one.rsu.json"});
    CHECK(o.code == 0);
    CHECK(o.has("NOT CHECKED: 1 branch after a #line directive"));

    // flat.h is made of parts.h, without the comment at its top
    Sandbox f;
    f.write("parts.h", "// about parts\n#ifdef TRACE\nint trace;\n#else\nint quiet;\n#endif\n#include \"more.h\"\nint end;\n");
    f.write("more.h", "#ifdef MORE\nint more;\n#endif\nint m;\n");
    f.write("flat.h", "int flat;\n#line 1 \"parts.h\"\n#ifdef TRACE\nint trace;\n#else\nint quiet;\n#endif\n#include \"more.h\"\nint end;\n");
    f.write("a.cpp", "#include \"flat.h\"\n#ifdef LAST\nint last;\n#endif\nint a;\n");
    f.database("one", {"a.cpp"}, "");
    CHECK(f.run({"record", "-p", "one", "--job", "one"}).code == 0);
    o = f.run({"report", "one.rsu.json"});
    CHECK(o.code == 1 && o.has("MORE  1 branch") && o.has("LAST  1 branch") && !o.has("TRACE") && !o.has("parts.h:"));
}

// Two ways to do the same thing, and the project has chosen one of them. The
// choice is no option: a line in the source, or an answer of the configure script.
static void test_other_choice()
{
    Sandbox lib, b;
    lib.write("text/history.h", "struct entry { int number; };\n");
    b.write("configure.ac", "AC_DEFINE(HAVE_LIBTEXT, 1, [Define if you have libtext])\n");
    b.write("config.h.in", "#undef HAVE_LIBTEXT\n");
    b.write("build/config.h", "#define HAVE_LIBTEXT 1\n");
    b.write("history.cpp", "#include \"build/config.h\"\n#ifdef HAVE_LIBTEXT\n#include <text/history.h>\n#endif\n"
                             "#ifdef OWN_HISTORY\nstruct entry { char* line; };\n#endif\nentry* first;\n");
    b.write("bessel.cpp", "#define ANY_CPU 1\n#ifdef ANY_CPU\nstatic const double P[2] = { 1, 2 };\n#endif\n"
                            "#ifdef BY_WORDS\nstatic const unsigned short P[8] = { 1, 2 };\n#endif\ndouble bessel(double x) { return x * P[1]; }\n");
    b.write("beta.cpp", "#define NEW_BETA\n#undef OLD_BETA\n#ifdef NEW_BETA\nstatic double in_beta(double);\n#define beta(a) in_beta(a)\n#endif\n"
                          "#ifdef OLD_BETA\ndouble beta(double x)\n{\n    return x;\n}\n#endif\ndouble f() { return beta(2); }\n"
                          "#ifdef NEW_BETA\nstatic double in_beta(double a)\n{\n    return a;\n}\n#endif\n");
    // no choice, a mistake: the name is taken whatever is switched off
    b.write("twice.cpp", "#define ANY_CPU 1\nstruct twice { int a; };\n#ifdef ANY_CPU\nstruct other { int a; };\n#endif\n"
                           "#ifdef WITH_TWICE\nstruct twice { long a; };\n#endif\nother* o;\n");
    b.database("one", {"history.cpp", "bessel.cpp", "beta.cpp", "twice.cpp"}, "-isystem " + slashes(lib.dir));
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
    CHECK(o.has("  OWN_HISTORY  (-DOWN_HISTORY with -UHAVE_LIBTEXT"));
    CHECK(o.has("  BY_WORDS  (-DBY_WORDS with -UANY_CPU"));
    CHECK(o.has("  OLD_BETA  (-DOLD_BETA with -UNEW_BETA"));
    const size_t broken = o.text.find("DOES NOT COMPILE, errors inside"), second = o.text.find("needs a second option");
    CHECK(broken < o.text.find("  WITH_TWICE  (") && o.text.find("  WITH_TWICE  (") < second);
#if defined(__clang__) && defined(__x86_64__) // GCC allows it
    b.write("fast.cpp", "#ifdef FAST_REGISTERS\nregister long* top asm(\"rbx\");\n#endif\nint fast;\n");
    b.database("two", {"fast.cpp"}, "-std=c++11");
    CHECK(b.run({"record", "-p", "two", "--job", "two"}).code == 0);
    CHECK(b.run({"try", "two.rsu.json", "-p", "two"}).has("a compiler or a library: 1\n  FAST_REGISTERS  ("));
#endif
    CHECK(second < o.text.find("  OWN_HISTORY  (") && second < o.text.find("  BY_WORDS  (") && second < o.text.find("  OLD_BETA  ("));
}

// The option's code gets what the lines around it hand over, or it replaces a
// function that they know in another form.
static void test_next_to_the_option()
{
    Sandbox b;
    b.write("trace.c", "struct pack { int length; };\n#ifdef TRACE_READ\nvoid trace(const char* f, int n) { (void)f; (void)n; }\n#else\n#define trace(...)\n#endif\n"
                       "int size(struct pack* p)\n{\n    trace(\"size\",\n          p->size);\n    return p->length;\n}\n");
    // the caller's mistake has nothing to do with the macro
    b.write("other.c", "#ifdef SMALL\n#define note(x) (void)(x)\n#else\n#define note(x)\nint big;\n#endif\nint other(void)\n{\n    note(1); return big;\n}\n");
    b.write("list.h", "unsigned count(const int* l);\n");
    b.write("list.c", "#include \"list.h\"\n#ifdef LINKED_LIST\nunsigned count(int* l)\n{\n    return l != 0;\n}\n#else\nunsigned count(const int* l)\n{\n    return l == 0;\n}\n#endif\n");
    // a macro takes the place of the function unless DEBUG is on
    b.write("uri.h", "#ifdef DEBUG\nvoid show(int* u);\n#else\n#define show(u) \\\n    do { \\\n    } while (0)\n#endif\n");
    b.write("uri.c", "#include \"uri.h\"\n#ifdef DEBUG_URI\nvoid show(int* u)\n{\n    *u = 0;\n}\n#endif\nint uri;\n");
    b.database("one", {"trace.c", "other.c", "list.c", "uri.c"}, "", std::string(CXX).find("clang") != std::string::npos ? "clang" : "gcc");
    record_one(b);
    auto o = b.run({"try", "one.rsu.json", "-p", "one"});
    const size_t broken = o.text.find("DOES NOT COMPILE, errors inside"), second = o.text.find("needs a second option"), other = o.text.find("errors in other code");
    CHECK(o.has("inside code that no job builds: 2"));
    CHECK(broken < o.text.find("  TRACE_READ  (") && o.text.find("  TRACE_READ  (") < second);
    CHECK(broken < o.text.find("  LINKED_LIST  (") && o.text.find("  LINKED_LIST  (") < second);
    CHECK(o.has("  DEBUG_URI  (-DDEBUG_URI with -DDEBUG,"));
    CHECK(other < o.text.find("  SMALL  (") && o.has("  SMALL  ("));
}

// Broken, huge and hostile input. Nothing may crash, and nothing but the record may be written.
static void test_hostile()
{
    Sandbox b;
    auto listing = [&](const char* folder) {
        std::string all;
        std::vector<fs::path> found;
        for (auto& e : fs::directory_iterator(b.dir / folder))
            found.push_back(e.path().filename());
        std::sort(found.begin(), found.end());
        for (auto& f : found)
            all += f.string() + " ";
        return all;
    };
    b.write("a.c", "#ifdef OPT\nint x;\n#endif\nint y;\n");
    b.write("empty.rsp", "");
    b.write("again.rsp", "@again.rsp @again.rsp @again.rsp @again.rsp @again.rsp @again.rsp @again.rsp @again.rsp @again.rsp @again.rsp");

    b.write("out.rsp", "-MD a.x");
    // every way to say -o, and other options that write a file
    for (const char* flags : {"--output a.x", "--output=a.x", "-Wp,-w,-MD,a.x", "-Wp,-MMD,a.x", "--write-dependencies", "--write-user-dependencies", "-time=a.x",
                              "-Xclang -dependency-dot -Xclang a.x", "-Xclang -header-include-file -Xclang a.x", "-Xclang -stats-file=a.x", "-fproc-stat-report=a.x",
                              "-Wp,--output,a.x", "-Wp,--output=a.x", "-Wp,--dump", "-Wp,--output-pch,a.x", "-Wp,-S", "-Wp,-dependency-dot,a.x", "-Wp,@../out.rsp", "-Xpreprocessor --output -Xpreprocessor a.x",
                              "-Xpreprocessor -S", "-dumpbase=a.x", "-da=a.x", "-O2 -dumpdir=a.x", "-O2 -da", "-O2 -fopt-info-all=a.x", "-aux-info=a.x",
#ifdef __clang__
                              "-Xclang -module-dependency-dir -Xclang deps", "-Xclang -emit-obj", "-Xclang -S", "-Xclang -rewrite-objc", "-Xclang -serialize-diagnostic-file -Xclang a.x",
                              "-mllvm -stats -mllvm -info-output-file=a.x", "-Xclang -mllvm -Xclang -stats -Xclang -mllvm -Xclang -info-output-file=a.x",
#endif
                              "-Xlinker -Map=a.x", "-Xarch_host -MMD"}) {
        fs::create_directories(b.dir / "build");
        b.write("build/compile_commands.json", "[{\"directory\": " + json_quote(slashes(b.dir / "build")) + ", \"file\": \"../a.c\", \"command\": " + json_quote(std::string(CXX) + " " + flags + " -c ../a.c") + "}]");
        b.write("build/a.x", "mine");
        CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
        CHECK(b.run({"try", "one.rsu.json", "-p", "build"}).code == 0);
        std::string text;
        CHECK(read_file(slashes(b.dir / "build/a.x"), text) && text == "mine");
        CHECK(listing("build") == "a.x compile_commands.json ");
        if (failed)
            std::cerr << "with " << flags << "\n";
        fs::remove_all(b.dir / "build");
    }
    CHECK(!load_commands((b.write("build/compile_commands.json", "[{\"file\": \"a.c\", \"command\": \"@empty.rsp\", \"directory\": \"..\"}]"), slashes(b.dir / "build/compile_commands.json")))[0].problem.empty());
    CHECK(!load_commands((b.write("build/compile_commands.json", "[{\"file\": \"a.c\", \"command\": \"cc @again.rsp\", \"directory\": \"..\"}]"), slashes(b.dir / "build/compile_commands.json")))[0].problem.empty());

    // conditions that no person writes
    std::string many;
    for (int i = 0; i < 20000; ++i)
        many += "defined(A" + std::to_string(i) + ") || ";
    std::string chain = "#if A0\nint a;\n";
    for (int i = 1; i < 3000; ++i)
        chain += "#elif A" + std::to_string(i) + "\nint a" + std::to_string(i) + ";\n";
    for (const std::string& text : {"#if " + std::string(200000, '!') + "A\nint x;\n#endif\n", "#if " + many + "B\nint x;\n#endif\n", chain + "#endif\n",
                                    std::string("#ifdef A\nint x;\n#endif\n#line 2147483647\nint y;\n")}) {
        b.write("h.c", text);
        b.write("one.rsu.json", "{\"format\": 1, \"job\": \"one\", \"commands\": 1, \"files\": {\"h.c\": {\"hash\": \"" + source_hash(text) + "\", \"entered\": []}}, \"macros\": {}, \"complete\": true}");
        CHECK(b.run({"report", "one.rsu.json"}).code < 2);
    }
    // so deep that functions which call themselves need a lot of room
    std::string deep;
    for (int i = 0; i < 5000; ++i)
        deep = "#ifdef A\n" + deep + "#endif\n";
    deep.insert(deep.find("#endif"), "int x;\n");
    b.write("h.c", deep);
    b.write("one.rsu.json", "{\"format\": 1, \"job\": \"one\", \"commands\": 1, \"files\": {\"h.c\": {\"hash\": \"" + source_hash(deep) + "\", \"entered\": []}}, \"macros\": {}, \"complete\": true}");
    CHECK(run_process({"sh", "-c", "ulimit -s 512; exec \"$0\" report one.rsu.json", TOOL}, slashes(b.dir), [](std::string_view) {}).status == 1);
    fs::remove(b.dir / "h.c");

    // a record names files, and they have to be in the project
    for (const char* name : {"../a.c", "/etc/passwd", "src/../../a.c", ""}) {
        b.write("one.rsu.json", "{\"format\": 1, \"job\": \"one\", \"commands\": 1, \"files\": {" + json_quote(name) + ": {\"hash\": \"0\", \"entered\": [1e300, -4]}}, \"macros\": {}, \"complete\": true}");
        CHECK(b.run({"report", "one.rsu.json"}).code == 2);
    }

#ifdef __linux__
    // more threads than the system gives
    std::string j = "[";
    for (int i = 0; i < 300; ++i)
        j += std::string(i ? "," : "") + "{\"file\": \"a.c\", \"command\": \"false -DN=" + std::to_string(i) + "\"}";
    b.write("build/compile_commands.json", j + "]");
    auto r = run_process({"sh", "-c", "ulimit -v 900000; exec \"$0\" record --job many -p build -j 1000", TOOL}, slashes(b.dir), [](std::string_view) {});
    CHECK(r.status == 2); // and not 134, which is a crash
#endif
}

// The jobs that are missing.
static void test_plan()
{
    Sandbox b;
    b.write("conf.h", "#undef IN_HEADER\nstruct s { int a;\n#ifdef WITHOUT_B\n#else\nint b;\n#endif\n};\n");
    b.write("a.c", "#include \"conf.h\"\n#ifdef ONE\nint one;\n#endif\n#ifdef TWO\nint two;\n#endif\n#if defined(ONE) && defined(THREE)\n#error not both\n#endif\n#ifdef THREE\nint three;\n#endif\n"
                   "#ifndef LEVEL\n#define LEVEL 1\n#endif\n#if LEVEL == 3\nint l3;\n#endif\n#if LEVEL == 4\nint l4;\n#endif\n#ifdef BROKEN\nint broken = nothing;\n#endif\n#ifdef IN_HEADER\nint in_header;\n#endif\n"
                   "#ifdef CARELESS\nstatic int careless(void) { int unused; return 0; }\nint (*p)(void) = careless;\n#endif\n#ifdef WITHOUT_B\nint c;\n#endif\nint y;\n");
    b.write("b.c", "#include \"conf.h\"\nint f(struct s* x) { return x->b; }\n");
    b.database("build", {"a.c", "b.c"}, "-x c"); // Clang warns about C in a C++ compiler otherwise
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    auto o = b.run({"plan", "one.rsu.json", "-p", "build", "--json", "plan.json"});
    CHECK(o.code == 1);
    CHECK(o.has("DOES") == false && o.has("BROKEN  does not compile"));
    CHECK(o.has("CARELESS  breaks the build: a.c:30: unused variable 'unused'")); // -Wall -Werror
    CHECK(o.has("WITHOUT_B  breaks the build: b.c:2: "));                       // the other file
    CHECK(o.has("change conf.h:1  #define IN_HEADER 1"));
    CHECK(o.has("3 more jobs would build 6 of 9 branches that no job builds"));
    std::string text;
    CHECK(read_file(slashes(b.dir / "plan.json"), text));
    const Json j = Json::parse(text);
    CHECK(j["jobs"].items.size() == 3 && j["left"].items.size() == 3);
    std::string all;
    std::vector<std::string> records = {"report", "one.rsu.json"};
    for (auto& x : j["jobs"].items) {
        const std::string flags = x["flags"].str, name = x["name"].str;
        all += flags + "\n";
        CHECK((flags.find("-DONE") != flags.npos) + (flags.find("-DTHREE") != flags.npos) < 2);
        if (!x["changes"].items.empty())
            continue;
        b.database("more", {"a.c", "b.c"}, "-x c " + flags); // the job, as somebody would add it
        CHECK(run_process({"sh", "-c", std::string(CXX) + " -x c -Wall -Werror -fsyntax-only " + flags + " a.c b.c"}, slashes(b.dir), [](std::string_view) {}).status == 0);
        CHECK(b.run({"record", "--job", name, "-p", "more"}).code == 0);
        records.push_back(name + ".rsu.json");
    }
    CHECK(records.size() == 4);
    for (const char* w : {"-DONE", "-DTWO", "-DTHREE", "-DLEVEL=3", "-DLEVEL=4", "-DIN_HEADER"})
        CHECK(all.find(w) != all.npos);
    CHECK(b.run(records).has("4 options never built")); // the three that are left and the one in the header
    CHECK(b.run({"plan", "one.rsu.json", "-p", "build", "--option", "TWO"}).has("1 more job would build 1 of"));
    CHECK(b.run({"plan", "one.rsu.json", "-p", "build", "--json", "a.c"}).code == 2);
    CHECK(b.run({"plan", "one.rsu.json", "-p", "build", "--expect", "2"}).code == 2);

    Sandbox c;
    c.write("a.c", "int y;\n");
    c.database("build", {"a.c"}, "");
    CHECK(c.run({"record", "--job", "one", "-p", "build"}).code == 0);
    o = c.run({"plan", "one.rsu.json", "-p", "build"});
    CHECK(o.code == 0 && o.has("no job is missing"));

    // NO_ZIP shuts FAST_ZIP out, in a file that has no branch of its own for NO_ZIP
    Sandbox d;
    d.write("zip.c", "#ifndef NO_ZIP\nint zip;\n#ifdef FAST_ZIP\nint fast;\n#endif\n#endif\nint z;\n");
    d.write("main.c", "#ifdef NO_ZIP\nint none;\n#endif\nint m;\n");
    d.database("build", {"zip.c", "main.c"}, "");
    CHECK(d.run({"record", "--job", "one", "-p", "build"}).code == 0);
    o = d.run({"plan", "one.rsu.json", "-p", "build"});
    CHECK(o.code == 1 && o.has("2 more jobs would build 2 of 2 branches") && !o.has("in none of them"));
}

// What compilers and their helpers leave behind when nobody stops them.
static void test_leaves_nothing()
{
    Sandbox b;
    b.write("a.c", "#ifdef OPT\nint x;\n#endif\nint y;\n");
    auto both = [&](const std::string& before) { // as the shell starts it
        return run_process({"sh", "-c", before + " \"$0\" record --job one -p build && " + before + " \"$0\" try one.rsu.json -p build", TOOL}, slashes(b.dir), [](std::string_view) {}).status;
    };
    // a cache writes into the home folder, or stays behind as a server
    for (const char* name : {"ccache", "sccache", "distcc", "buildcache", "icecc"}) {
        script(b, name, "echo x > " + slashes(b.dir / "launched") + "\nexec \"$@\"\n");
        one_command(b, {slashes(b.dir / name), CXX, "-c", "../a.c"});
        CHECK(both("") == 0);
        CHECK(!fs::exists(b.dir / "launched"));
        one_command(b, {"env", "X=1", slashes(b.dir / name), CXX, "-c", "../a.c"});
        CHECK(both("") == 0);
        CHECK(!fs::exists(b.dir / "launched"));
        fs::remove(b.dir / "launched");
    }
    script(b, "masked", "echo \"$CCACHE_DISABLE\" > " + slashes(b.dir / "seen") + "\nexec " CXX " \"$@\"\n"); // g++ can be a link to ccache
    one_command(b, {slashes(b.dir / "masked"), "-c", "../a.c"});
    CHECK(both("") == 0);
    std::string text;
    CHECK(read_file(slashes(b.dir / "seen"), text) && text == "1\n");

    // GCC takes orders to write from the environment
    one_command(b, {CXX, "-c", "../a.c"});
    CHECK(both("DEPENDENCIES_OUTPUT=deps SUNPRO_DEPENDENCIES=deps") == 0);
    CHECK(!fs::exists(b.dir / "build/deps"));

    // a list of commands for each file, from Clang
    one_command(b, {CXX, "-gen-cdb-fragment-path", "fragments", "-c", "../a.c"});
    CHECK(both("") == 0);
    CHECK(!fs::exists(b.dir / "build/fragments"));
    one_command(b, {CXX, "-Xpreprocessor", "-MD", "-Xpreprocessor", "a.d", "-Xpreprocessor", "-DOTHER", "-Xassembler", "-a=a.lst", "-c", "../a.c"});
    CHECK(both("") == 0);
    CHECK(!fs::exists(b.dir / "build/a.d") && !fs::exists(b.dir / "build/a.lst"));

    // a program of that name in the build folder, and a PATH that leads there
    script(b, "build/its-cc", "echo x > ran\nexec " CXX " \"$@\"\n");
    one_command(b, {"its-cc", "-c", "../a.c"});
    CHECK(both("PATH=.::$PATH") == 2);
    CHECK(!fs::exists(b.dir / "build/ran"));
    CHECK(both("PATH=.") == 2); // nothing is left of that one
    CHECK(!fs::exists(b.dir / "build/ran"));
    one_command(b, {"./its-cc", "-c", "../a.c"}); // that one is asked for
    CHECK(both("") == 0);
}

// Interrupted: no compiler goes on, and the copy of the project is gone.
static void test_interrupted()
{
    Sandbox b;
    b.write("a.c", "#include \"conf.h\"\n#ifdef OPT\nint x;\n#endif\nint y;\n");
    b.write("conf.h", "#undef OPT\n");
    fs::create_directories(b.dir / "tmp");
    script(b, "slow", "case \"$PWD $*\" in *$WHEN*) sleep 300 & echo $! > pid.new; mv pid.new pid; wait;; esac\nexec " CXX " \"$@\"\n");
    one_command(b, {slashes(b.dir / "slow"), "-c", "../a.c"});
    auto stopped = [&](const std::string& when, const std::string& command) {
        const std::string tests = "(TMPDIR=\"$PWD/tmp\" WHEN=\"" + when + "\" exec \"$0\" " + command + ") & p=$!; n=0; while [ ! -s build/pid ] && [ $n -lt 200 ]; do sleep 0.1; n=$((n + 1)); done; "
                                  "kill -TERM $p; wait $p; [ $? = 143 ] || exit 3; sleep 0.3; s=$(ps -o stat= -p $(cat build/pid)); rm build/pid; case \"$s\" in ''|Z*) ;; *) exit 4;; esac; [ -z \"$(ls tmp)\" ] || exit 5";
        return run_process({"sh", "-c", tests, TOOL}, slashes(b.dir), [](std::string_view) {}).status;
    };
    CHECK(stopped("-E", "record --job one -p build") == 0);
    CHECK(run_process({"sh", "-c", "WHEN=never \"$0\" record --job one -p build", TOOL}, slashes(b.dir), [](std::string_view) {}).status == 0);
    CHECK(stopped("/rsunbuilt-", "try one.rsu.json -p build") == 0);

    // nobody answers
    patience = 1;
    const auto r = run_process({"sh", "-c", "echo early >&2; sleep 300"}, slashes(b.dir), [](std::string_view) {});
    CHECK(r.status != 0 && r.errors.find("error: no answer") != std::string::npos);
    const auto quiet = run_process({"sh", "-c", "exec >/dev/null 2>&1; sleep 300"}, slashes(b.dir), [](std::string_view) {});
    CHECK(quiet.status != 0);
    patience = 900;
    CHECK(run_process({"sh", "-c", "mkfifo build/pipe"}, slashes(b.dir), [](std::string_view) {}).status == 0);
    one_command(b, {CXX, "@pipe", "-c", "../a.c"});
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 2);
}

// Results go into new files, or into those that the program made itself.
static void test_keeps_files()
{
    Sandbox b;
    const std::string source = "#ifdef OPT\nint x;\n#endif\nint y;\n";
    b.write("a.c", source);
    b.database("build", {"a.c"}, "");
    const std::vector<std::string> record = {"record", "--job", "one", "-p", "build"};
    CHECK(b.run(record).code == 0);
    CHECK(b.run(record).code == 0); // its own file from the last time
    std::string text;
    for (std::vector<std::string> args : {std::vector<std::string>{"record", "--job", "one", "-p", "build", "-o", "a.c"}, {"report", "one.rsu.json", "--json", "a.c"}, {"report", "one.rsu.json", "--write-baseline", "a.c"}}) {
        CHECK(b.run(args).code == 2);
        CHECK(read_file(slashes(b.dir / "a.c"), text) && text == source);
        b.write("a.c", source);
    }
    for (int i = 0; i < 2; ++i) {
        CHECK(b.run({"report", "one.rsu.json", "--json", "r.json"}).code == 1);
        CHECK(b.run({"report", "one.rsu.json", "--write-baseline", "list"}).code == 0);
        b.write("empty.json", "");
        CHECK(b.run({"report", "one.rsu.json", "--json", "empty.json"}).code == 1);
    }
    CHECK(b.run({"report", "one.rsu.json", "--baseline", "/dev/null", "--allow", "/dev/null"}).code == 1); // without the lists in the project
    CHECK(b.run({"report", "one.rsu.json", "--baseline", "/dev/zero"}).code == 2);
    // the sources are not in that folder, so nothing was looked at
    b.write("empty/readme", "");
    CHECK(b.run({"record", "--job", "two", "-p", "build", "--root", "empty"}).code == 2);
    CHECK(b.run({"report", "two.rsu.json", "--root", "empty"}).code == 2);
}

// GitHub takes a line that starts with :: for a command, spaces in front or not.
static void test_no_orders()
{
    Sandbox b;
    const std::string bad = "a\n  ::error::one\r::error::two\n\xc2\xa0::error::three\n##[error]four\x1b[2J.c";
    b.write(bad, "#ifdef OPT\nint x;\n#endif\nint y;\n");
    b.write("build/compile_commands.json", "[{\"directory\": " + json_quote(slashes(b.dir)) + ", \"file\": " + json_quote(bad) + ", \"arguments\": [" + json_quote(CXX) + ", \"-c\", " + json_quote(bad) + "]},"
                                               "{\"directory\": \".\", \"file\": \"b\\n::error::gone.c\", \"arguments\": [\"/no\\n::error::such\", \"-c\"]}]");
    std::string all = b.run({"record", "--job", "one\n::error::job", "-p", "build", "-o", "one.rsu.json"}).text;
    for (std::vector<std::string> args : {std::vector<std::string>{"report", "one.rsu.json", "--github", "--all"}, {"try", "one.rsu.json", "-p", "build"}, {"report", "::error::x"}, {"::error::y"}})
        all += b.run(args).text;
    b.write("one.rsu.json", "{\"format\": 1, \"job\": \"one\", \"commands\": 1, \"files\": {" + json_quote(bad) + ": {\"hash\": \"" + source_hash("#ifdef OPT\nint x;\n#endif\nint y;\n") + "\", \"entered\": []}}, \"macros\": {}, \"complete\": true}");
    all += b.run({"report", "one.rsu.json", "--github", "--all"}).text;
    int warnings = 0;
    std::string line;
    for (char c : all + "\n") {
        if (c != '\n' && c != '\r') {
            line += c;
            continue;
        }
        size_t at = 0;
        while (at < line.size() && (static_cast<unsigned char>(line[at]) <= ' ' || static_cast<unsigned char>(line[at]) >= 0x80))
            ++at;
        if (line.rfind("::warning file=a%0A", 0) == 0 || line.rfind("::error title=rsUnbuilt::", 0) == 0)
            ++warnings;
        else
            CHECK(line.compare(at, 2, "::") != 0 && line.find("##[") == line.npos);
        line.clear();
    }
    CHECK(warnings == 2);
    CHECK(all.find('\x1b') == all.npos && all.find('\r') == all.npos);
}

// A folder in the project that is a link to another one there, and one that leads out of it.
static void test_links()
{
    Sandbox b, other;
    b.write("real/conf.h", "#undef OPT\n");
    b.write("a.c", "#include \"link/conf.h\"\n#ifdef OPT\nint x = nothing;\n#endif\nint y;\n");
    other.write("o.h", "#define OPT 1\n");
    fs::create_symlink("real", b.dir / "link");
    fs::create_symlink(other.dir, b.dir / "out");
    b.database("build", {"a.c"}, "");
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    auto o = b.run({"try", "one.rsu.json", "-p", "build"});
    CHECK(o.code == 1 && o.has("OPT  (-DOPT in a copy of conf.h:1"));
    Mirror m(slashes(b.dir), "");
    CHECK(!m.redefine(slashes(b.dir / "out/o.h"), 1, "OPT", 2)); // that would be the file itself
    std::string text;
    CHECK(read_file(slashes(other.dir / "o.h"), text) && text == "#define OPT 1\n");
    CHECK(read_file(slashes(b.dir / "real/conf.h"), text) && text == "#undef OPT\n");
}

// Names that a script lists in a header, and headers that say that they were read.
static void test_made_by_the_build()
{
    Sandbox b;
    std::string list = "enum names {\n";
    for (int i = 0; i < 300; ++i)
        list += "  SYM__word" + std::to_string(i) + " = " + std::to_string(i) + ",\n";
    b.write("made/id.h", list + "};\n");
    b.write("made/hand.h", "/* the colours, in the order of the wheel */\n" + [] {
        std::string all = "enum colours {\n";
        for (int i = 0; i < 300; ++i)
            all += "  COL__tone" + std::to_string(i) + " = " + std::to_string(i) + ",\n";
        return all + "};\n"; }());
    b.write("emulate.h", "#ifndef EMULATE_H\n#define EMULATE_H\n#define device\nint turn(int);\n#endif\n");
    b.write("kernel.h", "#ifdef EMULATE_H\n#define ON_CPU\n#else\n#ifdef USE_TURN\nint turned = builtin_turn(1);\n#endif\n#endif\n");
    b.write("a.c", "#include \"made/id.h\"\n#include \"made/hand.h\"\n#include \"emulate.h\"\n#include \"kernel.h\"\n"
                   "int first = SYM__word1 + COL__tone1;\n"
                   "#ifdef WITH_MORE\nint second = SYM__other;\n#endif\n"
                   "#ifdef WITH_TONES\nint third = COL__other;\n#endif\n"
                   "#ifdef NOT_YET\nint fourth = nothing;\n#endif\n"
                   "#ifdef DELETEDCODE\nint fifth = nothing;\n#endif\n");
    b.database("build", {"a.c"}, "");
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    auto r = b.run({"report", "one.rsu.json"});
    CHECK(!r.has("NOT_YET") && !r.has("DELETEDCODE") && r.has("not entered, constant condition: 2"));
    auto o = b.run({"try", "one.rsu.json", "-p", "build"});
    CHECK(o.code == 1 && o.has("1 option does not compile"));
    CHECK(o.has("SYM__other: the build generates the names with SYM_"));
    CHECK(o.has("a.c:10: ") && o.has("COL__other"));
    CHECK(o.has("NOT TRIED, no switch was found that leads into the branch: 1\n  USE_TURN"));
}

// The source picks one of several ways, and the last #ifndef is for systems that have none of them.
static void test_last_resort()
{
    CHECK(missing_names("use of unknown builtin '__builtin_gpu_align'").names == std::vector<std::string>{"__builtin_gpu_align"}); // clang
    Sandbox b;
    b.write("a.c", for_here("#if defined(__GNUC__)\n#define LOCK_TYPE int\ntypedef int lock;\n#endif\n"
                   "#ifndef LOCK_TYPE\ntypedef long lock;\n#ifdef __linux__\n#define LOCK_TYPE long\n#else\n#define LOCK_TYPE long long\n#endif\n#endif\n"
                   "#ifndef WITH_CACHE\nint cache = missing;\n#define WITH_CACHE 0\n#endif\nlock l;\n"));
    b.write("CMakeLists.txt", "add_compile_definitions(WITH_CACHE)\n");
    b.database("build", {"a.c"}, "-DWITH_CACHE");
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    auto r = b.run({"report", "one.rsu.json"});
    CHECK(!r.has("LOCK_TYPE") && r.has("not entered, set by the source: 1"));
    CHECK(r.code == 1 && r.has("WITH_CACHE off")); // a build file switches it on
}

// Clang names its own macros only when it is asked, and those of the project are not among them.
static void test_macro_file()
{
    Sandbox b;
    b.write("conf.h", "#ifndef WITH_NET\n#define WITH_NET 0\n#endif\n");
    b.write("a.c", "#if WITH_NET\nint net;\n#endif\nint y;\n");
    one_command(b, {CXX, "-x", "c", "-imacros", "../conf.h", "-c", "../a.c"});
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    const auto r = b.run({"report", "one.rsu.json"});
    CHECK(r.code == 1 && r.has("WITH_NET  1 branch"));
}

// A module of Clang hides the branches of its headers, and it goes into a folder that stays.
static void test_modules()
{
#ifdef __clang__
    Sandbox b;
    b.write("lib/module.modulemap", "module lib { header \"lib.h\" export * }\n");
    b.write("lib/lib.h", "#ifdef IN_LIB\nint in_lib = nothing;\n#endif\nint lib(void);\n");
    b.write("a.c", "#include \"lib/lib.h\"\n#ifdef OPT\nint x;\n#endif\nint y;\n");
    fs::create_directories(b.dir / "tmp");
    one_command(b, {CXX, "-x", "c", "-fmodules", "-fmodules-cache-path=cache", "-c", "../a.c"});
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    CHECK(b.run({"report", "one.rsu.json"}).has("2 options never built"));
    auto o = b.run({"try", "one.rsu.json", "-p", "build"});
    CHECK(o.code == 1 && o.has("lib.h:2: "));
    CHECK(!fs::exists(b.dir / "build/cache"));
    // this one needs them
    b.write("a.c", "@import lib;\n#ifdef OPT\nint x;\n#endif\nint y = sizeof(lib());\n");
    one_command(b, {CXX, "-x", "objective-c", "-fmodules", "-fmodules-cache-path=cache", "-I../lib", "-c", "../a.c"});
    CHECK(run_process({"sh", "-c", "export TMPDIR=\"$PWD/tmp\"; \"$0\" record --job one -p build && \"$0\" try one.rsu.json -p build", TOOL}, slashes(b.dir), [](std::string_view) {}).status == 0);
    CHECK(!fs::exists(b.dir / "build/cache") && fs::is_empty(b.dir / "tmp"));
#endif
}

// kill -9 leaves the copy. The next one that is made takes it away, and nothing else.
static void test_left_behind()
{
    Sandbox b;
    b.write("a.c", "#include \"conf.h\"\n#ifdef OPT\nint x;\n#endif\nint y;\n");
    b.write("conf.h", "#undef OPT\n");
    fs::create_directories(b.dir / "tmp/rsunbuilt-abcdef/keep");
    b.write("tmp/rsunbuilt-abcdeg/.rsunbuilt-lock", "of somebody else\n");
    fs::create_directory_symlink("rsunbuilt-abcdeg", b.dir / "tmp/rsunbuilt-abcdeh");
    script(b, "slow", "case \"$PWD $*\" in *$WHEN*) echo x > pid; sleep 3;; esac\nexec " CXX " \"$@\"\n");
    one_command(b, {slashes(b.dir / "slow"), "-c", "../a.c"});
    const std::string tests = "export TMPDIR=\"$PWD/tmp\"; WHEN=nowhere \"$0\" record --job one -p build || exit 2; "
                              "(WHEN=/rsunbuilt- exec \"$0\" try one.rsu.json -p build) & p=$!; n=0; while [ $(ls tmp | wc -l) -lt 4 ] || [ -z \"$(find tmp -name pid)\" ]; do sleep 0.1; n=$((n + 1)); [ $n -lt 100 ] || exit 3; done; "
                              "c=$(ls tmp | wc -l); WHEN=nowhere \"$0\" try one.rsu.json -p build; [ $(ls tmp | wc -l) = $c ] || exit 4; " // in use
                              "kill -9 $p; WHEN=nowhere \"$0\" try one.rsu.json -p build; [ \"$(echo $(ls tmp))\" = 'rsunbuilt-abcdef rsunbuilt-abcdeg rsunbuilt-abcdeh' ] || exit 5";
    CHECK(run_process({"sh", "-c", tests, TOOL}, slashes(b.dir), [](std::string_view) {}).status == 0);
    CHECK(fs::exists(b.dir / "tmp/rsunbuilt-abcdef/keep") && fs::exists(b.dir / "tmp/rsunbuilt-abcdeg/.rsunbuilt-lock"));
}

// The commit that broke an option, in a repository that is only read.
static void test_since()
{
    Sandbox b;
    std::error_code ec;
    const fs::path repo = b.dir / "repo";
    int day = 10;
    auto git = [&](std::vector<std::string> args) {
        args.insert(args.begin(), {"git", "-c", "user.name=a", "-c", "user.email=a@b.c", "-c", "core.autocrlf=false", "-c", "commit.gpgsign=false"});
        std::string out;
        const auto r = run_process(args, slashes(repo), [&](std::string_view s) { out += s; });
        if (r.status != 0)
            std::cerr << args[9] << ": " << r.errors;
        CHECK(r.status == 0);
        return out;
    };
    auto commit = [&](const std::string& text) {
        const std::string date = "2020-01-" + std::to_string(day++) + "T12:00:00 +0000";
        set_environment_variable("GIT_COMMITTER_DATE", date);
        git({"add", "-A"});
        git({"commit", "-q", "--allow-empty", "-m", text, "--date", date});
        return git({"rev-parse", "HEAD"}).substr(0, 12);
    };
    fs::create_directories(repo);
    git({"init", "-q", "-b", "main", "."});
    b.write("repo/.gitignore", "build/\n");
    b.write("repo/p.h", "struct packet { int size; };\n");
    const std::string a = "#include \"p.h\"\n#include \"made.h\"\nint f(struct packet* p)\n{\n#ifdef WITH_TRACE\n    return p->size;\n#endif\n    return p != 0;\n}\n";
    b.write("repo/old.c", a);
    commit("first");
    git({"mv", "old.c", "a.c"});
    commit("rename the file");
    git({"checkout", "-q", "-b", "side"});
    b.write("repo/p.h", "struct packet { int length; };\n");
    const std::string guilty = commit("call it length");
    b.write("repo/other.txt", "x");
    commit("something else");
    git({"checkout", "-q", "main"});
    b.write("repo/more.txt", "x");
    commit("on main");
    set_environment_variable("GIT_COMMITTER_DATE", "2020-01-20T12:00:00 +0000");
    git({"merge", "-q", "--no-ff", "-m", "merge side", "side"});
    day = 21;
    b.write("repo/a.c", a + "#ifdef WITH_NEW\nint g(struct packet* p) { return p->weight; }\n#endif\n");
    const std::string added = commit("add WITH_NEW");
    b.write("repo/a.c", a + "#ifdef WITH_NEW\nint g(struct packet* p) { return p->weight; }\n#endif\nint last;\n");
    commit("last");
    b.write("repo/build/made.h", "int made;\n");
    b.write("repo/build/compile_commands.json", "[{\"directory\": " + json_quote(slashes(repo / "build")) + ", \"file\": \"../a.c\", \"command\": " + json_quote(std::string(CXX) + " -x c -I. -c ../a.c -o a.o") + "}]");
    // programs of the repository that must not start
    for (const char* hook : {"post-index-change", "post-checkout", "reference-transaction"}) {
        b.write(std::string("repo/.git/hooks/") + hook, "#!/bin/sh\necho x >> " + slashes(b.dir) + "/hook-ran\n");
        fs::permissions(repo / ".git/hooks" / hook, fs::perms::owner_all);
    }
    git({"status"});
    // and in its configuration
    const std::string leave = "echo x >> " + slashes(b.dir) + "/hook-ran; cat";
    b.write("repo/.git/info/attributes", "*.h filter=Some.thing\n*.c filter=other\n");
    git({"config", "filter.Some.thing.smudge", leave});
    git({"config", "filter.Some.thing.required", "true"});
    git({"config", "filter.other.process", leave});
    git({"config", "hook.mine.command", leave});
    git({"config", "hook.mine.event", "post-index-change"});
    fs::remove(b.dir / "hook-ran", ec);

    std::map<std::string, std::string> before, after;
    auto all = [&] {
        std::map<std::string, std::string> out;
        for (auto& e : fs::recursive_directory_iterator(repo))
            if (std::string text; e.is_regular_file() && read_file(slashes(e.path()), text))
                out[slashes(e.path())] = text;
        return out;
    };
    const std::string root = slashes(repo), build = slashes(repo / "build"), record = slashes(b.dir / "one.rsu.json");
    CHECK(b.run({"record", "--job", "one", "-p", build, "--root", root, "-o", record}).code == 0);
    before = all();
    auto r = b.run({"since", record, "-p", build, "--root", root});
    after = all();
    CHECK(before == after);
    CHECK(!fs::exists(b.dir / "hook-ran"));
    CHECK(r.code == 1);
    for (const char* name : {"filter.Some.thing", "filter.other", "hook.mine"})
        git({"config", "--remove-section", name});
    CHECK(r.has("broke with " + guilty + " of 2020-01-12\n    call it length"));
    CHECK(r.has("came with " + added + " of 2020-01-21 and did not compile then"));
    CHECK(r.has("2 options do not compile when switched on alone, 1 of them did before"));
    if (!r.has(guilty) || !r.has(added))
        std::cerr << r.text;

    // broken by something that is not committed
    b.write("repo/p.h", "struct packet { int length, weight; };\n");
    commit("weight");
    b.write("repo/p.h", "struct packet { int length; };\n");
    r = b.run({"since", record, "-p", build, "--root", root, "--option", "WITH_NEW"});
    CHECK(r.code == 1 && r.has("not in the last commit"));

    // a clone without the older commits
    b.write("repo/.git/shallow", git({"rev-parse", "HEAD"}));
    r = b.run({"since", record, "-p", build, "--root", root, "--option", "WITH_TRACE"});
    CHECK(r.code == 1 && r.has("broken at least since") && r.has("fetch-depth"));

    fs::rename(repo / ".git", b.dir / "gone", ec);
    r = b.run({"since", record, "-p", build, "--root", root});
    CHECK(r.code == 2 && r.has("cannot read the history"));
    remove_environment_variable("GIT_COMMITTER_DATE");
}

// As CMake writes it. GCC on Windows goes from a link to the real file when its name is
// shorter, and that of the project is shorter than that of the copy.
static void test_full_names()
{
    Sandbox b;
    b.write("conf.h", "#undef OPT\n#undef DEEP\n");
    b.write("sub/b.h", "#include \"../conf.h\"\n#ifdef DEEP\nint deep = nothing;\n#endif\n");
    b.write("a.c", "#include \"sub/b.h\"\n#ifdef OPT\nint x = nothing;\n#endif\nint y;\n");
    one_command(b, {CXX, "-x", "c", "-c", slashes(b.dir / "a.c")});
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    const auto o = b.run({"try", "one.rsu.json", "-p", "build"});
    CHECK(o.code == 1 && o.has("OPT  (-DOPT in a copy of conf.h:1, entered 1 of 1)") && o.has("DEEP  (-DDEEP in a copy of conf.h:2, entered 1 of 1)"));
    std::string text;
    CHECK(read_file(slashes(b.dir / "conf.h"), text) && text == "#undef OPT\n#undef DEEP\n");
}

// Small things that were wrong before 3.1.0.
static void test_details()
{
    // text
    bool refused = false;
    try {
        Json::parse("\"\\ud800\\u0041\"");
    } catch (const std::exception&) {
        refused = true;
    }
    CHECK(refused && Json::parse("\"\\ud83d\\ude00\"").str == "\xF0\x9F\x98\x80");
    Scan s = scan_source("#if defined(A) /* one\n two */ && defined(B)\nint x;\n#endif\n#if C && \\\n D\nint y;\n#endif\n");
    CHECK(s.branches.size() == 2 && s.branches[0].cond == "defined(A) && defined(B)" && s.branches[1].cond == "C && D");
    CHECK(s.conditions == (std::vector<int>{2, 6}) && s.branches[0].body == 3);
    s = scan_source("int f(int c) { return c == L'\"'; } /* x\n#ifdef A\n\" */\n#ifdef B\nint n = 1'000;\n#endif\n");
    CHECK(s.branches.size() == 1 && s.branches[0].cond == "B");
    s = scan_source("int f(int c) { switch (c) { case'/*': return 1; }\n#ifdef A\nint n = 0xA'BB'CC; /* ' */\n#endif\nreturn'\"';\n}\n");
    CHECK(s.branches.size() == 1 && s.branches[0].cond == "A" && s.branches[0].own.size() == 1 && s.inside.empty());
    CHECK(scan_source("int a;\n# 12 \"x.y\"\nint b;\n").line_directive == 2);
    std::string names;
    for (int k = 0; k < 100; ++k)
        names += "A" + std::to_string(k % 50) + " + defined(A" + std::to_string(k % 40) + ") + ";
    CHECK(identifiers(names).size() == 50 && identifiers(names)[49] == "A49" && identifiers("A B A defined 12 C").size() == 3);
    std::string text;
    CHECK(!read_file(slashes(fs::temp_directory_path()), text));

    { // what compilers print about comments and raw literals, GCC puts a comment in front of a line marker
        Sandbox b;
        const std::string after = "#ifdef WITH_A\nint a;\n#endif\nint end;\n#ifdef WITH_B\nint c;\n#endif\nint d;\n";
        b.write("a.cpp", "/* x */ #if defined(WITH_C)\nint e;\n\n\n\n\n\n\n\n\n\n\n#endif\nint f;\n/* x */ #define WITH_C 1\n");
        b.write("b.cpp", "const char* r = R\"x(\n#if A\n/*\n)x\" R\"( \n)\";\n" + after);
        b.write("d.cpp", "#define WITH_B 1\n" + std::string("const char* r = R\"(\n#define WITH_A 1\n)\";\n") + after);
        b.database("build", {"a.cpp", "b.cpp", "d.cpp"}, "-std=c++11");
        CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
        const Record r = read_record(slashes(b.dir / "one.rsu.json"));
        CHECK(r.files.at("a.cpp").entered.empty() && r.files.at("b.cpp").entered.empty());
        CHECK(r.files.at("d.cpp").entered == (std::set<int>{9}));
    }
    { // the option stands in the second line, and is no name of the code
        Sandbox b;
        b.write("a.c", "#if defined(FIRST) && \\\n    defined(WITH_SECOND)\nint x;\n#endif\nint y;\n");
        b.database("build", {"a.c"}, "-DFIRST");
        CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
        auto o = b.run({"report", "one.rsu.json"});
        CHECK(o.code == 1 && o.has("WITH_SECOND"));
        CHECK(b.run({"report", "one.rsu.json", "--expect", "01"}).code == 1);
        o = b.run({"report", "one.rsu.json", "--expect", "02"});
        CHECK(o.code == 2 && o.has("expected 2 jobs, got 1"));
        CHECK(b.run({"try", "one.rsu.json", "-p", "build", "-j", "5x"}).code == 2);
        fs::create_directories(b.dir / "list");
        CHECK(b.run({"report", "one.rsu.json", "--allow", "list"}).code == 2);
        CHECK(b.run({"report", "one.rsu.json", "--baseline", "list"}).code == 2);

        b.write("empty/compile_commands.json", "[]");
        o = b.run({"try", "one.rsu.json", "-p", "empty"});
        CHECK(o.code == 2 && o.has("no C or C++ command"));
        fs::rename(b.dir / "a.c", b.dir / "a.txt");
        o = b.run({"report", "one.rsu.json"});
        CHECK(o.code == 2 && o.has("none of the files in the records"));
        fs::create_directories(b.dir / "a.c");
        o = b.run({"report", "one.rsu.json"});
        CHECK(o.code == 2 && o.has("names a folder as a file: a.c"));
        b.write("bad.rsu.json", "{\"format\": 1, \"job\": \"x\", \"files\": {\"/etc/passwd\": {\"hash\": \"0\", \"entered\": []}}, \"complete\": true}");
        o = b.run({"report", "bad.rsu.json"});
        CHECK(o.code == 2 && o.has("outside the project"));
    }
    { // THING_MAX is not the definition of THING
        Sandbox b;
        b.write("a.c", "#define THING_MAX THING\n#ifdef OPT\nint x = THING;\n#endif\nint y;\n");
        b.write("CMakeLists.txt", "check_type_size(\"long\" LONG_OK LANGUAGE C)\nadd_compile_definitions(\"TEXT=(a)\" OFFERED=1)\n");
        b.write("b.c", "#if LONG_OK\nint p;\n#endif\n#if OFFERED\nint q;\n#endif\nint r;\n");
        b.database("build", {"a.c", "b.c"}, "");
        CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
        auto o = b.run({"try", "one.rsu.json", "-p", "build"});
        CHECK(o.code == 1 && o.has("uses a name that this project never defines: 1\n  OPT "));
        o = b.run({"report", "one.rsu.json"});
        CHECK(!o.has("LONG_OK") && o.has("declared at CMakeLists.txt:2"));
    }
    { // a text with /* in the line that try changes, and what stands below it
        Sandbox b;
        b.write("c.h", "#undef OPT // src/*\n#define KEEP int\n#undef LONG \\\n  /* one\n two */\n#define LINE __LINE__\n");
        b.write("a.c", "#include \"c.h\"\nKEEP k;\n#ifdef OPT\nint x = nothing;\n#endif\n#ifdef LONG\nint l[LINE == 7 ? 1 : -1];\n#endif\n");
        b.database("build", {"a.c"}, "");
        CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
        const auto o = b.run({"try", "one.rsu.json", "-p", "build"});
        CHECK(o.code == 1 && o.has("  OPT  (-DOPT in a copy of c.h:1, entered 1 of 1)\n    a.c:4: "));
        CHECK(o.has("  LONG  (-DLONG in a copy of c.h:3, entered 1 of 1)"));
        Mirror m(slashes(b.dir), "");
        CHECK(m.redefine(slashes(b.dir / "c.h"), 1, "OPT", 1) && read_file(m.place(slashes(b.dir)) + "/c.h", text) && text.starts_with("#define OPT 1\n#define KEEP"));
        CHECK(m.redefine(slashes(b.dir / "c.h"), 3, "LONG", 1) && read_file(m.place(slashes(b.dir)) + "/c.h", text) && text.find("#define LONG 1\n /*\n two */\n#define LINE") != text.npos);
        // the project in /src, and a library in /usr/src
        const std::string root = slashes(b.dir), copy = m.place(root);
        Command c{root, "a.c", {"gcc", "-I" + root, "-I" + root + "/inc", "-DX=\"" + root + "/a\"", "-I" + root + "-old/x", "-I" + root + "+/x"}, {}, "", Style::Gnu, "", false, {}};
        if (!on_windows)
            c.args.push_back("-I/opt" + root + "/inc");
        const Command in = m.inside(c);
        CHECK(in.dir == copy && in.args[1] == "-I" + copy && in.args[2] == "-I" + copy + "/inc" && in.args[3] == "-DX=\"" + copy + "/a\"");
        for (size_t i = 4; i < c.args.size(); ++i)
            CHECK(in.args[i] == c.args[i]);
    }
    { // the same file with another text, as since has it
        Sandbox b;
        const std::string code = "#define NONE(x)\n#if __COUNTER__ == 0\nint a;\n#endif\n#ifndef Q\nNONE(1)\n#endif\n";
        const Command c{slashes(b.dir), "a.c", {CXX, "-x", "c", "a.c"}, {}, "", Style::Gnu, "", false, {}};
        auto seen = [&](size_t line) {
            const Preprocessed p = preprocess(c, slashes(b.dir), "");
            const auto f = p.files.find("a.c");
            return f != p.files.end() && line < f->second.size() && f->second[line];
        };
        b.write("a.c", code);
        CHECK(seen(6));
        b.write("a.c", "\n\n\n" + code);
        forget_sources();
        CHECK(seen(9));
    }
}

#ifndef _WIN32
// What a run leaves that was ended by force before the lock file was there.
static void test_unused_folders()
{
    Sandbox b;
    b.write("a.c", "#include \"conf.h\"\n#ifdef OPT\nint x;\n#endif\nint y;\n");
    b.write("conf.h", "#undef OPT\n");
    b.database("build", {"a.c"}, "");
    b.write("tmp/rsunbuilt-abcde2/.rsunbuilt-lock.new", "rsunbuilt made");
    b.write("tmp/rsunbuilt-abcde3/keep", "x");
    for (const char* n : {"1", "4"})
        fs::create_directories(b.dir / ("tmp/rsunbuilt-abcde" + std::string(n)));
    for (const char* n : {"1", "2", "3"})
        fs::last_write_time(b.dir / ("tmp/rsunbuilt-abcde" + std::string(n)), fs::file_time_type::clock::now() - std::chrono::hours(2));
    const std::string tests = "export TMPDIR=\"$PWD/tmp\"; \"$0\" record --job one -p build && \"$0\" try one.rsu.json -p build; [ \"$(echo $(ls tmp))\" = 'rsunbuilt-abcde3 rsunbuilt-abcde4' ]";
    CHECK(run_process({"sh", "-c", tests, TOOL}, slashes(b.dir), [](std::string_view) {}).status == 0);
}

// Clang leaves a report among the temporary files when it crashes.
static void test_crashes()
{
    Sandbox b;
    b.write("a.c", "#ifdef OPT\nint x;\n#endif\nint y;\n");
    fs::create_directories(b.dir / "tmp");
    script(b, "my-clang", "echo x > \"${CLANG_CRASH_DIAGNOSTICS_DIR:-$TMPDIR}/a-123.c\" || exit 1\nexec " CXX " \"$@\"\n");
    one_command(b, {slashes(b.dir / "my-clang"), "-x", "c", "-c", "../a.c"});
    const std::string tests = "export TMPDIR=\"$PWD/tmp\"; \"$0\" record --job one -p build && \"$0\" try one.rsu.json -p build; c=$?; ls tmp; [ -z \"$(ls tmp)\" ] && [ $c = 0 ]";
    CHECK(run_process({"sh", "-c", tests, TOOL}, slashes(b.dir), [](std::string_view s) { std::cerr << s; }).status == 0);
}
#endif

int main()
{
    test_json();
    test_split();
    test_scan();
    test_commands();
    test_rule();
    test_run();
    test_indented();
    test_counter();
    test_either();
    test_unclear();
    test_precompiled();
    test_baseline();
    test_conditions();
    test_closed();
    test_try();
    test_arithmetic();
    test_right_command();
    test_try_harder();
    test_not_ours();
    test_not_the_option();
    test_wants_more();
    test_build_next_door();
    test_line_directive();
    test_other_choice();
    test_next_to_the_option();
    test_made_by_the_build();
    test_last_resort();
    test_since();
    test_full_names();
    test_details();
#ifndef _WIN32 // these need a shell, windows_tests.cpp has its own
    test_hostile();
    test_links();
    test_unused_folders();
    test_crashes();
    test_plan();
    test_leaves_nothing();
    test_interrupted();
    test_keeps_files();
    test_no_orders();
    test_macro_file();
    test_modules();
    test_left_behind();
#endif
    if (failed)
        std::cerr << failed << " checks failed\n";
    return failed != 0;
}
