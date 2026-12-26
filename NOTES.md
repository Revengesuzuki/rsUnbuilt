# Development notes

## Where things are

- `src/condition.*` works out what makes an `#if` true, `src/names.*` looks for
  definitions in the text of the project, `src/mirror.*` is the changeable copy.
  Only `try` uses these three.
- `src/scan.*` finds the `#if` branches of a file, `src/preprocess.*` runs a
  compiler and follows its line markers, `src/classify.*` decides what is an
  option, `src/analyse.*` puts records together. `record`, `report` and `try`
  are thin layers above them.
- `tests/tests.cpp` runs the program in throwaway folders. `tests/demo` is for
  the exit code job in CI.

## The mistake in 0.1.0 and 0.2.0

GCC sometimes prints a line marker behind the spaces of an indented directive.
The program did not see those, so all later lines of that file got wrong
numbers until the next marker, and with them wrong branches. 42 of 53 projects
were not touched by this. In the other 11, 84 options were reported that had
been built, and 290 were missed. Records from those versions should be made
again.

## What was measured, 25 and 26 December 2026

- Entered branches were checked with a second method: a marker pragma after
  every directive in a copy of the source, then the normal preprocessor. Before
  0.3.0 this was done on two C libraries that the mistake above does not touch.
  Now also on seven projects that it does touch: 16,657 branches were
  entered by both methods, and none by `record` alone. The 164 that only
  the pragmas saw were looked at in five samples, they hold no code of their
  own.
- The rule for options was read by hand on 60 of 502 findings from 20 projects:
  2 wrong, 3 debatable. Before the rule used defaults and build files, 7 of 12
  findings in one library were wrong.
- `record` took 2.2 s where the build took 24 s. `try` took 2 s for 7 options
  and 12 s for 230.
- Two real projects on macOS, built with two `-arch` options in each command:
  332 and 2,030 branches, 174 of the second only for one of the processors. The
  record was the same as from two separate builds. The workflow
  `project.yml` does this for any CMake project on GitHub.

## What `try` was measured on, 26 December 2026

- 53 projects were used to write the rules. 20 of them had been kept back for
  0.2.0: it raised 24 alarms there, 7 of them wrong. Now there are 18 and one is
  doubtful.
- 59 more projects with 918 options were new. They were tried in two groups and
  every alarm was read. The rules were changed after each group.

  | | alarms | wrong |
  |---|---|---|
  | first 30, first run | 27 | 8 |
  | other 29, first run | 41 | 30, of which 26 from one generated file |
  | all 59, now | 28 | 3 |

- 0.4.0 was tried on two more groups. The first run on 37 projects with 725
  options gave 55 alarms, 24 of them wrong, 15 of those from one project whose
  options are named after the function that they promise. Four rules came out of
  it: `promised` and `left_to_user` in `try.cpp`, `d3d` as a sign of Windows, and
  two more texts in `missing_names`. Now there are 34 and 3 are wrong. The first
  run of the changed rules on 16 other projects with 438 options gave 29, 2 of
  them wrong.
- 0.5.0, old and new program on the same records of 162 projects: 152 alarms
  before, 149 now. Five wrong ones are gone, two real ones are new, and nothing
  else changed its place among the alarms. `NOT TRIED` went from 44 options to 15.
- The first run on 23 more projects with 393 options gave 38 alarms, 8 of them
  wrong. After five more rules there are 32 and 2 are wrong. The first run of the
  changed rules on 17 others with 283 options gave 15, 3 of them wrong.
- 0.6.0, old and new program on the same records of 200 projects: 197 alarms
  before, 192 now. Six wrong ones are gone and a real one is new. `NOT TRIED`
  went from 17 options to 12. Options for FreeRTOS, NuttX, Zephyr and for vector
  units of other processors count as platforms now and left the report.
- The first run of those rules on 28 more projects with 458 options gave 19
  alarms, 7 of them wrong. After six more rules there are 12 and none is wrong.
  The first run of the changed rules on 23 others with 443 options gave 14, 2 of
  them wrong. One of the two is recognised now.
- 27 options that are known to be broken, in 22 projects, are kept as a check.
  All 27 are still found.
- Time on two cores, 0.2.0 and then 0.3.0: 9 min 36 s and 3 min 17 s for a
  project with 519 options, 11 min 38 s and 8 min 45 s for the largest one.
