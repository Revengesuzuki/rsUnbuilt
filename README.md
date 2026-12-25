# rsUnbuilt

Which of your build options has no CI job ever compiled?

```c
#ifdef WITH_TRACE
    printf("sending %d bytes\n", p->size);
#endif
```

The field is called `length`. Nobody noticed, because no job turns `WITH_TRACE`
on and a compiler never looks at a branch it does not enter. The first person
to see the error is the user who needs the option.

rsUnbuilt asks the compiler in every CI job which `#if` branches it entered,
puts the answers together and prints what is left:

```
WITH_TRACE  1 branch, 1 line
  src/net.c:17  #ifdef WITH_TRACE  (read by 2 jobs, entered by none)
  declared at CMakeLists.txt:3

2 records, 1 file, 4 branches, 2 entered
not entered, platform or compiler: 1
1 option never built
```

This is version 0.1.0, the first one. Expect rough edges.

## Three commands

You need CMake 3.20 and a C++20 compiler. There are no other dependencies.

    cmake -S . -B build && cmake --build build

In each job, after the project has been configured with
`CMAKE_EXPORT_COMPILE_COMMANDS=ON` (or built under Bear):

    rsunbuilt record --job gcc-debug -p build

This runs the job's own compiler once per source file, only as far as the
preprocessor, and writes `gcc-debug.rsu.json`. On a project with 141 source
files it took 2 seconds, the build itself took 24.

In one job at the end, with all the records and a checkout of the same commit:

    rsunbuilt report records/ --expect 12

`--expect` is the number of jobs, or their names separated by commas. Use it.
Without it a job that never ran cannot be missed.

The exit code is 0 when nothing was found, 1 when an option is never built and
2 when the answer cannot be trusted: a job is missing, a file could not be
preprocessed, a record is damaged, or the records belong to another commit.
A run that ends with 2 prints what it has, but never calls it clean.

Then find out which of the options are already broken:

    rsunbuilt try records/ --expect 12 -p build

`try` adds `-DWITH_TRACE` to the commands that read the branch, compiles
without writing any file and shows the errors that lie inside code no job
builds:

```
DOES NOT COMPILE, errors inside code that no job builds: 1
  WITH_TRACE  (-DWITH_TRACE, entered 1 of 1)
    src/net.c:18: 'struct packet' has no member named 'size'
1 option does not compile when switched on alone
```

It checks that the switch really leads into the branch. Where it does not, the
option is listed as `NOT TRIED`. Options that ask for a header, a value or
another option are listed apart. An error can also mean that the option needs a
second macro, so read the line before you call it a bug. The exit code is 1
when an option does not compile, and 2 when the project did not compile before
anything was changed.

`action.yml` wraps all three commands and moves the records between jobs. This
repository uses it on itself, see [ci.yml](.github/workflows/ci.yml).

## Starting with an old project

One library we tried started with 230 options. Accept what is there and fail
only on new ones:

    rsunbuilt report records/ --expect 12 --write-baseline .rsunbuilt-baseline

Commit the file. `report` finds it by itself, says how many old options are
left and names those that are gone, so you can delete their lines. The file is
not written from incomplete records. It holds option names, so a new branch of
an old option is not reported.

## What counts as an option

Most branches that no job enters are not worth a warning. In one library, 13
Linux jobs left 707 separate branches untouched, nearly all of them for other
systems. rsUnbuilt reported 7 options there.

A macro is an option when a person decides its value: `option()` in CMake, `-D`
in a build file, a default behind `#ifndef`, or a name that is only ever tested
and never set. These are not options, and the report only counts them:

* macros from a compiler, an operating system or a system header
* results of configure checks such as `HAVE_POLL`
* macros the source sets from other conditions
* `#if 0`, and blocks that exist for a documentation tool

`--all` lists every one of them with its place, so you can check the sorting.
It is a set of rules and it makes mistakes. In 20 C and C++ projects it named
502 options. We read 60 of them, picked at random: 2 were clearly not options
and 3 more were debatable. Most of the 20 were recorded with a single build, so
the count says nothing about their CI.

Some options are left unbuilt on purpose. Name them in `.rsunbuilt-allow`,
always with a reason:

    WITH_TRACE            # needs the lab hardware
    path third_party/*    # not our code

## What it cannot tell you

* That an option works. "Entered" means one job compiled the branch, not that
  a test ran it.
* Anything about combinations. If `A` and `B` are each built once, code that
  breaks only with both on is not reported.
* What a build system lists but does not build. `compile_commands.json` is
  taken at its word.
* Branches after a `#line` directive, as in generated parsers. They are
  counted as `NOT CHECKED`.
* Options that choose whole files. A source file that no job compiled is
  counted at the end and does not change the exit code.

## Where it runs

| | |
|---|---|
| Linux with GCC or Clang | tested, GCC 13 and Clang 18 and the versions on GitHub's `ubuntu-latest` |
| macOS with Apple Clang | the tests pass on GitHub's `macos-latest`, no real project tried yet |
| Windows | does not work, CMake stops with a message |
| `cl.exe` and `clang-cl` | do not work, `record` ends with exit code 2 |

## Code Base Investigator

[Code Base Investigator](https://github.com/P3HPC/code-base-investigator) had
the main idea first. It also reads one `compile_commands.json` per platform and
finds code that no platform uses. It measures how far the code for different
platforms has drifted apart, and it reads Fortran and CUDA. rsUnbuilt does none
of that.

The difference is who evaluates the `#if`. Code Base Investigator has its own
preprocessor in Python. It does not know a compiler's built-in macros unless you
write them into its configuration. We compared it (commit `dcea187`, August
2025) with the compiler's own answer on two C projects:

* As installed, 198 of 1,684 branches came out differently in one project and
  51 of 6,055 in the other.
* With the compiler's macros and include folders written into its configuration,
  7 of 1,684 differed in the first project. Its four Clang jobs stopped with an
  error under that configuration.

It is made for studying a code base. It has no exit code for unused code and no
list of accepted options, which is what a CI check needs. If you want numbers
about portability, use Code Base Investigator.

## Licence

GPL-3.0-or-later. Keep the [NOTICE](NOTICE) file with every copy, and say so if
you changed the program.
