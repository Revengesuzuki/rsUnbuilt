// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
// What only Windows has: cl.exe, clang-cl, its programs, DLLs, links and signals.
#include "mirror.hpp"
#include "msvc.hpp"
#include "record.hpp"
#include "sandbox.hpp"
#include "scan.hpp"
#include "scratch.hpp"
#include "try.hpp"

#include <algorithm>
#include <map>
#include <set>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// This program also plays a compiler, by the name of its file.
static fs::path self()
{
    wchar_t name[1024] = {};
    GetModuleFileNameW(nullptr, name, 1023);
    return name;
}

static int play(const std::string& name)
{
    if (name == "slow-cl.exe" || name == "clang-slow.exe") { // says that it runs and waits
        std::ofstream("started") << "x";
        Sleep(120000);
        return 0;
    }
    if (name == "loader.exe") { // a program that asks for a DLL without a path
        std::ofstream("loaded") << (LoadLibraryW(L"rsu-planted.dll") ? "yes" : "no");
        return 1;
    }
    std::ofstream(self().parent_path() / "planted-ran") << "x"; // cl.exe in a folder of the project
    return 0;
}

static std::string command(const Sandbox& b, const std::string& dir, const std::string& file, const std::string& line)
{
    return "{\"directory\": " + json_quote(slashes(b.dir / dir)) + ", \"file\": " + json_quote(file) + ", \"command\": " + json_quote(line) + "}";
}

static void database(const Sandbox& b, const std::vector<std::string>& files, const std::string& flags, const std::string& compiler)
{
    std::string j = "[";
    for (auto& f : files)
        j += (j.size() > 1 ? "," : "") + command(b, "build", "../" + f, compiler + "  /nologo /W3 /O2 /MD " + flags + " /Zi /FS /Fo" + "x.obj /Fdx.pdb /c ..\\" + f);
    b.write("build/compile_commands.json", j + "]");
}

static std::set<int> entered(const Sandbox& b, const std::string& record, const std::string& file)
{
    const Record r = read_record(slashes(b.dir / record));
    const auto x = r.files.find(file);
    return x == r.files.end() ? std::set<int>{-1} : x->second.entered;
}

static const char* const tricky =
    "#include <stddef.h>\n"            // 1
    "#include \"guard.h\"\n"
    "#include \"once.h\"\n"
    "#define EMPTY(x)\n"
    "#if A == 1\n"                     // 5 entered, only a #define
    "#define ONLY_DEFINE 1\n"
    "#endif\n"
    "#if A == 2\n"                     // 8
    "#define NOT_DEFINED 1\n"
    "#endif\n"
    "#if A\n"                          // 11 entered, only an empty macro
    "EMPTY(1)\n"
    "#endif\n"
    "#ifdef NEVER_C\n"                 // 14
    "EMPTY(2)\n"
    "#endif\n"
    "#ifdef A\n"                       // 17 entered, a header that is not read again
    "#include \"guard.h\"\n"
    "#endif\n"
    "#ifdef A\n"                       // 20 entered, the same with #pragma once
    "#include \"once.h\"\n"
    "#endif\n"
    "#ifdef NEVER_D\n"                 // 23
    "#include \"once.h\"\n"
    "#endif\n"
    "#if defined(A) && \\\n"           // 26 entered
    "    A /* a comment that\n"
    " goes on */\n"
    "int two_lines;\n"
    "#elif B /* another\n"             // 30
    " one */\n"
    "int b;\n"
    "#else\n"                          // 33
    "int c;\n"
    "#endif\n"
    "int f(int a, int b);\n"
    "int g(void) { return f(1,\n"
    "#ifdef A\n"                       // 38 entered, inside a call
    "  2\n"
    "#else\n"
    "  3\n"
    "#endif\n"
    "  ); }\n"
    "#if __LINE__ == 44\n"             // 44 entered, the lines keep their numbers
    "int right_line;\n"
    "#endif\n"
    "#ifdef _MSC_VER\n"                // 47 entered
    "int msc;\n"
    "#endif\n";

