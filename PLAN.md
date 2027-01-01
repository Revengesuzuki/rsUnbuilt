# Plan

rsUnbuilt answers one question about a C or C++ project: which of its build
options has no CI job ever compiled?

## How it works

A compile_commands.json file lists commands, but it does not hold the macros a
compiler defines by itself or the system headers of the machine it came from.
Merging those files on one machine therefore gives wrong answers. So the work
is split:

1. `rsunbuilt record` runs inside each CI job. It asks that job's own compiler
   to preprocess every file and writes down which `#if` branches were entered.
2. `rsunbuilt report` reads the records of all jobs and lists the options whose
   code no job entered.

## Exit codes

| Code | Meaning |
|------|---------|
| 0 | every job was recorded in full and no unlisted option was found |
| 1 | at least one option is never built, or, with `try`, does not compile |
| 2 | a record is missing or incomplete, or the command was wrong |

Code 2 wins over code 1. A missing job may be the one that builds the option.

## Dates

| Until | Work |
|-------|------|
| done | `record`, `report`, allow list, GitHub Action, GCC and Clang |
| done | `try`: switch a never-built option on and show the errors inside its own branches |
| done | `plan`, Windows with `cl.exe`, `since` |
| 7 January 2027 | the major versions below, as far as they pass the checks |

## Versions

A major version brings one new thing that people who use the program notice. Corrections, checks
and documents get a small number. Before each major version come tests with GCC 13, GCC 14 and
Clang, a trial on real projects, a check of everything that finds nothing, and a comparison of
all files before and after a run.

1.0.0: `plan`. Which jobs are missing? `report` names the options that no job builds, sometimes
hundreds of them. Nobody adds a job for each. The next question is how few more jobs would be
enough, and with which options. The program has what it takes to answer it: it knows the
switches that open each branch, and it can ask the compiler whether a set of them works together.
It starts with all options that `try` found to compile, and halves the set until the rest goes
together. Then every command of the build has to compile with it. A command that does not is
asked from then on, so the search learns which files matter. The result is small, but nobody
proves that it is the smallest.

2.0.0: Windows and `cl.exe`. A project whose Windows jobs use `cl.exe` could not get a full answer
with 1.0.2: every branch that only those jobs build was missing from the records.

Can `/E` say which branches `cl.exe` entered? We asked version 19.52 on `windows-latest` on
31 December 2026. Not by itself. A branch with nothing but a `#define`, a macro that is empty,
or a header that is not read again leaves the same `#line` and the same empty lines as a branch
that was skipped. `/d1PP` keeps the `#define`, the other two stay unknown. A `#pragma` that
nobody knows is printed back in every case. So `record` makes the copy that `try` already had,
puts `#pragma rsunbuilt_FILE_LINE` at the start of every branch in it, and lets `cl.exe` read
that. On Linux, GCC in the place of `cl.exe` gave the same entered branches this way as
`-fdirectives-only` in 8 projects, 2,714 branches and 367 commands. `clang-cl` can do what Clang
does and needs no marks.

Tried on 40 projects on Windows with 637 never-built options: 2 alarms, both real, and 63 jobs without a
file that fails. Nothing in the projects was changed. `cl.exe` also makes files when it only checks a
file: for `#import` and for modules. They go into a folder of ours.

3.0.0: `since`. Which commit broke the option? `try` ends with a list of options that do not compile, and the
next question is whether to repair them or to delete them. A commit that renamed a member two years ago is easy to
follow. An option that never compiled is a candidate for the bin. Nobody finds that out by hand, because
`git bisect` needs a build for each step. One file with one switch is enough here, and that takes
a second. First trial on 1 January 2027, 12 projects with 17 alarms: 3 broke later, 9 came broken, for 5 the older
versions do not go with the build folder of today.

Other ideas for 3.0.0 were measured and dropped. The linker: 8 of the 36 jobs that `plan` named on Linux did not
link. Which options need a library or one more source file, and which are broken because a
function was never written? Nobody sees that before the link. To be measured first: how many of the
missing names the project defines in a file that the build leaves out, how many a library has, and
how many nobody has. If the last group is small, this is no major version.
First numbers, 10 projects and 14 jobs with nothing but flags: the linker missed two names, both in
a file of the project that the build leaves out. None was in the last group. That is too little.

Two more, on 31 December 2026 with 13 projects:

- CMake options that have the same value in every job, and the source files that are never
  compiled because of that. We switched each of 135 options by itself. 122 could be configured, and
  3 of those brought new files, 6 in all. The files compiled, apart from one switch that asks for
  another compiler.
- Options that compile alone and break together. Of 126 pairs that meet in one file one broke, and
  that was an `#error` that says the two do not go together.

The projects are libraries in C and C++ of up to 575 files. Larger programs may be different.

3.0.1, 1 January 2027: `tests/hostile.py` covers `since` now: a repository that cannot be written, links that lead
out of it, hooks, filters and other programs in its configuration, odd names of branches and files, broken
repositories, and a run that is stopped in the middle. 3.0.0 failed it. It ran filters, with git 2.56 it ran hooks
that the configuration names, and with a git that does not know `GIT_NO_LAZY_FETCH` it could fetch. With 3.0.1 the
`since` group finds nothing with GCC 13 and Clang 18 on Linux with git 2.43, and with GCC 13 and git 2.56. In the
other groups nothing was changed by a run either. One source takes longer with Clang than the test allows,
and 3.0.0 is as slow there, see below. `tests/hostile.py` was not run on macOS or Windows.

