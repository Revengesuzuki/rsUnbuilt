# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Revengesuzuki
#
# python3 tests/hostile.py build/rsunbuilt [group]
#
# Gives the program broken, huge and hostile input. It may end with 0, 1 or 2 and may
# write the record it was asked for. Everything else in the folder has to stay as it was.
# CC picks the compiler. On Windows that has to be GCC or Clang, what Windows does not have is left out.
import tempfile, os, sys, json, subprocess, shutil, hashlib, random, signal, stat, time

try:
    import resource
except ImportError:  # Windows
    resource = None

T = os.path.abspath(sys.argv[1])
flt = sys.argv[2] if len(sys.argv) > 2 else ""
WINDOWS = os.name == "nt"
W = os.path.realpath(tempfile.mkdtemp(prefix="rsu-hostile-")).replace("\\", "/") + "/w"
bad = 0
n = 0
said = ""  # by the last run
CC = os.environ.get("CC", "gcc")
SRC = """#include <stdio.h>
#include "conf.h"
struct packet { int length; };
#ifdef WITH_TRACE
int trace(struct packet *p) { return p->size; }
#endif
#if LEVEL == 3
int three(void) { return 3; }
#endif
int main(void) { return 0; }
"""
CONF = "#define LEVEL 1\n#undef WITH_TRACE\n"


def open(path, mode="r", builtin=open):  # the same bytes on every system
    return builtin(path, mode) if "b" in mode else builtin(path, mode, encoding="utf-8", newline="")


def remove(path):  # git makes its files read-only, and Windows keeps those
    if os.path.isdir(path) and not os.path.islink(path):
        for r, ds, fs in os.walk(path):
            for f in ds + fs:
                if not os.path.islink(f"{r}/{f}"):
                    os.chmod(f"{r}/{f}", 0o700)
        shutil.rmtree(path)
    elif os.path.lexists(path):
        if WINDOWS and not os.path.islink(path):
            os.chmod(path, 0o700)
        os.rmdir(path) if WINDOWS and os.path.islink(path) and os.path.isdir(path) else os.remove(path)


def writable(path, yes):
    for r, ds, fs in os.walk(path):
        for f in [r] + [f"{r}/{f}" for f in fs]:
            if not os.path.islink(f):
                m = stat.S_IMODE(os.stat(f).st_mode)
                os.chmod(f, m | 0o200 if yes else m & 0o555)


def environment():
    return dict(os.environ, TMPDIR=f"{W}/tmp", **({"TEMP": f"{W}/tmp", "TMP": f"{W}/tmp"} if WINDOWS else {}))


def tree(d):
    o = {}
    for r, ds, fs in os.walk(d):
        for f in fs + ds:
            p = os.path.join(r, f).replace("\\", "/")
            o[p] = (
                os.readlink(p)
                if os.path.islink(p)
                else (
                    "dir"
                    if os.path.isdir(p)
                    else "x" if not os.path.isfile(p) else hashlib.md5(open(p, "rb").read()).hexdigest() + str(os.stat(p).st_mode)
                )
            )
    return o


def fresh():
    remove(W)
    for d in ("proj/src", "proj/build", "out", "tmp", "outside", "rec"):
        os.makedirs(f"{W}/{d}")
    open(f"{W}/proj/src/net.c", "w").write(SRC)
    open(f"{W}/proj/src/conf.h", "w").write(CONF)
    open(f"{W}/outside/precious.h", "w").write("#define LEVEL 1\nint precious;\n")
    db([{"directory": f"{W}/proj/build", "file": f"{W}/proj/src/net.c", "arguments": [CC, "-c", f"{W}/proj/src/net.c", "-o", "net.o"]}])


def db(x, raw=None):
    open(f"{W}/proj/build/compile_commands.json", "wb").write(raw if raw is not None else json.dumps(x).encode())


def address_space(size):
    try:
        resource.setrlimit(resource.RLIMIT_AS, (size, size))
    except (ValueError, OSError):  # macOS has no such limit
        pass


def lim():
    address_space(4 << 30)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(name, args, want=None, secs=60, extra=(), pre=lim):
    global bad, n, said
    if WINDOWS:
        if pre is not lim:
            return print("left out on Windows:", name)
        pre = None
    n += 1
    a = tree(W)
    t = time.time()
    try:
        p = subprocess.run([T] + args, cwd=f"{W}/proj", capture_output=True, timeout=secs, env=environment(), preexec_fn=pre)
        rc = p.returncode
        out = (p.stdout + p.stderr).decode(errors="replace")
    except subprocess.TimeoutExpired:
        rc = "TIMEOUT"
        out = ""
    said = out
    b = tree(W)
    ch = [k for k in set(a) | set(b) if a.get(k) != b.get(k) and k != f"{W}/out/r.rsu.json"]
    ch = [k for k in ch if k in b or not k.startswith(f"{W}/tmp/rsunbuilt-")]  # what a run that was ended by force had left is taken away
    ok = rc in (0, 1, 2) and not ch and (want is None or rc == want)
    bad += not ok
    if not ok or os.environ.get("V"):
        print(
            "ok  " if ok else "FAIL",
            name,
            "rc",
            rc,
            "want",
            want,
            "%.1fs" % (time.time() - t),
            "changed",
            ch[:4],
            "|",
            out[-300:].replace("\n", " ~ "),
        )
    if args[:1] == ["try"]:
        run(name + ", plan", ["plan"] + args[1:], None, secs * 2, pre=pre or lim)
    return rc