static void test_marks(const std::string& compiler, const std::string& name = {})
{
    Sandbox b(name);
    b.write("a.c", tricky);
    b.write("inc dir/guard.h", "#ifndef GUARD_H\n#define GUARD_H\n#ifdef WITH_X\nint x;\n#endif\n#endif\n");
    b.write("inc dir/once.h", "#pragma once\r\n#if A > 0 // yes\r\n#define FROM_ONCE 2\r\n#endif\r\n");
    database(b, {"a.c"}, "-DA=1 /I\"" + (b.dir / "inc dir").string() + "\"", compiler);
    const std::string before = slashes(b.dir);
    auto o = b.run({"record", "--job", "one", "-p", "build"});
    CHECK(o.code == 0);
    if (o.code)
        std::cerr << compiler << ": " << o.text;
    CHECK(entered(b, "one.rsu.json", "a.c") == (std::set<int>{5, 11, 17, 20, 26, 38, 44, 47}));
    for (int l : entered(b, "one.rsu.json", "a.c"))
        std::cerr << l << " ";
    std::cerr << compiler << " " << name << "\n";
    CHECK(entered(b, "one.rsu.json", "inc dir/guard.h") == (std::set<int>{1}));
    CHECK(entered(b, "one.rsu.json", "inc dir/once.h") == (std::set<int>{2}));
    const Record r = read_record(slashes(b.dir / "one.rsu.json"));
    CHECK(r.macros.count("A") && r.macros.at("A") == 4);
    CHECK(r.macros.count("_MSC_VER") && r.macros.at("_MSC_VER") == 1);
    CHECK(r.macros.count("GUARD_H") && r.macros.at("GUARD_H") == 8);
    o = b.run({"report", "one.rsu.json"});
    CHECK(o.code == 1 && o.has("WITH_X") && o.has("NEVER_C") && !o.has("_MSC_VER"));
    CHECK(!fs::exists(b.dir / "build/x.obj") && !fs::exists(b.dir / "build/x.pdb") && !fs::exists(b.dir / "build/vc140.pdb"));
}

static void test_try(const std::string& compiler)
{
    Sandbox b;
    b.write("config.h", "#pragma once\n#undef SPEED\n#ifdef WITH_EXTRA\nstruct extra { int size; };\nint extra_size(struct extra* e);\n#endif\n");
    b.write("a.c", "#include \"config.h\"\n"
                   "struct packet { int length; };\n"
                   "int plain(struct packet* p) { return p->length; }\n"
                   "#ifdef WITH_MEMBER\nint member(struct packet* p) { return p->size; }\n#endif\n"
                   "#ifdef WITH_NAME\nint name(void) { return length_of_all; }\n#endif\n"
                   "#ifdef WITH_CALL\nint call(void) { return plain_missing(0); }\n#endif\n"
                   "#ifdef WITH_TYPE\nstatic packet_type_that_was_renamed value;\n#endif\n"
                   "#ifdef WITH_HEADER\n#include <not_installed_here.h>\n#endif\n"
                   "#ifdef WITH_ERROR\nint error;\n#error choose something else\n#endif\n"
                   "#ifdef WITH_SECOND\nint second(struct extra* e) { return e->size + extra_size(e); }\n#endif\n"
                   "#ifdef WITH_FINE\nint fine(void) { return 1; }\n#endif\n"
                   "#ifdef WITH_GCC\nint gcc(int x) { return __builtin_popcount(x); }\n#endif\n"
                   "#ifdef SPEED\nint fast(struct packet* p) { return p->speed; }\n#endif\n"
                   "#ifdef WITH_LENGTH\nint length(int n) { char a[n]; a[0] = 1; return a[0]; }\n#endif\n"
                   "#ifdef WITH_LABEL\nint label(int n) { if (n) goto end; n = 1; { n = 2;\nend: } return n; }\n#endif\n");
    b.write("b.cpp", "namespace shop {\nstruct Item { int price; };\nint sell(Item);\n}\n"
                     "#ifdef WITH_SPACE\nint space() { return shop::buy(shop::Item()); }\n#endif\n"
                     "#ifdef WITH_METHOD\nint method(shop::Item i) { return i.cost(); }\n#endif\n"
                     "#ifdef WITH_CLASS\nshop::Basket basket;\n#endif\n");
    database(b, {"a.c", "b.cpp"}, "", compiler);
    auto o = b.run({"record", "--job", "one", "-p", "build"});
    CHECK(o.code == 0);
    o = b.run({"try", "one.rsu.json", "-p", "build"});
    std::cerr << compiler << "\n" << o.text;
    CHECK(o.code == 1);
    // the heading above an option
    auto under = [&](const std::string& option) {
        const size_t at = o.text.find("\n  " + option);
        size_t b2 = 0;
        for (size_t p = 0; (p = o.text.find("\n", p)) != o.text.npos && p < at; ++p)
            if (o.text[p + 1] != ' ')
                b2 = p + 1;
        return at == o.text.npos ? std::string("nowhere") : o.text.substr(o.text[0] != ' ' && b2 == 0 ? 0 : b2, 30);
    };
    auto expect = [&](const std::string& option, const std::string& heading) {
        const std::string is = under(option);
        CHECK(is.starts_with(heading));
        if (!is.starts_with(heading))
            std::cerr << option << " is under " << is << "\n";
    };
    expect("WITH_MEMBER", "DOES NOT COMPILE, errors");
    expect("WITH_NAME", "DOES NOT COMPILE, uses");
    expect("WITH_CALL", "DOES NOT COMPILE, uses");
    expect("WITH_TYPE", "DOES NOT COMPILE, uses");
    expect("WITH_HEADER", "asks for something else");
    expect("WITH_ERROR", "asks for something else");
    expect("WITH_SECOND", "needs a second option");
    expect("WITH_FINE", "compiles");
    expect("SPEED", "DOES NOT COMPILE, errors");
    expect("WITH_SPACE", "DOES NOT COMPILE");
    expect("WITH_METHOD", "DOES NOT COMPILE, errors");
    expect("WITH_CLASS", "DOES NOT COMPILE");
    if (style_of(compiler) == Style::Cl)
        for (const char* option : {"WITH_GCC", "WITH_LENGTH"})
            expect(option, "written for another");
    if (style_of(compiler) == Style::Cl)
        expect("WITH_LABEL", "asks for something else"); // C23
    CHECK(o.has("in a copy of config.h:2"));
    CHECK(o.has("a.c:5: "));
    std::string text;
    CHECK(read_file(slashes(b.dir / "config.h"), text) && text.find("#undef SPEED\n") != text.npos);

    // the plan uses the warnings of the build
    database(b, {"a.c", "b.cpp"}, "/W4 /WX", compiler);
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    o = b.run({"plan", "one.rsu.json", "-p", "build", "--json", "plan.json"});
    std::cerr << o.text;
    CHECK(o.code == 1 && o.has("extra-1") && o.has("WITH_FINE") && o.has("WITH_MEMBER  does not compile"));
}

