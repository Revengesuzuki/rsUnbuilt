# Development notes

## Where things are

- `src/condition.*` works out what makes an `#if` true, `src/names.*` looks for
  definitions in the text of the project, `src/mirror.*` is the changeable copy.
  Only `try` uses these three.
- `src/history.*` has git write older versions of the project into a copy, `Search` in `try.cpp` halves the
  distance. What git does not know is linked from today. `History::switch_off_programs` asks for the names
  of all filters and hooks in the configuration, because git has no switch for all of them.
- `src/scratch.*` makes the folders for temporary files and removes them.
- `src/screen.*` stands between the program and the terminal, `src/process.*` starts and stops compilers.
- `src/msvc.*` is what is different about `cl.exe`, `src/system.*` what is different about Windows.
  `process_windows.cpp` and `scratch_windows.cpp` take the place of the files without that ending.
- `src/scan.*` finds the `#if` branches of a file, `src/preprocess.*` runs a
  compiler and follows its line markers, `src/classify.*` decides what is an
  option, `src/analyse.*` puts records together. `record`, `report` and `try`
  are thin layers above them.
- `tests/fake_cl.py` is GCC with the output of `cl.exe`, and `tests/as_cl.py` makes a database for it. With
  both the way of `cl.exe` can be compared with that of GCC on Linux.
- `tests/windows_tests.cpp` needs Windows and `cl.exe` in `PATH`.
- `tests/hostile.py` gives the program broken and hostile input, by hand before a release.
- `tests/tests.cpp` runs the program in throwaway folders. `tests/demo` is for
  the exit code job in CI.

## The mistake in 0.1.0 and 0.2.0

GCC sometimes prints a line marker behind the spaces of an indented directive.
The program did not see those, so all later lines of that file got wrong
numbers until the next marker, and with them wrong branches. 42 of 53 projects
were not touched by this. In the other 11, 84 options were reported that had
been built, and 290 were missed. Records from those versions should be made
again.

## What was measured, 25 to 27 December 2026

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
- 0.7.0, the same records of 258 projects, 252 of them complete: 6,518 options
  before, 7,005 now. 516 are new, because an option next to a platform or a passed
  check counts now (`another_way` in `classify.cpp`). 29 left the report, they are
  names of platforms and library versions, results of a computation or plain dead
  code. We read 115 of the new ones, picked at random. About one in ten was the
  name of a platform, and those names are in the lists now. The new options raise
  4 alarms, all of them real, and one wrong alarm is gone.
- The first run of those rules on 25 more projects with 579 options gave 23
  alarms, 7 of them wrong and one doubtful. After more rules
  (`came_with_default`, `our_type`, the option alone in a line in `uses_value`)
  none of the 7 is left.
- The first run of the changed rules on 19 others with 433 options gave 68 alarms.
  50 wrong ones came from one pattern in one project, a header that is only there
  to be read, behind `#undef X` and `#ifdef X` (`only_to_read` in `classify.cpp`).
  One more was wrong, a macro with the version of a library. 10 were known from a
  library that is copied into one of the projects. Both wrong patterns are
  recognised now.
- The first run of the rules from 0.7.0 on 24 more projects with 822 options gave 24
  alarms, 7 of them wrong: three in code for DOS, one for a game console, one function
  that the option asks the user to write (`user_supplied` in `try.cpp`), and two where
  a second option was missed. `try` did not see a function whose name starts the line
  below its type, and it did not believe a missing member when the option that guards
  the member asks for an absent header. None of the 7 is left.
- The first run of the changed rules on 21 others with 483 options gave 16, 2 of them
  wrong and 2 doubtful. The wrong ones were a vector type in a file that is not built
  for that processor, and functions named `and` and `or`, which need
  `-fno-operator-names`. Both are recognised now.
- 44 of these projects were also configured, recorded and tried with Clang 18. 1,274
  options ended under the same heading as with GCC 13 and 19 under another one, and
  8 are options for one of the two compilers. It was 31 before `blame` in `try.cpp`
  read the notes that say where a macro is defined. About half of the 19 are code
  that GCC 13 only warns about, such as an `int` where a string belongs.
  Two of Clang's messages about names in a namespace were not understood before.
- An `#if` that mixes a function-like macro with an option used to count as a
  platform. In 300 projects that hid 20 options of the largest one and one of
  another. The parts that the solver cannot work out stay in the answer now
  (`solve_unclear`), and a part counts as true when an entered branch says so.