REC = ["record", "--job", "j", "-p", "build", "--root", ".", "-o", "../out/r.rsu.json"]
RPT = ["report", "../out/r.rsu.json"]
TRY = ["try", "../out/r.rsu.json", "-p", "build"]
cases = []


def case(f):
    cases.append(f)
    return f


@case
def plain():
    fresh()
    run("plain record", REC, 0)
    run("plain report", RPT, 1)
    run("plain try", TRY, 1)


@case
def database():
    B = f"{W}/proj/build"
    S = f"{W}/proj/src/net.c"
    raws = {
        "empty": b"",
        "spaces": b"  ",
        "null": b"null",
        "object": b"{}",
        "list": b"[]",
        "cut": b'[{"file": "x", "comm',
        "garbage": os.urandom(5000),
        "nest": b"[" * 100000,
        "nestobj": b'{"a":' * 100000,
        "num": b"[1e999,-1,3]",
        "nul": b'[{"file":"a\\u0000b.c","command":"gcc -c a.c"}]',
        "surrogate": b'[{"file":"\\ud800\\ud800","command":"\\udfff"}]',
    }
    for k, v in raws.items():
        fresh()
        db(0, v)
        run("db " + k, REC, 2)
    ent = {
        "nocommand": {"file": S},
        "emptycommand": {"file": S, "command": "", "directory": B},
        "emptyargs": {"file": S, "arguments": []},
        "numbers": {"file": 3, "arguments": [1, 2], "directory": []},
        "noprogram": {"file": S, "command": "/nonexistent/gcc -c x.c", "directory": B},
        "dirgone": {"file": S, "command": "gcc -c x.c", "directory": "/nonexistent/dir"},
        "filegone": {"file": "gone.c", "command": "gcc -c gone.c", "directory": B},
        "emptyprogram": {"file": S, "arguments": ["", "-c", S], "directory": B},
        "dirprogram": {"file": S, "arguments": ["/tmp", S], "directory": B},
        "quote": {"file": S, "command": "gcc -c 'unfinished", "directory": B},
        "emptyrsp": {"file": S, "command": "@empty.rsp", "directory": B},
        "selfrsp": {"file": S, "command": "gcc @self.rsp", "directory": B},
        "bomb": {"file": S, "command": "gcc @bomb.rsp", "directory": B},
        "zero": {"file": S, "command": "gcc @/dev/zero", "directory": B},
        "rspdir": {"file": S, "command": "gcc @/tmp", "directory": B},
        "fifo": {"file": S, "command": "gcc @pipe", "directory": B},
        "arch": {"file": S, "arguments": [CC, "-arch"], "directory": B},
        "lastO": {"file": S, "arguments": [CC, "-c", S, "-o"], "directory": B},
        "dash": {"file": S, "arguments": [CC, "-", "-c"], "directory": B},
        "long": {"file": S, "arguments": [CC, "-D" + "X" * 200000, "-c", S], "directory": B},
    }
    for k, v in ent.items():
        fresh()
        open(B + "/empty.rsp", "w")
        open(B + "/self.rsp", "w").write("@self.rsp @self.rsp")
        open(B + "/bomb.rsp", "w").write(" ".join(["@bomb.rsp"] * 12))
        if not WINDOWS:
            os.mkfifo(B + "/pipe")
        db([v])
        rc = run("entry " + k, REC, secs=40)
        if os.path.exists(f"{W}/out/r.rsu.json"):
            run("entry " + k + " report", RPT)
            run("entry " + k + " try", TRY)
        else:  # a good record against the bad database
            db([{"directory": B, "file": S, "arguments": [CC, "-c", S, "-o", "net.o"]}])
            run("x", REC, 0)
            db([v])
            run("entry " + k + " try", TRY, secs=40)