// A cl.exe in the build folder must not run, and no DLL from there be loaded.
static void test_planted()
{
    Sandbox b, path;
    b.write("a.c", "#ifdef X\nint x;\n#endif\nint a;\n");
    fs::create_directories(b.dir / "build");
    for (const char* name : {"build/cl.exe", "build/cl", "cl.exe", "build/c1.dll"})
        fs::copy_file(self(), b.dir / name);
    database(b, {"a.c"}, "", "cl");
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    CHECK(!fs::exists(b.dir / "build/planted-ran") && !fs::exists(b.dir / "planted-ran"));
    CHECK(entered(b, "one.rsu.json", "a.c").empty());

    const char* old = std::getenv("PATH");
    const std::string before = old ? old : "";
    set_environment_variable("PATH", ".;" + before); // the folder of the command
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    CHECK(!fs::exists(b.dir / "build/planted-ran") && !fs::exists(b.dir / "planted-ran"));

    // What the next program loads is no matter for this test, so the rest of the PATH stays.
    fs::copy_file(self(), path.dir / "loader.exe");
    wchar_t system[MAX_PATH] = {};
    GetSystemDirectoryW(system, MAX_PATH);
    fs::copy_file(fs::path(system) / "version.dll", b.dir / "build/rsu-planted.dll");
    // As it is started otherwise, with the folder of the command as the current one.
    PROCESS_INFORMATION child{};
    STARTUPINFOW how{};
    how.cb = sizeof how;
    CHECK(CreateProcessW((path.dir / "loader.exe").c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, (b.dir / "build").c_str(), &how, &child));
    WaitForSingleObject(child.hProcess, 20000);
    std::string text;
    CHECK(read_file(slashes(b.dir / "build/loaded"), text) && text == "yes"); // so the DLL is a good one
    fs::remove(b.dir / "build/loaded");
    text.clear();
    set_environment_variable("PATH", ".;" + slashes(path.dir) + ";" + before);
    database(b, {"a.c"}, "", "loader.exe");
    b.run({"record", "--job", "two", "-p", "build"});
    set_environment_variable("PATH", before);
    CHECK(read_file(slashes(b.dir / "build/loaded"), text) && text == "no");
    if (text != "no")
        std::cerr << "a DLL from the build folder: " << (text.empty() ? "the program did not run" : text) << "\n";
    // a relative program is one of the project's own, as in a build
    CHECK(run_process({"../nothing/cl.exe"}, slashes(b.dir / "build"), [](std::string_view) {}).status == 127);
}

static std::map<std::string, std::string> all_files(const fs::path& dir)
{
    std::map<std::string, std::string> out;
    for (auto& e : fs::recursive_directory_iterator(dir)) {
        std::string text;
        if (e.is_regular_file())
            read_file(slashes(e.path()), text);
        const auto t = fs::last_write_time(e.path()).time_since_epoch().count();
        out[slashes(e.path())] = e.is_directory() ? "folder" : source_hash(text) + " " + std::to_string(t);
    }
    return out;
}

