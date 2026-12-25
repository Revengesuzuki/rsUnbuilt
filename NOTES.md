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

## What was measured, 25 December 2026

- Entered branches were checked with a second method: a marker pragma after
  every directive in a copy of the source, then the normal preprocessor. On two
  C libraries, 13 and 2 jobs, the two methods agreed on every branch that has
  code of its own.
- The rule for options was read by hand on 60 of 502 findings from 20 projects:
  2 wrong, 3 debatable. Before the rule used defaults and build files, 7 of 12
  findings in one library were wrong.
- `record` took 2.2 s where the build took 24 s. `try` took 2 s for 7 options
  and 12 s for 230.

## What `try` was measured on, 25 December 2026

- 26 projects were used to write the rules: 1,879 options, most of them in two
  projects. Another 20 projects with 365 options were kept back for the check.
- On those 20, version 0.1.0 raised 42 alarms and could not try 35 options. Now
  it raises 24 and cannot try 13. All 24 were read: 17 real, 7 not. The time
  went from 143 s to about 155 s.
- The 7 wrong ones all stand under "uses a name that this project never
  defines". Six are kernel or macOS code whose option has an ordinary name.
- The slowest project has 900 findings and takes 7 minutes on two cores, most of
  it in the search for second options.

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

## Next

1. Try a real Apple project with two processors. So far only the tests do it.
2. Options that are never entered because another option of the same chain wins
   and is computed, 13 in the 20 projects.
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