@case
def sources():
    big = "\n".join(f"#ifdef OPT_{i}\nint v{i};\n#endif" for i in range(20000))
    S = {
        "empty": b"",
        "nul": b"#ifdef A\n\0\0int x;\0\n#endif\n",
        "noend": b"#ifdef A\nint x;",
        "nostart": b"#endif\n#else\n#elif X\n",
        "comment": b"/* never closed\n#ifdef A\nint x;\n#endif\n",
        "string": b'char *s = "abc\n#ifdef A\nint x;\n#endif\n',
        "raw": b'const char*s=R"(\n#ifdef A\nint x;\n#endif\n',
        "random": os.urandom(20000),
        "latin": b"#ifdef \xe9\xff\nint x;\n#endif\n",
        "crlf": SRC.replace("\n", "\r\n").encode(),
        "cr": SRC.replace("\n", "\r").encode(),
        "line": b"#ifdef A\nint q;\n#endif\n#line 2147483647\nint x;\n",
        "linefile": b'#ifdef A\nint q;\n#endif\n#line 2000000000 "net.c"\nint x;\n',
        "linehuge": b"#ifdef A\nint q;\n#endif\n#line 99999999999999999999\nint x;\n",
        "marker": b'# 4000000000 "' + f"{W}/proj/src/net.c".encode() + b'"\nint x;\n#ifdef A\nint q;\n#endif\n',
        "markerinc": b'# 1 "' + f"{W}/outside/precious.h".encode() + b'" 1\nint x;\n#ifdef A\nint q;\n#endif\n',
        "bangs": b"#if " + b"!" * 200000 + b"A\nint x;\n#endif\n",
        "parens": b"#if " + b"(" * 50000 + b"A" + b")" * 50000 + b"\nint x;\n#endif\n",
        "minus": b"#if " + b"- " * 200000 + b"A\nint x;\n#endif\n",
        "ors": b"#if " + b" || ".join(b"defined(OPT_%d)" % i for i in range(20000)) + b"\nint x;\n#endif\n",
        "ands": b"#if " + b" && ".join(b"defined(OPT_%d)" % i for i in range(20000)) + b"\nint x;\n#endif\n",
        "plus": b"#if " + b"+".join(b"A%d" % i for i in range(30000)) + b"\nint x;\n#endif\n",
        "deep": b"\n".join(b"#ifdef D%d\nint a%d;" % (i, i) for i in range(5000)) + b"\n" + b"#endif\n" * 5000,
        "hollow": b"#ifdef A\n" * 30000 + b"int x;\n" + b"#endif\n" * 30000,
        "chain": b"#if A0\nint a;\n" + b"".join(b"#elif A%d\nint b%d;\n" % (i, i) for i in range(1, 3000)) + b"#endif\n",
        "many": big.encode(),
        "longline": b"int x; /*" + b"a" * 5000000 + b"*/\n#ifdef A\nint q;\n#endif\n",
        "quotes": b'char *s = "' + b"http:/* " * 100000 + b'";\n#ifdef A\nint q;\n#endif\n',
        "continued": b"#define M \\\n" + b" 1 + \\\n" * 100000 + b" 1\n#ifdef A\nint q;\n#endif\n",
        "includeself": b'#include "net.c"\n#ifdef A\nint q;\n#endif\n',
        "include": b'#include "/dev/zero"\n#ifdef A\nint q;\n#endif\n' if os.environ.get("ZERO") else b'#include "/nonexistent"\n',
        "overflow": b"#if 99999999999999999999999 / (X - X) << 900 == -9223372036854775807 - 1\nint q;\n#endif\n#if (-9223372036854775807 - 1) / -1 + Y\nint z;\n#endif\n",
    }
    for k, v in S.items():
        fresh()
        open(f"{W}/proj/src/net.c", "wb").write(v)
        run("source " + k, REC, secs=120)
        if os.path.exists(f"{W}/out/r.rsu.json"):
            run("source " + k + " report", RPT, secs=120)
        if k not in ("many", "deep", "chain", "hollow") and os.path.exists(f"{W}/out/r.rsu.json"):
            run("source " + k + " try", TRY, secs=200)


@case
def records():
    fresh()
    run("rec", REC, 0)
    good = open(f"{W}/out/r.rsu.json").read()
    g = json.loads(good)
    h = g["files"]["src/net.c"]["hash"]
    out = f"{W}/out/r.rsu.json"

    def put(x):
        open(out, "w").write(x if isinstance(x, str) else json.dumps(x))

    for i in range(0, len(good) - 3, 37):
        put(good[:i])
        run(f"cut {i}", RPT, 2)

    def v(**k):
        r = json.loads(good)
        r.update(k)
        return r

    V = {
        "numbers": v(commands=1e300, files={"src/net.c": {"hash": h, "entered": [1e300, -1e300, -5, 0, 2**40]}}),
        "types": v(files=[1, 2], macros=[3]),
        "names": v(files={"": {"hash": h, "entered": []}}),
        "dir": v(files={"src": {"hash": h, "entered": []}}),
        "zero": v(files={"../" * 20 + "dev/zero": {"hash": h, "entered": []}}),
        "abs": v(files={"/etc/passwd": {"hash": h, "entered": []}}),
        "newline": v(job="a\n::error::x", files={"a\nb": {"hash": h, "entered": []}}),
        "future": v(format=2),
        "job": v(job=""),
        "incomplete": v(complete=False),
        "nocommands": v(commands=0, files={}),
        "bigjob": v(job="x" * 1000000),
    }
    for k, x in V.items():
        put(x)
        run("record " + k, RPT, 2 if k in ("zero", "abs", "names", "dir", "future", "incomplete") else None)
        run("record " + k + " try", TRY)
    random.seed(7)
    for i in range(300):
        b = bytearray(good.encode())
        for _ in range(random.choice((1, 1, 3, 20))):
            b[random.randrange(len(b))] = random.randrange(256)
        open(out, "wb").write(b)
        run(f"flip {i}", RPT)
        if i % 10 == 0:
            run(f"flip {i} try", TRY)
    os.remove(out)
    run("gone", RPT, 2)
    run("folder", ["report", "../rec"], 2)
    run("dir as record", ["report", "../src"], 2)


def hsh(t):
    h = 14695981039346656037
    for c in t.encode():
        if c != 13:
            h = ((h ^ c) * 1099511628211) % 2**64
    return "%016x" % h