- 0.8.0 on the records of 300 projects with about 7,900 options: 253 alarms. The
  program from 0.7.0 gives the same answer for every one of them that it knows, so
  none of them is new. How many wrong ones went away was not counted. `NOT TRIED` holds 27 options. The four that
  0.8.0 opened there and three more in the new projects needed a number that fits an
  expression (`guess` in `condition.cpp`), another command that brings a macro
  (`another`), or an option around the branch that goes away with the first one
  (`insist_`). Most of the 27 are dead code or for another platform.
- 0.9.0 was tried on three more groups, see the table in the README. What the wrong
  alarms had in common, and what recognises it now: `-DTRACE` next to a switch that is
  broken by itself (`broken_without` in `try.cpp`), a name that a build file sets
  together with the option (`value_from`), a default that is on for another system
  only (`default_elsewhere`), a C++20 module (`exports`), an option that others
  switch on (`umbrella`), `HAVE_X_H` that nobody asked for (`header_unasked`), a
  function of a library in another version (`declared` in `CompilerError`), names that a
  script writes (`generated` in `names.cpp`), and a struct with an `#include` in it
  (`put_together`).
- Two mistakes came up on the way. The search for a second option did not go back to
  an option that was no use alone but is needed as the third. And GCC places an error
  from a macro at the macro, so a broken use inside the option's code went under
  `errors in other code`. The notes that GCC prints say where the use is.
- A header that is glued together from others, with `#line` for each of them, made
  `record` count lines of the original headers, one line off in the project where we saw
  it. 36 of its 93 options were wrong. Only text behind a real `#include` counts now
  (`really_in` in `preprocess.cpp`).
- 120 options that the report named, picked at random, were read while its rules were
  changed: 14 were no options, among them processors, endianness, and defaults that a
  platform picks through a second macro (`platform_made` in `classify.cpp`). The
  README has the count for the next 60.
- 0.9.0 was then run on 21 new projects and, after changes, on 16 more, the fourth and
  fifth line of the table in the README. The rules that 0.9.0 had added at its end
  (`generated`, `put_together`, `scripted`, `default_elsewhere`, `header_unasked`)
  decided about none of the 1,517 options. They hid nothing there, and they were no help
  either. What was new: a header that a script writes with one part for each
  source file (`find_parts` in `classify.cpp`), a name that a script puts into
  a list of declarations (`listed_by_script` in `try.cpp`), values that a build file hands on
  through a function of its own or through Meson's `configuration_data` (`read_build_file`), systems with
  a version in the name such as `hpux11`, a default that comes with a platform in the same
  condition, names that say themselves that they are banned (`banned`), and macros that only
  the configuration of Doxygen sets.
- The search for a second option got three corrections. It looked at the first 200 places with
  a name, so a member called `name` was not found in a large project. It now also switches
  off an option that brings a second type of the same name. And it believes a missing header when the
  file with the definition includes it too.
- Two questions from 0.9.0 were measured on 10 more recorded projects. `generated` in front of
  `from_elsewhere` changes one answer out of all, and it hides a real bug, because the names of
  a system library look generated too. The order stays. `umbrella` also looks at the second option
  now. That took away one wrong alarm and no real one.
- 21 of those projects with Clang 18: 619 options under the same heading, 10 under another
  one. Two of the 10 were mistakes of ours, a function inside a function, which only GCC
  has, and members of a type without a name.
- 0.10.0 on 15 new projects, the sixth line of the table in the README. Of its new rules only two
  decided about anything in these 722 options: the default that comes with a platform (two
  options in one project) and systems with a version in the name (one, `osf1`). Both were
  right. `find_parts`, `listed_by_script`, `banned`, values from a function of the build
  file, Meson's `set` and the macros of Doxygen hid nothing and were no help either.
- What came out of that group: `chosen` in `try.cpp` (the other definition of a name
  stands behind a macro that the source or the configure script sets), `__func__` in an error
  no longer counts as a word that only a compiler knows, which had hidden a real bug, and with
  Clang an `expected expression` is skipped when the same line has a name that nobody knows.
- Can a part of a library be recognised when it is kept outside `third_party`? Not
  from its first comment. The idea was that the first word of the missing name stands
  there, and in few other files. Of 20 options with such a word 2 were parts of a library, in
  44 of 1,445 and 2 of 173 files. The 18 real ones had it in 2 of 272, 2 of 294, 2 of
  798 or 25 of 1,445 files and also in nearly all files. No limit separates them, so there is no rule.