static void test_leaves_nothing(const std::string& compiler)
{
    Sandbox b, temp;
    b.write("a.c", "#include \"config.h\"\n#ifdef X\nint x = missing;\n#endif\n#ifdef LEVEL\nint y;\n#endif\nint a;\n");
    b.write("config.h", "#undef LEVEL\n");
    b.write(".git/config", "x");
    b.write("build/readonly.h", "#ifdef Z\nint z;\n#endif\n");
    SetFileAttributesW((b.dir / "build/readonly.h").c_str(), FILE_ATTRIBUTE_READONLY);
    SetFileAttributesW((b.dir / "config.h").c_str(), FILE_ATTRIBUTE_READONLY);
    database(b, {"a.c"}, "/MP /showIncludes /FAs /Faa.asm /FR /Fpx.pch /doc /analyze /sourceDependencies a.json /experimental:log x", compiler);
    const char* t = std::getenv("TEMP");
    const std::string old = t ? t : "";
    set_environment_variable("TEMP", temp.dir.string());
    set_environment_variable("TMP", temp.dir.string());
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    const auto before = all_files(b.dir);
    CHECK(b.run({"record", "--job", "two", "-p", "build", "-o", slashes(temp.dir / "two.rsu.json")}).code == 0);
    CHECK(b.run({"try", "one.rsu.json", "-p", "build"}).code == 1);
    CHECK(b.run({"plan", "one.rsu.json", "-p", "build"}).code == 1);
    set_environment_variable("TEMP", old);
    set_environment_variable("TMP", old);
    CHECK(all_files(b.dir) == before);
    fs::remove(temp.dir / "two.rsu.json");
    CHECK(fs::is_empty(temp.dir));
    for (auto& e : fs::recursive_directory_iterator(temp.dir))
        std::cerr << "left: " << slashes(e.path()) << "\n";
    for (const char* f : {"build/readonly.h", "config.h"})
        SetFileAttributesW((b.dir / f).c_str(), FILE_ATTRIBUTE_NORMAL);
}

