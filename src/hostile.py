# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Revengesuzuki
#
# python3 tests/hostile.py build/rsunbuilt [group]
#
# Gives the program broken, huge and hostile input. It may end with 0, 1 or 2 and may
# write the record it was asked for. Everything else in the folder has to stay as it was.
# CC picks the compiler.
import tempfile, os, sys, json, subprocess, shutil, hashlib, random, time, resource

T = os.path.abspath(sys.argv[1])
flt = sys.argv[2] if len(sys.argv) > 2 else ""
W = os.path.join(tempfile.mkdtemp(prefix="rsu-hostile-"), "w")
bad = 0
n = 0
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


def tree(d):
    o = {}
    for r, ds, fs in os.walk(d):
        for f in fs + ds:
            p = os.path.join(r, f)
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
    shutil.rmtree(W, ignore_errors=True)
    for d in ("proj/src", "proj/build", "out", "tmp", "outside", "rec"):
        os.makedirs(f"{W}/{d}")
    open(f"{W}/proj/src/net.c", "w").write(SRC)
    open(f"{W}/proj/src/conf.h", "w").write(CONF)
    open(f"{W}/outside/precious.h", "w").write("#define LEVEL 1\nint precious;\n")
    db([{"directory": f"{W}/proj/build", "file": f"{W}/proj/src/net.c", "arguments": [CC, "-c", f"{W}/proj/src/net.c", "-o", "net.o"]}])


def db(x, raw=None):
    open(f"{W}/proj/build/compile_commands.json", "wb").write(raw if raw is not None else json.dumps(x).encode())


def lim():
    resource.setrlimit(resource.RLIMIT_AS, (4 << 30, 4 << 30))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(name, args, want=None, secs=60, extra=(), pre=lim):
    global bad, n
    n += 1
    a = tree(W)
    t = time.time()
    try:
        p = subprocess.run([T] + args, cwd=f"{W}/proj", capture_output=True, timeout=secs, env=dict(os.environ, TMPDIR=f"{W}/tmp"), preexec_fn=pre)
        rc = p.returncode
        out = (p.stdout + p.stderr).decode(errors="replace")
    except subprocess.TimeoutExpired:
        rc = "TIMEOUT"
        out = ""
    b = tree(W)
    ch = [k for k in set(a) | set(b) if a.get(k) != b.get(k) and k != f"{W}/out/r.rsu.json"]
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
        run(name + ", plan", ["plan"] + args[1:], None, secs * 2, pre=pre)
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
        resource.setrlimit(resource.RLIMIT_AS, (60 << 20, 60 << 20))
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

    fresh()
    run("r", REC, 0)
    run("little memory, try", TRY, pre=mem)
    run("little memory, 1000 threads", TRY + ["-j", "1000"], pre=mem)
    run("little memory, record", REC + ["-j", "1000"], pre=mem)


for f in cases:
    if flt in f.__name__:
        f()
        print(f.__name__, "done", n, "runs", bad, "bad", flush=True)
shutil.rmtree(os.path.dirname(W), ignore_errors=True)
sys.exit(bad > 0)