- 0.11.0 on 15 more, the last line of the table. Its three new rules decided about none of
  the 420 options, neither with GCC nor with Clang: a program without them put all of them
  under the same headings. They stay, they are right in the project that they come from.
- The three wrong ones there: the version number of a library in another form
  (`LIBRESSL_VERSION_NUMBER`, now in `version_name`), a function that is a macro unless
  `DEBUG` is on (`candidates` offers `-DDEBUG` now), and a part of a library that is
  kept without the rest, which is still wrong.
- Three real ones stood under `errors in other code`. One was an argument.
  `#define trace(...)` is empty without the option, so nobody compiles what the callers write
  between the parentheses (`handed_over` in `try.cpp`). The first form of that rule took every
  error in such a line and made a new wrong alarm out of a header for documentation, so
  the missing name has to be in the argument itself. The other two were functions that
  replace the usual one with other parameters than the header says (`replaces`).
- The new rules on the 418 options of 42 known projects that do not compile alone: none of them
  changed its heading. So they do no harm there, and they found nothing more either.
- Should an option that takes away the only definition of a name be an alarm, when other
  code still uses it? In one project nine such options are broken switches. We went through the
  messages of the 52 options under `errors in other code` in 51 known projects. There it was
  often a feature that the build system switches together with others, or a library
  that the rest of the project needs whole. No sign tells the two apart, so there is no rule.
- With Clang 18, 415 of the 420 options under the same heading and 5 under another one. In
  three GCC 13 only warns where Clang stops. In two the name is missing in the argument of a macro
  that the option defines: GCC names the line of the macro, Clang the line of the argument.
- 0.12.0 on 15 more, the last line of the table, this time on 64-bit ARM Linux. The rules that
  were new in 0.12.0 (`handed_over`, `replaces`, `version_name`, a definition with the name of a
  macro) changed the heading of none of the 940 options: a program without them gives the same.
- The 13 wrong ones there: names that a script lists in a header (4, `bare_list` in `names.cpp`),
  `#ifndef X` with `#define X` at its end when lines above it set X for some platforms (3, `judge`
  in `classify.cpp`), an include guard that `try` had switched off to get into code for graphics
  cards (2, `guards` in `names.cpp`), `NOT_YET` and its like (2, `means_never`). A terminal
  interface from before POSIX and a switch that a script gives to the preprocessor alone are
  still wrong.
- With Clang 18, 655 options of 14 of these projects under the same heading and 9 under another
  one. One more had been a message of Clang that `missing_names` did not know.
- The list of 227 broken options, tried with the changed rules on ARM: 208 of 219 are found. For the
  other 11 the program from 0.12.0 gives the same answer, the changed rules lost none. Most of
  them need an x86 processor, three are not broken in the older source that we had. The
  projects of the last 8 could not be fetched or configured there.
- What is left of the 84 wrong ones, 18: a part of a library that is kept without the
  rest (5), system types and functions that no name gives away (7), and single cases.
- What is left of the wrong alarms before that: a number type that every file has to be built with
  again, an option for one other system whose errors name the project's own variables, and
  a part of a user interface without the toolkit below it.
- The list of options that are known to be broken, kept as a check, has grown from 71 to 109. All are
  found, and so are the 60 real ones of the last two groups. The list is not in this repository.
  With the 36 real ones of the 15 projects after that it held 205, all found by
  0.12.0, and with 22 from the last group it holds 227.
  Four of them were lost for a while to rules of 0.9.0 that said too much, which no
  test had shown.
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

## What `plan` was measured on, 31 December 2026

- 25 projects from a Linux distribution, one build of each, recorded and planned with GCC 13.
  Two got no job. The others are the numbers in the README. Each job that needs only flags was then configured
  again with these flags, built and recorded, and the entered branches were compared with
  the promise. They were the same in all 36.
- The first try left the warnings of the build out, as `try` does. Two of three jobs in the
  first project failed then, because it has `-Werror`. Now a file is compiled with its own
  warnings if it passes with them before anything is changed. Clang warns about
  `-fmax-errors`, so `-Wfatal-errors` stands in its place there.
- An option that is fine alone can break a file that `try` never looks at. So the last word
  has a compile of every command, and the commands that fail join the search (`witnesses_`).