@case
def escape():
    # a record names a file outside the project; and a linked folder whose files must not be replaced
    for path in ("../outside/precious.h", "../../w/outside/precious.h", "link/precious.h", "src/../../outside/precious.h"):
        fresh()
        P = f"{W}/proj"
        os.symlink(f"{W}/outside", P + "/link")
        text = "#define LEVEL 1\n#undef WITH_TRACE\n#if LEVEL == 3\nint three;\n#endif\n#ifdef WITH_TRACE\nint t = nothing;\n#endif\n"
        open(f"{W}/outside/precious.h", "w").write(text)
        open(P + "/src/net.c", "w").write('#include "../link/precious.h"\nint main(void){return 0;}\n')
        run("escape record", REC, 0)
        r = json.load(open(f"{W}/out/r.rsu.json"))
        r["files"][path] = {"hash": hsh(text), "entered": []}
        json.dump(r, open(f"{W}/out/r.rsu.json", "w"))
        run("escape " + path, TRY)
        run("escape report " + path, RPT)
    # linked folder in the project, as record itself writes it
    fresh()
    P = f"{W}/proj"
    os.makedirs(P + "/real")
    os.symlink("real", P + "/link")
    os.rename(P + "/src/conf.h", P + "/real/conf.h")
    open(P + "/src/net.c", "w").write(SRC.replace('"conf.h"', '"../link/conf.h"'))
    run("linked folder", REC, 0)
    run("linked folder try", TRY, 1)


@case
def writers():
    S = f"{W}/proj/src/net.c"
    B = f"{W}/proj/build"
    F = [
        "-MD",
        "-MMD",
        "-MD -MF dep.d",
        "-Wp,-MD,dep.d",
        "-Wp,-w,-MD,dep.d",
        "-Wp,-MMD,dep.d",
        "-Xpreprocessor -MMD -Xpreprocessor dep.d",
        "-Xpreprocessor -MD -Xpreprocessor dep.d -Xpreprocessor -MP",
        "-save-temps",
        "-save-temps=obj",
        "--save-temps",
        "-fdump-tree-all",
        "-da",
        "-dP",
        "-fopt-info=opt.txt",
        "-fopt-info-vec-all=opt.txt",
        "-fstack-usage",
        "--coverage",
        "-fprofile-arcs -ftest-coverage",
        "-fprofile-generate",
        "-fsave-optimization-record",
        "-foptimization-record-file=o.yaml",
        "-ftime-trace",
        "-ftime-trace=t.json",
        "-fcallgraph-info",
        "-gsplit-dwarf",
        "-g3",
        "-aux-info proto.txt",
        "-fdiagnostics-format=sarif-file",
        "-fdiagnostics-format=json-file",
        "-fmodules",
        "-fmodules-ts",
        "-fmodules -fmodules-cache-path=mc",
        "-fcs-profile-generate",
        "-fprofile-instr-generate",
        "-MJ x.json",
        "-gen-cdb-fragment-path frag",
        "-fmodule-output=x.pcm",
        "-gmodules -g",
        "--analyze",
        "-emit-ast",
        "-x c-header",
        "-x c++ -std=c++20 -fmodules-ts",
        "-x assembler-with-cpp",
        "-Xpreprocessor -o -Xpreprocessor x.i",
        "-Wp,-o,x.i",
        "-Xassembler -o -Xassembler x.o",
        "-Wl,-o,x",
        "-Xlinker -o -Xlinker x",
        "-specs=x",
        "-dependency-file d.d",
        "--serialize-diagnostics s.dia",
        "-serialize-diagnostics s.dia",
        "-index-store-path idx",
        "-dumpdir dd/",
        "-dumpbase zz",
        "-Wa,-ahl=l.lst",
        "-Wl,-Map=m.map",
        "-flto",
        "-fsanitize=address",
        "-H",
        "-Q",
        "-time",
        "-time=t.txt",
        "-fmem-report",
        "-freport-bug",
        "-fcf-protection",
        "-fdump-ada-spec",
        "-fdump-passes",
        "-fcompare-debug",
        "-o x.i",
        "-ox.i",
        "--output=x.i",
        "--output x.i",
        "-dM",
        "-dD",
        "-Wp,-dM",
        "-fstats",
        "-fsyntax-only -Xclang -ast-dump-all",
        "-Xclang -emit-pch",
        "-Xclang -o -Xclang z.out",
        "-emit-llvm",
        "--write-dependencies",
        "--write-user-dependencies",
        "-dependency-dot dep.dot",
        "-Xclang -dependency-dot -Xclang dep.dot",
        "-Xclang -header-include-file -Xclang h.txt",
        "-Xclang -stats-file=s.txt",
        "-fcrash-diagnostics-dir=cd",
        "-fprofile-note=x.gcno",
        "-ftest-coverage -fprofile-note=x.gcno",
        "-fdeps-format=p1689r5 -fdeps-file=x.ddi",
        "-fcondition-coverage",
        "-fsarif",
        "-fdiagnostics-add-output=sarif:file=x.sarif",
        "-fanalyzer -fdump-analyzer",
        "-fdump-rtl-all",
        "-imultilib .",
        "-pass-exit-codes",
        "-gen-reproducer=always",
        "-emit-symbol-graph",
        "-extract-api",
        "-fdriver-only",
        "-###",
        "-print-stats",
        "-E -o out.i",
        "-fprofile-dir=pd",
        "-frandom-seed=1",
        "--assemble",
        "--compile",
        "--preprocess",
        "-fno-rtti",
        "-Xarch_host -o",
        "-ftemplate-depth=5",
        "-fcoverage-mapping -fprofile-instr-generate",
        "-fmacro-backtrace-limit=0",
        "-fproc-stat-report=stat.txt",
        "-Wp,--output,x.i",
        "-Wp,--output=x.i",
        "-Wp,--dump",
        "-Wp,-aux-info,x.i",
        "-Wp,-S",
        "-Wp,-emit-llvm",
        "-Wp,-dependency-dot,x.i",
        "-Xpreprocessor --output -Xpreprocessor x.i",
        "-Xpreprocessor --dump",
        "-Xpreprocessor -S",
        "-O2 -da=x",
        "-O2 -dumpbase=x",
        "-mllvm -stats -mllvm -info-output-file=x.i",
        "-Xlinker -Map=x.map",
        "-Xarch_host -MMD",
        "-ftabstop=4",
        "-fstack-usage -Xclang -stack-usage-file -Xclang s.su",
        "-Xassembler -a=x.lst",
        "-foffload=disable",
        "-fdump-go-spec=go.txt",
        "-fdump-noaddr",
        "-fverbose-asm",
        "-O2 -da",
        "-O2 -dynamic",
        "-O2 -fopt-info-all=opt.txt",
        "-aux-info=proto.txt",
        "-emit-interface-stubs",
        "-Xclang -emit-obj",
        "-Xclang -S",
        "-Xclang -fixit",
        "-Xclang -fixit=x",
        "-Xclang -rewrite-objc",
        "-Xclang -serialize-diagnostic-file -Xclang s.dia",
        "-Xclang --emit-symbol-graph=sg",
        "-objcmt-migrate-all",
        "-Xclang -objcmt-migrate-all",
        "-ccc-objcmt-migrate mig",
    ]
    for f in F:
        fresh()
        os.makedirs(B + "/pd")
        db([{"directory": B, "file": S, "arguments": [CC] + f.split() + ["-c", S, "-o", "net.o"]}])
        run(f"{CC} writer {f}", REC)
        if os.path.exists(f"{W}/out/r.rsu.json"):
            db([{"directory": B, "file": S, "arguments": [CC, "-c", S]}])
            run("good", REC, 0)
            db([{"directory": B, "file": S, "arguments": [CC] + f.split() + ["-c", S, "-o", "net.o"]}])
            run(f"{CC} writer {f} try", TRY)


