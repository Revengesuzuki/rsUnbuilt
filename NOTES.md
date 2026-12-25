# Development notes

## Where things are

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

## Things that surprised us

- GCC refuses `-fdirectives-only` together with `-Wunused-macros`. All warning
  flags are dropped.
- A header that was read before leaves no line marker, so an `#include` alone
  in a branch looks dead without `-dI`.
- Bear records Clang's inner `-cc1` call. It is run as it is, minus the output
  options.
- GCC places an error from a macro at its definition, Clang at its use. `try`
  can therefore put the same option under different headings.

## Next

1. Measure false alarms of `try` on at least 10 projects, by hand.
2. Apple builds for two processors at once (`-arch` twice) are not handled.
3. Release binaries, so that the action does not compile the tool each time.
4. From 21 January only checks and bug fixes. Last release 23 January 2027.

CI minutes are shared with other projects. Commits that do not need a run carry
`[skip ci]`, the full run is started by hand.