- Jobs that need a changed header come last and apart. Mixed in, they made nearly every job one of them.
- What is left: the linker. 8 of the 36 did not link. One option is enough for that, and it
  takes the others in its job with it. The compiler cannot tell which names a library will bring.

## The check of 31 December 2026

All of `src`, `action.yml` and the workflows were read from start to end, and
`tests/hostile.py` was run with GCC 13 and Clang 18. What it found is corrected, each with
a test in `test_hostile` or `test_links` that failed before:

- `--output FILE` is another way to say `-o`. `record` left it in, so the compiler
  wrote the preprocessed text over the object file. `-Wp,-w,-MD,FILE`, `-time=FILE`,
  `--write-dependencies` and a few of Clang's options wrote their file too.
- An `#if` with 20,000 parts ended the program with a stack overflow, and so did a long row
  of minus signs. Past 2,000 parts a condition counts as unknown now.
- An `#elif` chain with 3,000 arms took more than two minutes.
- Response files that name each other filled the memory.
- An error in one thread, or no more threads to be had, ended the program with a signal.
- A record may only name files inside the project. Before, `report` read whatever
  a damaged record named, but never wrote there.
- `Mirror::redefine` followed a linked folder out of the copy. We found no way to get there
  from the command line. It refuses now. A link to a folder of the project leads to the copy
  of that folder, which `try` needs to change a header behind it.

The second check, on the same day, read everything again and compared a project, its `.git`,
the home folder and the folder for temporary files before and after each command, with GCC
13 and Clang 18. The tests are `test_leaves_nothing`, `test_interrupted`, `test_keeps_files`
and `test_no_orders`:

- `record -o`, `--json` and `--write-baseline` replaced any file, also a source file.
- `ccache` wrote into the home folder and `sccache` would have stayed as a server. GCC wrote to the file in
  `DEPENDENCIES_OUTPUT`, Clang into the folder after `-gen-cdb-fragment-path`.
- After a signal the compilers went on, and `record` did not stop them either.
- A pipe that nobody fills made the program wait for ever. As a response file it is refused
  now, anywhere else the compiler is stopped after 15 minutes without a word (`patience`).
- With the wrong `--root` a record without a single file counted as complete, and `report`
  found nothing. That is 2 now.
- With a `.` in `PATH` a program in the build folder could run instead of the compiler.
- A row of 30,000 empty `#ifdef` inside each other ended `report` with a stack overflow.
- A line break and `::error::` in the name of a file made a command for GitHub Actions
  (`screen.cpp`).

The third check read all of 1.0.0 again. The tests are `test_modules`, `test_left_behind` and
additions to `test_run` and `test_leaves_nothing`:

- With `-fmodules` Clang prints an `#pragma clang module import` and not the header. Its options
  were missing from the record. `open_modules` in `compdb.cpp` takes the switch out, which also
  leaves the module cache alone. Only `@import` keeps it, with a cache of ours.
- `--expect ""` checked nothing.
- `scratch.cpp` removes folders that `kill -9` left. It takes only folders with our lock file, of
  the same user, that no program holds.
- A copy inside the project, when the folder for temporary files is there, was read as a part of
  the project.

## The trial on Windows, 31 December 2026

A script on the branch `windows` built projects with a package manager that is on the
runner, with Ninja and `cl.exe` 19.52. The log holds numbers in the place of names, and the full
answers are encrypted. 22 projects, 226 never-built options: 192 compile alone, 3 alarms, one of them wrong
(C1188). The 20 plans ask for 41 jobs, 35 of them with nothing but flags, and all files compile with
these. Nothing in the projects and build folders was changed and nothing stayed in the folder
for temporary files. `cl.exe` and `clang-cl` entered different branches in 19 projects. We
read the lists: always the other arm of an `#if` about the compiler,
or something that follows from it.

## Things that surprised us

- GCC refuses `-fdirectives-only` together with `-Wunused-macros`. All warning
  flags are dropped.
- A header that was read before leaves no line marker, so an `#include` alone
  in a branch looks dead without `-dI`.
- Bear records Clang's inner `-cc1` call. It is run as it is, minus the output
  options.