- The largest one again, 0.4.0, on another machine and with a log of every
  compiler call: 9 min 22 s before the work on speed, 6 min 36 s after it, with
  the same result for all but 4 of 1,183 options. It is 4,580 full compiles
  instead of 6,150. What helped: a command whose branches were already entered is
  not compiled again for the next attempt, equal questions of different options
  are answered once, and a candidate is stopped when the errors that it should
  take away come back. The search for a second option is a third of the compiler
  time now. The rest is one compile for each file that holds the option.

## Things that surprised us

- GCC refuses `-fdirectives-only` together with `-Wunused-macros`. All warning
  flags are dropped.
- A header that was read before leaves no line marker, so an `#include` alone
  in a branch looks dead without `-dI`.
- Bear records Clang's inner `-cc1` call. It is run as it is, minus the output
  options.
- GCC places an error from a macro at its definition, Clang at its use. `try`
  can therefore put the same option under different headings.

- An `#error` is printed by GCC with the word in front and by Clang without it.
- GCC 13 only warns about calls of undeclared functions in C, GCC 14 and Clang
  refuse them. `try` always refuses them if the project compiles that way.
- A configuration header full of `#undef` beats `-D`. This was the reason for
  most options that could not be tried.
- A missing header stops the compiler, and then all errors are gone. That is no
  proof that a second option helped.
- GCC looks for a similar name with every error. Thousands of errors in one
  file took more than four minutes, so `try` stops the compiler after 100.
- A header can be read by a hundred files and be nearly empty in most of them.
  Which command `try` picks for it decides whether anything is found.
- `fork` copies the page tables of a program that holds a whole project in
  memory. `posix_spawn` does not.
- Clang does not know `-fno-diagnostics-show-caret`. Run the tests with both.

- GCC leaves comments in with `-fdirectives-only`. An example such as
  `#define FAST 1` inside a comment was taken for a definition up to 0.4.0.
- Clang does not print what `-D` and `-U` on the command line say, so
  `preprocess` reads the arguments itself.
- A build folder next to the project holds the project's own `config.h`. Up to
  0.4.0 its macros counted as those of a library, and options with the same
  prefix were hidden.
- GCC gives up with `-fdirectives-only` when an `#if` expands `__COUNTER__`, as
  in the header of a well-known benchmark library. Up to 0.5.0 a project with
  such a file could not be recorded with GCC at all. Now the file goes through
  the full preprocessor, and a second run with a wrong `__COUNTER__` shows the
  branches that hold only empty macros. `add_silent` in `preprocess.cpp` says
  when it is believed. What is left: a branch with nothing but empty macros in
  it, whose condition depends on the counter through another macro. The library
  itself, recorded with GCC in this way and with Clang: 126 branches, and only
  those differ that ask for the compiler. GCC 15 writes the message with quotes
  around the names, GCC 14 does not. The runner `ubuntu-latest` has GCC 15.2.
- GCC mentions disabled exceptions once for each file. After that, only the
  name in `catch (error& e)` is unknown.
- `__has_include` and its like are answered by GCC but never printed as a
  `#define`. A record without them does not say that they are missing.
- Most options that could not be tried stood behind an arm that something
  computes. Some are out of reach on this platform and are no findings now. The
  others open when the line that computes the winner is avoided or changed.

## Next

1. `NOT TRIED` is down to 12 options in 200 projects. Most need another compiler
   or a header that this system does not have.
2. Known wrong alarms: a block for a different program that includes the same
   file and brings its own macros.
3. From 21 January only checks and bug fixes. Last release 23 January 2027.

## Making a release

    LC_ALL=C cmake -S . -B dist -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_EXE_LINKER_FLAGS="-static -s"
    cmake --build dist

Name the program `rsunbuilt-VERSION-linux-x86_64`. Write one line into
`prebuilt.txt`: the tag, the file name, the SHA-256 of the file, and the output
of `(export LC_ALL=C; cat CMakeLists.txt src/* | sha256sum)`. Commit, tag, and
attach the file to the release. Do not change `src` between these steps.

CI minutes are shared with other projects. Commits that do not need a run carry
`[skip ci]`, the full run is started by hand.