@case
def outputs():
    fresh()
    run("r", REC, 0)
    run("out to nowhere", REC[:-1] + ["/nonexistent/x.json"], 2)
    run("out is a folder", REC[:-1] + ["../rec"], 2)
    run("full disk", REC[:-1] + ["/dev/full"], 2)
    run("json nowhere", RPT + ["--json", "/nonexistent/x"], 2)
    run("json full", RPT + ["--json", "/dev/full"], 2)
    run("baseline full", RPT + ["--write-baseline", "/dev/full"], 2)
    run("allow gone", RPT + ["--allow", "none"], 2)
    run("allow folder", RPT + ["--allow", "."], 2)
    run("baseline folder", RPT + ["--baseline", "."], 2)
    for a in (
        [],
        ["x"],
        ["report"],
        ["try"],
        ["record"],
        ["record", "--job"],
        ["record", "--job", "a/b"],
        ["report", "x", "-j", "3"],
        ["report", "x", "--root", "/nonexistent"],
        ["try", "x", "-j", "0"],
        ["report", ""],
        ["record", "--job", "j", "--root", "/nonexistent"],
        ["record", "--job", "j", "-p", "/nonexistent"],
        ["report", "../out/r.rsu.json", "--expect", "99999999999999999999999"],
    ):
        run("args " + " ".join(a), a, 2)
    os.chmod(f"{W}/tmp", 0o500)
    run("tmp readonly", TRY)
    os.chmod(f"{W}/tmp", 0o700)

    def few():
        lim()
        resource.setrlimit(resource.RLIMIT_NOFILE, (12, 12))

    run("few files try", TRY, pre=few)
    run("few files record", REC, pre=few)

    def small():
        resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))
        import signal

        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)

    run("nothing can be written, try", TRY, pre=small)
    run("nothing can be written, record", REC, 2, pre=small)

    def mem():
        address_space(60 << 20)
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

    fresh()
    run("r", REC, 0)
    run("little memory, try", TRY, pre=mem)
    run("little memory, 1000 threads", TRY + ["-j", "1000"], pre=mem)
    run("little memory, record", REC + ["-j", "1000"], pre=mem)


SINCE = ["since", "../out/r.rsu.json", "-p", "build"]
DATE = "2020-01-02T12:00:00 +0000"