- GCC places an error from a macro at its definition, Clang at its use. Up to
  0.7.0 `try` could therefore put the same option under different headings.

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
- What stops `record` was searched for with the 46,000 C and C++ files of GCC's
  own test suite, GCC 13 and 14, a part of it also with GCC 15 and Clang 21:
  which files compile but do not go through `-E -fdirectives-only`? The answers
  were `__COUNTER__`, `-traditional-cpp`, trigraphs and digraphs, macros that
  come from `#pragma GCC target` and `optimize`, and a comment with `*\/` in it
  that is followed by one quote. The last one is a mistake in GCC up to 15.2.
  All of them go through the full preprocessor now.
- GCC 13 does not set the macros of `#pragma GCC target` for C++ when it only
  preprocesses, whatever the options are. GCC 14 does.
- Build systems were the bigger problem. CMake passes `-fmodule-mapper` and
  `-fdeps-format` (GCC 14) or `@file.modmap` (Clang) with each C++20 file when
  the project asks for CMake 3.28, and none of it goes together with `-E`. With
  Clang it makes precompiled headers with `-Xclang -emit-pch`, which wins over
  `-E`. Up to 0.6.0 such projects could not be recorded at all. Meson uses the
  precompiled file itself, and that hides the branches of the header.
- `--coverage`, `-ftime-trace`, `-fstack-usage`, `-fdump-...` and a few more write
  a file even with `-E` or `-fsyntax-only`. They are dropped, `try` left `.gcno`
  files behind before.
- Clang does not print its own macros when it gets `-fdirectives-only`.
  `add_builtin` asks for them once for each set of switches.
- `__has_include` and its like are answered by GCC but never printed as a
  `#define`. A record without them does not say that they are missing.
- Most options that could not be tried stood behind an arm that something
  computes. Some are out of reach on this platform and are no findings now. The
  others open when the line that computes the winner is avoided or changed.

- `cl.exe` makes `.tlh` and `.tli` files for `#import` and `.ifc` files for modules and header units, also with
  `/Zs`. `output_to` in `msvc.cpp` sends them away. `test_writers` tries the options that we know of.
- `cl.exe` takes a zero byte for the end of the file.
- `cl.exe` writes its messages to stdout, and with `/E` to stderr.
- Every mark needs a `#line` behind it, and so does every `#endif`: the `#line` in a branch that is
  skipped counts for nothing, and all later lines would be wrong.
- In C `cl.exe` names the word behind an unknown type, not the type (`word_in_front` in `msvc.cpp`).
- Windows loads a DLL from the current folder. `SetDllDirectory("")` stops that for the program itself
  only. With the name of a folder it also counts for the compilers that it starts. A test with a
  DLL in the build folder showed both.
- `long` has 32 bits there, so the values in an `#if` are `long long` (`Value`).
- A junction is a link that `std::filesystem` does not call one (`is_link` in `system.cpp`).
- `cl.exe` names the standard that it wants, "requires at least '/std:clatest'". `newer_standard` in
  `try.cpp` takes that one.
- `#warning` ends a compile with C1188 unless `/std:clatest` is on.
- In a workflow the environment of `vcvars64.bat` ends with its step. `action.yml` asks
  `vswhere` again when `INCLUDE` is empty.
- The Clang on the runner is older than its C++ library wants. The one in Visual Studio fits.

## Next

1. libtool commands from `compiledb` are not understood. Bear records the
   compiler behind them, so nothing is lost there.
2. A record does not hold the values of macros. `another_way` guesses from other
   branches whether `MY_ON_LINUX` is 1, and so does `learn_states` for
   `AT_LEAST(9)`. What no branch asks for alone stays unknown.
3. `#if !IS_ON()`, where the source defines `IS_ON()` as 0 or 1 in two arms: `try`
   does not look for the way to the other definition. None of 69 new projects
   has it, so there is no rule for it.
4. What comes in the major versions, and what is left for 3.1, is in PLAN.md.

## Making a release

    LC_ALL=C cmake -S . -B dist -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_EXE_LINKER_FLAGS="-static -s"
    cmake --build dist

Name the program `rsunbuilt-VERSION-linux-x86_64`. Write one line into
`prebuilt.txt`: the tag, the file name, the SHA-256 of the file, and the output
of `(export LC_ALL=C; cat CMakeLists.txt src/* | sha256sum)`. Commit, tag, and
attach the file to the release. Do not change `src` between these steps.

The repository is public and the workflows ask for GitHub's standard runners only, which are
free then. Keep it that way. Commits that do not need a run carry `[skip ci]`, the full
run with macOS is started by hand.