// What a source file or the environment can ask for, and rarer options.
static void test_writers()
{
    Sandbox b;
    b.write("a.cpp", "#ifdef X\nint x;\n#endif\n#ifdef FROM_CL\nint c;\n#endif\n#ifdef FROM_CL_TOO\nint d;\n#endif\nint a;\n");
    b.write("import.cpp", "#import <stdole2.tlb>\n#ifdef X\nint x;\n#endif\nint a;\n");
    b.write("module.cpp", "module;\n#ifdef X\nint x;\n#endif\nexport module m;\nexport int a() { return 1; }\n");
    b.write("ixx.ixx", "module;\n#ifdef X\nint x;\n#endif\nexport module m;\n");
    b.write("h.h", "#ifdef X\nint x;\n#endif\nint h();\n");
    fs::create_directories(b.dir / "build");
    for (const char* line : {"a.cpp", "/std:c++20 /EHsc import.cpp", "/std:c++20 /interface /TP module.cpp", "/std:c++20 /internalPartition a.cpp", "/std:c++20 /exportHeader h.h", "/Fx a.cpp", "/Gm- /GL a.cpp",
                             "/sarifOutput a.sarif a.cpp", "/sarifOutput:a.sarif a.cpp", "/Fia.i a.cpp", "/clr:pure a.cpp", "/clr a.cpp", "/ZW a.cpp", "/d1reportAllClassLayout a.cpp",
                             "/P a.cpp", "/P /Fi:a.i a.cpp", "/doc a.cpp", "/docout.xml a.cpp", "/FR a.cpp", "/FR:out.sbr a.cpp", "/Fr a.cpp", "/Fm a.cpp", "/FA /Fa a.cpp", "/FAcs a.cpp",
                             "/Zi /Fdout.pdb a.cpp", "/ZI /Gm a.cpp", "/Zi /FS a.cpp", "/Fe:a.exe a.cpp", "/Fo:out.obj a.cpp", "/Foout\\ a.cpp", "/Fo: out.obj a.cpp",
                             "/YcC:/none/h.h a.cpp", "/Ych.h /FIh.h /I.. a.cpp", "/Ych.h /Fpout.pch /FIh.h /I.. a.cpp", "/Yc a.cpp", "/YX a.cpp", "/analyze a.cpp", "/analyze:log out.xml a.cpp",
                             "/analyze:autolog a.cpp", "/analyze:log:format:sarif /analyze:log out.sarif a.cpp", "/sourceDependencies out.json a.cpp", "/sourceDependencies:directives out.json a.cpp",
                             "/std:c++20 /scanDependencies out.json a.cpp", "/experimental:log out a.cpp", "/experimental:logout a.cpp", "/std:c++20 /ifcOutput out.ifc /interface /TP module.cpp",
                             "/std:c++20 /ifcOnly /interface /TP module.cpp", "/std:c++20 /interface /TPmodule.cpp module.cpp", "/std:c++20 /exportHeader /headerName:quote h.h", "/std:c++20 /translateInclude a.cpp",
                             "/GL /LTCG a.cpp", "/fsanitize=address /Zi a.cpp", "/fsanitize-coverage=edge a.cpp", "/dynamicdeopt /Zi a.cpp", "/openmp:llvm a.cpp", "/LD a.cpp", "/MP4 a.cpp", "/Bt+ a.cpp", "/Bv a.cpp",
                             "/d1reportTime a.cpp", "/d2cgsummary a.cpp", "/d1templateStats a.cpp", "/Qpar-report:2 a.cpp", "/showIncludes a.cpp", "/Zg a.cpp", "/Zs a.cpp", "/LN a.cpp", "/kernel a.cpp",
                             "/hotpatch a.cpp", "/guard:cf a.cpp", "/Gh a.cpp", "/FC a.cpp", "/RTC1 a.cpp", "/std:c++20 ixx.ixx"}) {
        std::string name = std::string(line).substr(std::string(line).rfind(' ') + 1), rest = std::string(line).substr(0, std::string(line).size() - name.size());
        b.write("build/compile_commands.json", "[" + command(b, "build", "../" + name, "cl /nologo /c " + rest + "../" + name) + "]");
        b.write("one.rsu.json", "{\n\"format\":");
        b.write("two.rsu.json", "{\n\"format\":");
        const auto before = all_files(b.dir / "build");
        set_environment_variable("CL", "/DFROM_CL#1 /FAs");
        set_environment_variable("_CL_", "/DFROM_CL_TOO /Fa..\\build\\env.asm");
        const auto r = b.run({"record", "--job", "one", "-p", "build"});
        const auto t = b.run({"try", "one.rsu.json", "-p", "build"});
        remove_environment_variable("CL");
        remove_environment_variable("_CL_");
        const auto after = all_files(b.dir / "build");
        CHECK(after == before);
        if (after != before || r.code > 0 || t.code > 0) {
            std::cerr << line << ": " << r.code << " " << t.code << " " << r.text << t.text << "\n";
            for (auto& [f, h] : after)
                if (!before.count(f))
                    std::cerr << "  new: " << f << "\n", fs::remove_all(f);
        }
        if (name == "a.cpp" && rest.empty())
            CHECK(entered(b, "one.rsu.json", "a.cpp") == (std::set<int>{4, 7}));
    }
}

// Links to folders lead out of the copy. Only the link goes away with it.
static void test_links()
{
    Sandbox b, other;
    b.write("a.c", "int a;\n");
    other.write("mine/keep.txt", "keep");
    const auto to = fs::path(other.dir / "mine").make_preferred().string();
    for (auto& [kind, name] : {std::pair("/J", "junction"), std::pair("/D", "link")})
        CHECK(run_process({(fs::path(std::getenv("SystemRoot")) / "System32\\cmd.exe").string(), "/c", "mklink", kind, (b.dir / name).make_preferred().string(), to}, slashes(b.dir), [](std::string_view) {}).status == 0);
    std::string dir;
    {
        Mirror m(slashes(b.dir), "", true);
        dir = m.inside(Command{slashes(b.dir), "", {"cl"}, {}, "", Style::Cl, "", false, {}}).dir;
        CHECK(fs::exists(dir + "/junction/keep.txt") && fs::exists(dir + "/link/keep.txt"));
        SetFileAttributesW(fs::path(dir + "/a.c").c_str(), FILE_ATTRIBUTE_READONLY);
        // a link that a compiler or the project may have left there
        CHECK(run_process({(fs::path(std::getenv("SystemRoot")) / "System32\\cmd.exe").string(), "/c", "mklink", "/J", fs::path(dir + "/late").make_preferred().string(), to}, slashes(b.dir), [](std::string_view) {}).status == 0);
    }
    CHECK(!fs::exists(dir));
    CHECK(fs::exists(other.dir / "mine/keep.txt"));
    for (const char* name : {"junction", "link"})
        CHECK(RemoveDirectoryW((b.dir / name).c_str()));
}