3.0.2, 1 January 2027: `tests/hostile.py` ran on macOS with Apple's Clang 21 and on Windows with GCC 15 for the first time, both with
git 2.56. It found that `try`, `plan` and `since` read the project instead of the copy on Windows with GCC and full paths. That is
corrected. With 3.0.2 no run changed a file of the project on either system. 6 of 1,550 runs on macOS and 2 of 1,497 on Windows
still do not end as they should, all of them corrected in 3.1.0. What limits memory, open files or writing was left out on
Windows, and `cl.exe` was not tried with this test.

3.1.0, 1 January 2027: corrections only, found in the list for 3.1, in the README and by reading all of the source once. There were no
issues on GitHub. The CHANGELOG has them. The test for the correction in 3.0.2 stood among those that Windows leaves out, so
only `tests/hostile.py` had shown it there. It runs on Windows now. The program was also
compared with what the compilers print: about 15,000 random sources with comments, literals and conditions over several lines, GCC 13 and
Clang 18. As many branches have to be entered as `-E` shows. With 3.0.2 a sixth to a third of these sources differed. Now one
does, where a comment of two lines ends in front of a `#define` behind a literal.
On ten projects with GCC 13 the answers of `report` and `try` are those of 3.0.2, but
for two with conditions over more than one line, which have one more option each.

## Limits

Nothing new is planned. These would be new features, or need machines and time that nobody has given them:

- `since` gives up when the generated headers of today have other names or macros than the older sources ask for.
  It could configure the older version again, but that runs the build system of the project.
- `since` asks one option after the other, and was not tried on real projects with `cl.exe`.
- A file that was renamed and changed by more than half counts as new.
- `%:if`, another way to write `#if`, is not read.
- On macOS the system keeps a report of its own when a compiler crashes, in the folder of the user.
- On Windows, when a run is ended by force, an empty folder of ours can stay in the folder for temporary files. A run
  that starts an hour later or more removes it.
- The numbers of `plan` in the README are from 1.0.0. With 2.0.0 five of 29 projects get another plan, with more
  branches. The jobs of these plans were not built and compared again.
- The list of 227 broken options: about half of them were tried again since 1.0.0, all with the same answer.
- `clang-cl` 32-bit and ARM64, and `cl.exe` before 19.52, were not tried.

## Decisions

- C++20, standard library only. The JSON reader is part of the project.
- Linux and macOS are the targets, and Windows from 2.0.0.
- On Windows a compiler is searched for in `PATH` only, never in the current folder, and it has to
  be an `.exe`. The current folder is one of the project. No DLL is taken from there either.
- On Windows the sources in the copy of a project are copies too. GCC there takes the real path of a file when it is
  shorter, and would read the project instead. Other files are links, and where Windows does not allow
  links, files up to 16 MiB are copied. A hard link would be faster, but
  a program that writes to it changes the project.
- Only options that a person can switch are findings. Branches that depend on
  the platform, the compiler or a library version are counted and can be
  listed, but they do not fail the run.
- A guarded default (`#ifndef X`, `#define X 0`) marks an option even when one
  of the project's own config headers sets it.
- An allow list entry needs a reason. The baseline does not: it is written by
  the tool and is meant to shrink.
- `try` changes one finding at a time with `-D` or `-U` and compiles with
  `-fsyntax-only`. It never says that an option works, only that it compiles.
- `try` may add a second option to explain an error, never to claim that the
  first one works. It has to keep the compiler inside the same branches.
- A header that beats the command line is changed in a copy made of symbolic
  links, never in the project. A source file that defines a macro uses it for
  itself, so it is changed only when the macro has one line there and no other
  file reads it.
- A branch is no finding when every job takes an earlier arm of its chain, or is
  shut out by an inner condition, because of the platform alone. One option in
  such a condition is enough to keep the finding.
- An option next to a platform is a finding when the option alone opens the
  branch, on a platform that some job has. The other parts of the condition have
  to be true already as far as the records tell. "Off" is only reported when
  nothing but options is involved. A part that nobody can work out, such as
  `AT_LEAST(9)`, is true when another entered branch says so.
- `try` never gives another number to a macro that says which compiler or system
  is at work. That would only pretend.
- Switches of a build system that only make the compiler write something, or read
  something that a build leaves behind, are dropped. A precompiled header is
  replaced by the header.
- An option that promises something by its name (`FUNCTION_mul_add`,
  `X_HAS_Y`) gives no alarm when that very thing is missing.
- A line in a source file that sets a macro for an included header is changed
  only when nothing else opens the branch, and errors after that are no alarm.
  The project made that choice itself.
- An arm that contradicts the arms before it is a constant condition, not an
  option. No job can build it.
- Names from a library that the project keeps only in part, under a folder such
  as `third_party`, are no alarm. Who switches the option on has all of it.
- `#ifndef X`, `#define X my_x` and then `my_x` itself is a default, not an
  option. Nobody switches X off.
- A name that nobody defines is an alarm unless something says where it comes
  from: the first word of the name in system headers, in an `#include` of a
  library or in the option itself, a comment that tells the user to define it,
  an `#if` that asks for it next to the option, or `AC_DEFINE` and the template
  of a configuration header.
- An alarm needs an error that goes away without the option. If the other switches
  that lead into the branch break the file by themselves, it is no alarm.
- A default that is only set together with a platform, `#if defined(_WIN32) &&
  !defined(X)`, is no option. The platform picks it.
- When an option brings a second definition of a name, the first one may stand behind a
  choice that is no option, made by a line in the source or by the configure script.
  `try` switches that off too. If both then compile, they are two ways to do one thing.
- What a call hands to a macro that is empty without the option belongs to the option's
  code. No job compiles it either.
- A header in the build folder is changed in the copy like one of the project. The
  copy keeps both folders side by side, because commands may use `../`.
- The release holds one program, static, for x86-64 Linux. `prebuilt.txt` ties
  it to the exact sources, so the action never runs an old one.
- Bugs found in other projects are not written down in this repository before
  their maintainers know about them.