def git(*args, inp=None, where=None):
    e = dict(os.environ, GIT_AUTHOR_DATE=DATE, GIT_COMMITTER_DATE=DATE, GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=f"{W}/rec/none", HOME=f"{W}/rec")
    a = ["git", "-c", "user.name=a", "-c", "user.email=a@b.c", "-c", "commit.gpgsign=false", "-c", "gc.auto=0", "-c", "maintenance.auto=false"] + list(args)
    return subprocess.run(a, cwd=where or f"{W}/proj", env=e, input=inp, check=True, capture_output=True).stdout.decode(errors="replace").strip()


def commit(text):
    git("add", "-A")
    git("commit", "-q", "--allow-empty", "-m", text)


def repository(first=None):
    # the second commit breaks WITH_TRACE. first: changes the files of the first commit
    fresh()
    P = f"{W}/proj"
    open(P + "/.gitignore", "w").write("build/\n")
    open(P + "/src/net.c", "w").write('#include "pack.h"\n' + SRC.replace("struct packet { int length; };\n", ""))
    open(P + "/src/pack.h", "w").write("struct packet { int size; };\n")
    git("init", "-q", "-b", "main", ".")
    if first:
        first(P)
    commit("first")
    for f in ("src/conf.h", "src/pack.h", "src/net.c"):  # a link of the first commit becomes a file again
        text = open(f"{P}/{f}").read() if os.path.exists(f"{P}/{f}") else ""
        if os.path.islink(f"{P}/{f}"):
            remove(f"{P}/{f}")
            open(f"{P}/{f}", "w").write(text)
    open(P + "/src/pack.h", "w").write("struct packet { int length; };\n")
    commit("call it length")
    open(P + "/more.txt", "w").write("x")
    commit("more")
    run("since, record", REC, 0)


def evil():
    # a program that leaves a file behind when somebody starts it
    p = f"{W}/rec/evil"
    open(p, "w").write(f"#!/bin/sh\necho \"$0 $*\" >> {W}/outside/ran\ncat\n")
    os.chmod(p, 0o755)
    return p


def left_running():
    # programs that still work in our folder for temporary files
    out = []
    if os.path.isdir("/proc"):
        for d in os.listdir("/proc"):
            try:
                if d.isdigit() and int(d) != os.getpid() and f"TMPDIR={W}/tmp".encode() in open(f"/proc/{d}/environ", "rb").read():
                    out.append(d)
            except OSError:
                pass
        return out
    # here the command line has to do: the program itself, or one with our folder in it
    ask = ["powershell", "-NoProfile", "-Command", "Get-CimInstance Win32_Process | ForEach-Object { \"$($_.ProcessId) $($_.CommandLine)\" }"] if WINDOWS else ["ps", "-axww", "-o", "pid=,command="]
    for l in subprocess.run(ask, capture_output=True).stdout.decode(errors="replace").replace("\\", "/").splitlines():
        pid, _, line = l.strip().partition(" ")
        if pid != str(os.getpid()) and (W in line or T.replace("\\", "/") + " since" in line or T.replace("\\", "/") + '" since' in line):
            out.append(l)
    return out


def since(name, want=1, says="broke with", **k):
    global bad
    rc = run("since " + name, SINCE, want, **k)
    if says and says not in said:
        bad += 1
        print("FAIL since", name, "does not say", says, "|", said[-300:].replace("\n", " ~ "))
    if left_running():
        bad += 1
        print("FAIL since", name, "left programs running")
    return rc


def attributes(line):
    return lambda P: open(P + "/.gitattributes", "w").write(line + "\n")