// Without the right to make links the files are copied.
static void test_copies()
{
    Sandbox b;
    b.write("src/a.c", "#include \"a.h\"\nint a;\n");
    b.write("src/a.h", "#define OPT 1\n#if OPT == 2\nint two;\n#endif\n");
    SetFileAttributesW((b.dir / "src/a.h").c_str(), FILE_ATTRIBUTE_READONLY);
    links_allowed = false;
    std::string dir, text;
    {
        Mirror m(slashes(b.dir), "");
        Command c;
        c.dir = slashes(b.dir);
        c.args = {"cl", "/I" + (b.dir / "src").string()};
        c = m.inside(c);
        dir = c.dir;
        CHECK(dir != slashes(b.dir) && c.args[1].starts_with("/I" + dir));
        CHECK(fs::is_regular_file(dir + "/src/a.c") && !fs::is_symlink(dir + "/src/a.c"));
        CHECK(m.redefine(slashes(b.dir / "src/a.h"), 1, "OPT", 2));
        CHECK(read_file(dir + "/src/a.h", text) && text.starts_with("#define OPT 2\n"));
        m.reset();
        CHECK(read_file(dir + "/src/a.h", text) && text.starts_with("#define OPT 1\n"));
    }
    CHECK(!fs::exists(dir));
    links_allowed = true;
    {
        Mirror m(slashes(b.dir), "", true);
        CHECK(read_file(m.inside(Command{slashes(b.dir), "", {"cl"}, {}, "", Style::Cl, "", false, {}}).dir + "/src/a.h", text) && text.find("#pragma rsunbuilt_") != text.npos);
    }
    CHECK(read_file(slashes(b.dir / "src/a.h"), text) && text.starts_with("#define OPT 1\n#if"));
    SetFileAttributesW((b.dir / "src/a.h").c_str(), FILE_ATTRIBUTE_NORMAL);
}

// Ctrl-C and the end by force, while a compiler runs.
static void test_interrupted()
{
    Sandbox b, temp, path;
    b.write("a.c", "#ifdef X\nint x;\n#endif\nint a;\n");
    fs::copy_file(self(), path.dir / "clang-slow.exe");
    fs::create_directories(b.dir / "build");
    // the copy is there for the first command, and the second one waits
    b.write("build/compile_commands.json", "[" + command(b, "build", "../a.c", "cl /c ../a.c") + "," + command(b, "build", "../a.c", slashes(path.dir / "clang-slow.exe") + " -c ../a.c") + "]");
    auto start = [&](PROCESS_INFORMATION& child) {
        fs::remove(b.dir / "build/started");
        STARTUPINFOW how{};
        how.cb = sizeof how;
        std::wstring line = L"\"" + fs::path(TOOL).wstring() + L"\" record --job one -p build -j 2";
        CHECK(CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP, nullptr, b.dir.c_str(), &how, &child));
        for (int k = 0; k < 300 && !fs::exists(b.dir / "build/started"); ++k)
            Sleep(100);
        CHECK(fs::exists(b.dir / "build/started"));
    };
    auto compilers = [&] { // the file of a program that runs cannot be removed
        const fs::path moved = path.dir / "moved.exe";
        std::error_code ec;
        fs::copy_file(path.dir / "clang-slow.exe", moved, fs::copy_options::overwrite_existing, ec);
        for (int k = 0; k < 20; ++k) {
            if (fs::remove(path.dir / "clang-slow.exe", ec)) {
                fs::rename(moved, path.dir / "clang-slow.exe");
                return false;
            }
            Sleep(100);
        }
        return true;
    };
    auto folders = [&](bool right) { // ours, cl.exe leaves files there when it is stopped
        int n = 0;
        std::string all;
        for (auto& e : fs::recursive_directory_iterator(temp.dir)) {
            all += "  " + e.path().string() + "\n";
            n += e.path().parent_path() == temp.dir && e.path().filename().string().starts_with("rsunbuilt-");
        }
        if ((n > 0) != right)
            std::cerr << n << " folders\n" << all;
        return n;
    };
    const char* t = std::getenv("TEMP");
    const std::string old = t ? t : "";
    set_environment_variable("TEMP", temp.dir.string());
    set_environment_variable("TMP", temp.dir.string());
    PROCESS_INFORMATION child{};
    start(child);
    CHECK(folders(true) >= 1); // the copy, and that of a command that still runs
    CHECK(GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, child.dwProcessId));
    CHECK(WaitForSingleObject(child.hProcess, 20000) == WAIT_OBJECT_0);
    CHECK(folders(false) == 0);
    CHECK(!compilers());
    CHECK(!fs::exists(b.dir / "one.rsu.json"));

    start(child);
    TerminateProcess(child.hProcess, 9); // the job ends the compiler, the copy stays
    WaitForSingleObject(child.hProcess, 20000);
    CHECK(!compilers());
    CHECK(folders(true) >= 1); // the copy, and that of a command that still runs
    fs::create_directories(temp.dir / "rsunbuilt-abcdef"); // there is no lock file yet, another run may be about to make one
    fs::create_directories(temp.dir / "rsunbuilt-abcdeg/keep"); // old, but not empty
    fs::create_directories(temp.dir / "rsunbuilt-abcdeh"); // and this one is left over
    for (const char* n : {"rsunbuilt-abcdeg", "rsunbuilt-abcdeh"}) {
        const HANDLE h = CreateFileW((temp.dir / n).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        const FILETIME then{0, 30000000}; // the year 2010
        CHECK(SetFileTime(h, nullptr, nullptr, &then));
        CloseHandle(h);
    }
    database(b, {"a.c"}, "", "cl");
    CHECK(b.run({"record", "--job", "one", "-p", "build"}).code == 0);
    CHECK(fs::exists(temp.dir / "rsunbuilt-abcdef"));
    CHECK(fs::exists(temp.dir / "rsunbuilt-abcdeg/keep") && !fs::exists(temp.dir / "rsunbuilt-abcdeh"));
    fs::remove(temp.dir / "rsunbuilt-abcdef");
    fs::remove_all(temp.dir / "rsunbuilt-abcdeg");
    // the end can come between a folder and its lock file; such an empty one goes away after an hour
    std::error_code ec;
    for (auto& e : fs::directory_iterator(temp.dir))
        if (fs::is_empty(e.path(), ec))
            fs::remove(e.path(), ec);
    CHECK(folders(false) == 0);
    set_environment_variable("TEMP", old);
    set_environment_variable("TMP", old);
}

// Broken, large and hostile input. The exit code is 0, 1 or 2, and nothing hangs.
static void test_hostile()
{
    auto fine = [](const Sandbox::Out& o) { return o.code >= 0 && o.code <= 2; };
    Sandbox b, other;
    const std::string cl = "cl /nologo /c a.c";
    b.write("a.c", "#ifdef X\nint x;\n#endif\nint a;\n");
    for (const std::string& text : {std::string(), std::string("["), std::string("{}"), std::string("[1]"), std::string("[{}]"), std::string(100000, '['), std::string("[{\"file\": \"a.c\"}]"),
                                    "[" + command(b, "", "a.c", "") + "]", "[" + command(b, "", "a.c", "\"") + "]", "[" + command(b, "not there", "a.c", cl) + "]",
                                    "[" + command(b, "", "a.c", "cl @a.rsp") + "]", "[" + command(b, "", "a.c", "cl /c a.c " + std::string(40000, 'x')) + "]"}) {
        b.write("a.rsp", "@a.rsp @a.rsp /c a.c");
        b.write("build/compile_commands.json", text);
        const auto o = b.run({"record", "--job", "bad", "-p", "build"});
        CHECK(o.code == 2);
        if (o.code != 2)
            std::cerr << o.code << " for " << text.substr(0, 200) << "\n" << o.text;
    }
    for (const char* name : {"C:/Windows/win.ini", "C:a.c", "//localhost/c$/a.c", "\\\\\\\\localhost\\\\c$\\\\a.c", "../a.c", "..\\\\a.c", "CON", "COM1", "x/NUL", "a.c:hidden"}) {
        b.write("bad.rsu.json", std::string("{\"format\": 1, \"job\": \"a\", \"commands\": 1, \"files\": {\"") + name + "\": {\"hash\": \"1\", \"entered\": [1]}}, \"macros\": {}, \"complete\": true}");
        CHECK(fine(b.run({"report", "bad.rsu.json"})));
    }

    // what sources can hold
    b.write("empty.c", "");
    b.write("zero.c", std::string("#ifdef X\nint x;\0\n#endif\nint z;\n", 33));
    b.write("line.c", "#ifdef X\nint x;\n#endif\nint l; /*" + std::string(20000000, ' ') + "*/");
    std::string deep, many = "#if 0\n";
    for (int i = 0; i < 100; ++i)
        deep += "#ifdef D" + std::to_string(i) + "\n";
    deep += "int x;\n";
    for (int i = 0; i < 2000; ++i)
        many += "#elif defined(M" + std::to_string(i) + ")\nint m;\n";
    for (int i = 0; i < 100; ++i)
        deep += "#endif\n";
    b.write("deep.c", deep + "int d;\n");
    b.write("many.c", many + "#endif\nint m;\n");
    std::string wide = "\xFF\xFE";
    for (char c : std::string("#ifdef WIDE\r\nint w = missing;\r\n#endif\r\nint u;\r\n"))
        (wide += c) += '\0';
    b.write("wide.c", wide);
    b.write("mark.c", "\xEF\xBB\xBF#ifdef MARK\nint k;\n#endif\nint n;\n");
    // a junction to itself and one that leads out of the project
    other.write("out.h", "#ifdef OUTSIDE\nint o;\n#endif\n");
    b.write("join.c", "#include \"loop/loop/out/out.h\"\nint j;\n");
    for (auto& [name, to] : {std::pair("loop", b.dir), std::pair("out", other.dir)})
        CHECK(run_process({(fs::path(std::getenv("SystemRoot")) / "System32\\cmd.exe").string(), "/c", "mklink", "/J", (b.dir / name).make_preferred().string(), fs::path(to).make_preferred().string()}, slashes(b.dir), [](std::string_view) {}).status == 0);
    const auto outside = all_files(other.dir);
    std::string all = "[";
    for (const char* f : {"empty.c", "zero.c", "line.c", "deep.c", "many.c", "wide.c", "mark.c", "join.c"})
        all += (all.size() > 1 ? "," : "") + command(b, "", f, std::string("cl /nologo /c ") + f);
    b.write("build/compile_commands.json", all + "]");
    auto o = b.run({"record", "--job", "one", "-p", "build"});
    CHECK(o.code == 0);
    if (o.code)
        std::cerr << o.text;
    auto holds = [&](int code, std::initializer_list<const char*> parts) {
        CHECK(o.code == code);
        for (const char* part : parts)
            if (!o.has(part)) {
                std::cerr << "no \"" << part << "\" in the answer\n";
                ++failed;
            }
    };
    o = b.run({"report", "one.rsu.json"});
    holds(1, {"WIDE  1 branch", "MARK  1 branch", "M7  1 branch", "D0  1 branch"});
    CHECK(!o.has("OUTSIDE"));
    o = b.run({"try", "one.rsu.json", "-p", "build", "--option", "WIDE", "--option", "MARK", "--option", "X"});
    // cl.exe takes the zero byte for the end of the file, so zero.c is broken without any option
    CHECK(run_process({"cl", "/nologo", "/Zs", "zero.c"}, slashes(b.dir), [](std::string_view) {}).status != 0);
    holds(2, {"wide.c:2: ", "MARK  (-DMARK, entered 1 of 1)", "zero.c: "});
    CHECK(all_files(other.dir) == outside);
    for (const char* name : {"loop", "out"}) // the junction only
        CHECK(RemoveDirectoryW((b.dir / name).c_str()));
    CHECK(fs::exists(other.dir / "out.h"));
}