@case
def history():
    P = f"{W}/proj"
    repository()
    since("plain")

    # programs that the repository names must not start
    repository()
    os.makedirs(P + "/.git/hooks", exist_ok=True)
    for h in ("post-index-change", "post-checkout", "reference-transaction", "pre-auto-gc", "post-rewrite", "fsmonitor-watchman"):
        shutil.copy(evil(), f"{P}/.git/hooks/{h}")
    since("hooks")
    repository(attributes("*.h filter=x"))  # the trap itself works
    git("config", "filter.x.smudge", evil())
    git("checkout", "-q", "HEAD~2")
    if not os.path.exists(f"{W}/outside/ran"):
        sys.exit("git did not start the filter, so this test shows nothing")
    for k in ("core.fsmonitor", "core.pager", "pager.log", "diff.external", "gpg.program", "core.sshCommand", "core.editor", "core.askPass", "core.alternateRefsCommand", "credential.helper", "core.gitProxy", "alias.log", "alias.read-tree"):
        repository()
        v = evil()
        git("config", k, "!" + v if k.startswith("alias") else v)
        git("config", "log.showSignature", "true")
        since("config " + k)
    repository()
    evil()
    git("config", "core.hooksPath", f"{W}/rec")
    os.symlink("evil", f"{W}/rec/post-index-change")
    since("config core.hooksPath")
    repository()
    git("config", "hook.x.command", evil())
    for e in ("post-index-change", "reference-transaction"):
        git("config", "--add", "hook.x.event", e)
    since("config hook.x.command")

    # a filter, as the files of a commit may ask for it
    for name in ("x", "lfs", "a.b", "a=b", "With Space", "x.smudge"):
        for kind in ("smudge", "process"):
            repository(attributes("*.h filter=" + name) if " " not in name else None)
            v = evil()
            git("config", f"filter.{name}.{kind}", v)
            git("config", f"filter.{name}.required", "true")
            if "=" in name:  # cannot be switched off
                since(f"filter {name} {kind}", 2, "= in its name")
            else:
                since(f"filter {name} {kind}")
    repository(attributes("*.h filter=x"))
    open(f"{W}/rec/more", "w").write(f'[filter "x"]\n\tsmudge = {evil()}\n')
    git("config", "include.path", f"{W}/rec/more")
    since("filter in an included file")
    repository(attributes("*.h filter=x"))
    git("config", "extensions.worktreeConfig", "true")
    git("config", "--worktree", "filter.x.smudge", evil())
    since("filter of the worktree")
    repository()
    open(P + "/.git/info/attributes", "w").write("* filter=x diff=x merge=x\n")
    for k in ("filter.x.smudge", "filter.x.clean", "diff.x.textconv", "diff.x.command", "merge.x.driver"):
        git("config", k, evil())
    since("filter in info/attributes")

    # a commit that is not there and would be fetched
    for url, k in ((f"ext::{W}/rec/evil", "protocol.ext.allow"), (f"file://{W}/rec", "protocol.file.allow"), (f"{W}/rec", "remote.origin.uploadpack"), ("ssh://x/y", "core.sshCommand")):
        repository()
        v = evil()
        git("config", "core.repositoryFormatVersion", "1")
        git("config", "extensions.partialClone", "origin")
        git("config", "remote.origin.promisor", "true")
        git("config", "remote.origin.url", url)
        git("config", "remote.origin.uploadpack", v)
        git("config", "core.sshCommand", v)
        for a in ("protocol.ext.allow", "protocol.file.allow", "protocol.ssh.allow", "protocol.allow"):
            git("config", a, "always")
        git("config", k, "always" if k.startswith("protocol") else v)
        old = git("rev-parse", "HEAD~2:src/pack.h")
        remove(f"{P}/.git/objects/{old[:2]}/{old[2:]}")
        since("missing file, " + url.replace(W, ""), None, None)

    # links that lead out of the project
    out = f"{W}/outside"

    def link(name, to):
        def f(P):
            remove(f"{P}/{name}")
            os.symlink(to, f"{P}/{name}")

        return f

    for name, to in (("src/conf.h", "../../outside/precious.h"), ("src/conf.h", out + "/precious.h"), ("src/net.c", out + "/precious.h"), ("src/pack.h", "/dev/zero"), ("src/pack.h", "pack.h"), (".gitattributes", out + "/precious.h"), ("linked", out)):
        repository(link(name, to)) if to != "/dev/zero" and to != "pack.h" else repository()
        if to in ("/dev/zero", "pack.h"):  # open() would not come back from these
            blob = git("hash-object", "-w", "--stdin", inp=to.encode())
            t = git("ls-tree", "HEAD~1:src").splitlines()
            sub = git("mktree", inp="\n".join(f"120000 blob {blob}\tpack.h" if x.endswith("\tpack.h") else x for x in t).encode() + b"\n")
            t = git("ls-tree", "HEAD~1").splitlines()
            top = git("mktree", inp="\n".join(f"040000 tree {sub}\tsrc" if x.endswith("\tsrc") else x for x in t).encode() + b"\n")
            c = git("commit-tree", "-m", "link", top)
            for x in ("HEAD~1", "HEAD"):
                c = git("commit-tree", "-p", c, "-m", "on top", x + "^{tree}")
            git("reset", "-q", "--hard", c)
        since(f"link {name} to {to.replace(W, '')}", None, None)
    # the folder of today is a link that git does not know, and older commits have files there
    for name in ("inc", "src/deep"):

        def folder(P, name=name):
            os.makedirs(f"{P}/{name}")
            open(f"{P}/{name}/precious.h", "w").write("int from_the_commit;\n")

        repository(folder)
        remove(f"{P}/{name}")
        commit("gone")
        os.symlink(out, f"{P}/{name}")
        since("folder that is a link today, " + name)
        remove(f"{P}/{name}")
        os.symlink("../outside", f"{P}/{name}")
        commit("now a link")
        since("folder that became a link, " + name)
    repository()
    os.symlink(out, P + "/new")
    os.symlink("/", P + "/everything")
    os.symlink(".", P + "/again")
    since("links that git does not know")
    repository()
    git("config", "core.worktree", out)
    since("another worktree", 2, None)
    repository()
    git("config", "core.worktree", "/")
    since("worktree is everything", None, None, secs=120)
    repository()
    shutil.move(P + "/.git", f"{W}/rec/real")
    os.symlink(f"{W}/rec/real", P + "/.git")
    since("linked .git")
    repository()
    shutil.move(P + "/.git", f"{W}/rec/real")
    open(P + "/.git", "w").write(f"gitdir: {W}/rec/real\n")
    since("file .git")
    repository()
    os.makedirs(P + "/sub")
    git("init", "-q", ".", where=P + "/sub")
    open(P + "/sub/a", "w").write("x")
    git("add", "a", where=P + "/sub")
    git("commit", "-q", "-m", "x", where=P + "/sub")
    git("config", "core.fsmonitor", evil(), where=P + "/sub")
    since("repository inside")
    commit("with it")
    git("config", "submodule.recurse", "true")
    git("config", "submodule.sub.update", "!" + f"{W}/rec/evil")
    git("config", "submodule.sub.active", "true")
    since("submodule")

    # names
    for b in ("-x", "--exec=evil", "HEAD", "a'$(evil)", "\u00e9\u4e2d"):
        repository()
        git("update-ref", "refs/heads/" + b, "HEAD")
        git("update-ref", "refs/tags/" + b, "HEAD~1")
        git("symbolic-ref", "HEAD", "refs/heads/" + b)
        since("branch " + b, 1, None)
    for f in ("-o", "--output=x", "a\nb", "a\tb", 'q"q', "$(evil)", ":(glob)**", "!x", "\u00e9\u4e2d", "a b", "%s%n", "@x", "x" * 250):
        if WINDOWS and (set(f) & set('\n\t":*?<>|') or len(f) > 200):
            continue
        repository()
        for d in ("", "src/"):
            open(f"{P}/{d}{f}.h", "w").write("struct packet { int size; };\n")
        open(P + "/src/pack.h", "w").write('#include "%s.h"\n' % f if "\n" not in f and '"' not in f else "struct packet { int size; };\n")
        commit("-x\n\n--output=x " + f)
        for d in ("", "src/"):
            open(f"{P}/{d}{f}.h", "w").write("struct packet { int length; };\n")
        open(P + "/src/pack.h", "a").write("\n" if "\n" not in f and '"' not in f else "int more;\n")
        if "\n" in f or '"' in f:
            open(P + "/src/pack.h", "w").write("struct packet { int length; };\n")
        commit("\x1b[31m::error::")
        run("since, record again", REC, None)
        since("file " + f[:20].replace("\n", "|"), None, None)
    if sys.platform == "linux":  # the others have no such names
        repository()
        open(os.fsencode(P) + b"/src/\xff\xfe.h", "w").write("x")
        commit("not UTF-8")
        since("file that is not UTF-8")

    # started by a hook, or by a user with a changed environment
    for k, v in {"GIT_DIR": ".git", "GIT_WORK_TREE": out, "GIT_INDEX_FILE": P + "/.git/index", "GIT_PREFIX": "src/", "GIT_EXTERNAL_DIFF": f"{W}/rec/evil", "GIT_PAGER": f"{W}/rec/evil", "GIT_SSH_COMMAND": f"{W}/rec/evil", "GIT_LITERAL_PATHSPECS": "0"}.items():
        repository()
        evil()
        os.environ[k] = v
        try:
            since("environment " + k, None, None)
        finally:
            del os.environ[k]

    # broken repositories
    for f in ("HEAD", "config", "index", "objects", "refs"):
        for how in ("gone", "garbage"):
            repository()
            x = f"{P}/.git/{f}"
            remove(x)
            if how == "garbage":
                open(x, "wb").write(b"\0\xff garbage\n" * 50)
            since(f"{f} {how}", None, None)
    repository()
    for r, _, fs in os.walk(P + "/.git/objects"):
        for f in fs:
            os.chmod(f"{r}/{f}", 0o644)
            open(f"{r}/{f}", "r+b").truncate(9)
    since("cut objects", None, None)

    # nothing can be written there
    repository()
    writable(P, False)
    since("read-only project")
    writable(P, True)
    os.chmod(f"{W}/tmp", 0o500)
    since("tmp readonly", None, None)
    os.chmod(f"{W}/tmp", 0o700)

    def small():
        resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)

    def few():
        lim()
        resource.setrlimit(resource.RLIMIT_NOFILE, (12, 12))

    since("nothing can be written", None, None, pre=small)
    since("few files", None, None, pre=few)

    # stopped in the middle
    for s in (signal.CTRL_BREAK_EVENT, signal.SIGTERM) if WINDOWS else (signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGKILL):  # SIGTERM ends a program by force on Windows
        repository()
        for i in range(12):
            interrupted(s, 0.01 + i * 0.04)
        since(f"after signal {int(s)}")


def interrupted(s, after):
    global bad, n
    n += 1
    a = tree(W)
    p = subprocess.Popen([T] + SINCE, cwd=f"{W}/proj", stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=environment(), creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if WINDOWS else 0)
    time.sleep(after)
    p.send_signal(s)
    p.wait(20)
    for _ in range(100):  # what it started may need a moment to end by itself after SIGKILL
        if not left_running():
            break
        time.sleep(0.05)
    b = tree(W)
    ch = [k for k in set(a) | set(b) if a.get(k) != b.get(k)]
    if s == (signal.SIGTERM if WINDOWS else signal.SIGKILL):  # the folder stays until the next run, which takes it away
        ch = [k for k in ch if not k.startswith(f"{W}/tmp/rsunbuilt-")]
    if ch or left_running():
        bad += 1
        print("FAIL signal", int(s), "after", after, "changed", ch[:4], "running", left_running())


for f in cases:
    if flt in f.__name__:
        f()
        print(f.__name__, "done", n, "runs", bad, "bad", flush=True)
remove(os.path.dirname(W))
sys.exit(bad > 0)