static void test_texts()
{
    CHECK(gnu_words("C1188: '#warning' requires '/std:clatest' or later", "").starts_with("#error"));
    CHECK(split_windows(R"(C:\x\cl.exe  /DA=\"x\" "/IC:\a b\\" /DB="1 2" "")") == (std::vector<std::string>{"C:\\x\\cl.exe", "/DA=\"x\"", "/IC:\\a b\\", "/DB=1 2", ""}));
    CHECK(gnu_place(R"(C:\x (1)\a.c(12): fatal error C1083: Cannot)") == R"(C:\x (1)\a.c:12:1: fatal error: C1083: Cannot)");
    CHECK(gnu_place("a.c(3,7): note: see declaration of 'p'") == "a.c:3:7: note: see declaration of 'p'");
    CHECK(gnu_place("a.c") == "a.c");
    CHECK(absolute_path("C:/x") && absolute_path("//server/x") && !absolute_path("C:x") && !absolute_path("x") && !absolute_path("/x"));
    CHECK(matches("path/*.h", "path/a/b.h") && matches("a[0-9]?", "a1x") && !matches("a[!0-9]", "a1") && matches("*", "") && !matches("a*b", "ac"));
}

int main(int argc, char** argv)
{
    const std::string name = self().filename().string();
    if (name != "rsu_windows_tests.exe")
        return play(name);
    (void)argc, (void)argv;
    test_texts();
    test_copies();
    test_links();
    test_writers();
    for (const std::string compiler : {"cl", "clang-cl"}) {
        test_marks(compiler);
        test_marks(compiler, " with space");
        test_try(compiler);
        test_leaves_nothing(compiler);
    }
    test_marks("cl", " \xc3\xbc\xc4\x9f"); // the manifest makes such a name possible
    test_planted();
    test_hostile();
    test_interrupted();
    if (failed)
        std::cerr << failed << " checks failed\n";
    return failed != 0;
}
