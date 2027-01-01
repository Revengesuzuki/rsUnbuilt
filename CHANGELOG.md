# Changes

The notes of the versions before 0.12.1 are on the
[release page](https://github.com/Revengesuzuki/rsUnbuilt/releases).

## 3.1.0

Corrections only. All of the source was read again for them.

Answers that were wrong:

- A condition that goes on in the next line (`#if A && \`, and `B` there): `B` was taken for a name of the
  code, and then the option was often not reported. The same for a condition with a comment over two lines.
- `try`, `plan` and `since` in a project whose folder is also a part of another path in the commands, for
  example `/src` and `-I/usr/src/inc`: the other path was changed too, and the option ended under `NOT TRIED`.
- With Clang, the lines behind a literal `R"(...)"` of more than one line: Clang counts its lines twice when it
  prints them, so a branch further down could count as entered although it was not, and the other way round.
  A `#define` inside such a literal counted as one.
- With GCC, `/* text */ #if A` with more than a few lines up to the `#endif` counted as entered.
  `/* text */ #define A` was overlooked.
- `case'"'` and `case'/*'` without a space, and `L'"'`: the quote inside started a text or a comment.
- `#define THING_MAX THING` counted as a definition of `THING`.
- A `/*` in a text or behind `//`, in the line that `try` changes, took the lines below it away.
- `# 12 "file"`, the short form of `#line`, was overlooked.
- `check_type_size(... NAME LANGUAGE C)` and a `)` inside of quotes in a CMake file.
- `since` could read a file with `__COUNTER__` in an `#if` as it was in another commit.

Runs that ended with 0 or 1 and had no answer, and end with 2 now:

- `report` when no file of the records is in the checkout, when one cannot be read, or when a record
  names a folder as a file.
- `try`, `plan` and `since` with a `compile_commands.json` that has no C or C++ command.
- `--allow` and `--baseline` with a folder, on macOS. `-j 5x`.

What stays behind:

- The report that Clang writes when it crashes goes into a folder of ours and is removed with it.
- Clang does not write the files any more that variables like `CC_PRINT_OPTIONS_FILE` ask for.
- A run that is ended by force while it removes its folder leaves the lock file for last, so the next run finds the rest.
  An empty folder without a lock file goes away after an hour.

The rest: one line with 100,000 times `/*` took minutes. Made with GCC on Windows, the program reads
folders with letters outside ASCII. `--expect 03` is 3. The action shows the exit code also when the program printed nothing.

## 3.0.2

Corrected: on Windows with GCC (MinGW), `try`, `plan` and `since` could not change an option that a header of the
project sets, when `compile_commands.json` has full paths, as CMake writes them. They said `NOT TRIED`. GCC
follows a link to the real file there when its name is shorter, so it read the project and not
the copy. The sources in the copy are files of their own on Windows now. `cl.exe` and Clang were not affected.

## 3.0.1

Corrected, in `since` only:

- Filters in the git configuration ran while an older version was written, apart from those of Git LFS. Such
  a program can write anywhere. All of them are switched off now, and so are hooks that the configuration
  names, which newer versions of git know.
- With a git that does not know `GIT_NO_LAZY_FETCH`, a partial clone could fetch a missing file, and for
  that start the program that its configuration names. No protocol is allowed any more.

A filter or hook with `=` in its name cannot be switched off. `since` says so and ends with 2.

## 3.0.0

New: `rsunbuilt since`. `try` names the options that do not compile, `since` names the commit that
broke each of them. It writes older versions of the project into the folder for temporary files,
compiles the same file with the same switches there, and halves the distance until it has the last version that
compiles and the first that does not. It follows renamed files and looks into merges. When
the older versions do not go with the build folder of today, it says how far it got. The repository is only read.

Records from 1.0.0 and later can be used.

## 2.0.0

New: Windows, with `cl.exe` and `clang-cl`. `record`, `report`, `try` and `plan` and the action work
there as they do on Linux, and records from Windows, Linux and macOS go into one report. A
project whose Windows jobs use Visual Studio had every branch missing that only those jobs build.
`cl.exe` does not say which branches it enters, so `record` asks it with marks in a copy of the
project. `try` reads its errors.

Corrected, on every system:

- `plan` dropped an option when another one of the same job shut its branch in a file that was
  not looked at for it. Now it gets a job of its own.
- A file that starts with the mark of UTF-8 lost the branch in its first line. Sources in UTF-16 are
  read too.
- `report` took ten seconds for an `#elif` chain with 2,000 arms, and minutes on Windows. Now it takes less
  than one on Linux.
- Binary numbers such as `0b101` in an `#if` counted as 0.
- When a folder of the project cannot be read, the program stops with 2 instead of working with half
  the project.

Records from 1.0.0 and later can be used.

## 1.0.2

Update to this version if you use `try` or `plan`, or if `compile_commands.json` has rare options in it.

- Some options that make a compiler write a file were not left out: dumps of GCC (`-da`),
  `-fopt-info-all=FILE`, `-aux-info=FILE`, `-Wp,--output,FILE` and others. With one of them in a
  command of your build, `record`, `try` or `plan` could write that file into the build folder.
- With `-Xclang -fixit` in a command, Clang changed the source file itself. This and its like are
  left out now too.
- We tried every option that GCC 13 and Clang 18 name, also behind `-Wp,`, `-Xpreprocessor`, `-Xclang`,
  `-mllvm` and `-Xarch_`.
- With `-Xlinker` or `-Xarch_` in front of an option that is left out, the command lost its source file and
  counted as incomplete.
- Clang and `-imacros FILE`: the options in that file counted as names of the compiler and were missing
  from the report. If your build has that, record it again.

Other records from 1.0.0 and 1.0.1 can be used.

## 1.0.1

- With `-fmodules`, Clang does not show the headers of a module, so options in them were
  missing from the record, and nothing said so. They are read as normal headers now. If a
  build of yours uses `-fmodules`, record it again.
- The module cache of Clang gets no new files any more. A source file with `@import` cannot do
  without modules. Those go into a temporary folder that is removed at the end.
- `kill -9` leaves the copy that `try` and `plan` work in. The next copy that rsUnbuilt makes
  now removes the old one, if this version or a later one made it.
- `--expect` with an empty value ends with 2. Before, it counted as no `--expect` at all, and a
  missing job went unnoticed.
- `buildcache` and `icecc` in front of a compiler are left out, like `ccache`.

Other records from 1.0.0 can be used.

## 1.0.0

New: `rsunbuilt plan`. `report` names the options that no job builds, `plan` says which jobs
would build them. It puts the options into a few sets that go together, prints the compiler
flags for each, and compiles every file of the build with them first, with the warnings that
the build asks for. What fits nowhere is listed with the reason. `--json` writes the same for
a script, and the action has an output `jobs` for a matrix.

The linker is not asked. In our trial 8 of 36 suggested jobs compiled but did not link.

Records from 0.12.2 can be used.

## 0.12.2

The program leaves less behind, and it is harder to lose a file with it.

- `record -o`, `--json` and `--write-baseline` replace a file only if rsUnbuilt wrote it. Before,
  a slip such as `-o src/net.c` cost you the source file.
- Ctrl-C and other signals stop the compilers too. Before, they went on for a while.
- `ccache`, `sccache` and `distcc` in front of a compiler are left out. They wrote into the
  home folder, and `sccache` stays behind as a server.
- GCC no longer writes to the file in `DEPENDENCIES_OUTPUT` or `SUNPRO_DEPENDENCIES`, and
  `-gen-cdb-fragment-path` of Clang is dropped.
- Folders in `PATH` that do not start with `/` are ignored, so a program in the build folder
  cannot take the place of the compiler.
- A compiler that says nothing for 15 minutes is stopped and counts as failed. A response
  file that is a pipe is refused.
- `record` with the wrong `--root` ends with 2. Before, it wrote an empty record that counted
  as complete, and `report` found nothing.
- File names with a line break and `::error::` in them cannot make commands for GitHub Actions
  any more. The action refuses a job name that cannot be the name of an artifact.
- 30,000 empty `#ifdef` inside each other ended `report` with a crash.

If the job name or the output file points to something that is no record, `record` now ends
with 2. Records from 0.12.1 can be used.

## 0.12.1

Please update. 0.12.0 can damage a file in your build folder, and older versions probably do
the same.

When a command in `compile_commands.json` names its object file with `--output net.o`,
`record` left that option in, and the compiler wrote the preprocessed text over `net.o`. The
source is not touched. If your commands have `--output` with a space behind it, delete the
object files and build again. `-o net.o` and `--output=net.o` were always left out.

Also corrected:

- `-Wp,-w,-MD,FILE`, `-time=FILE`, `--write-dependencies` and a few options of Clang wrote
  their file while `record` or `try` ran.
- An `#if` with thousands of parts ended the program with a stack overflow, and response
  files that name each other filled the memory.
- A damaged record could make `report` read a file outside the project.
- `try` gives fewer wrong alarms: 11 of the 13 from the last group of projects in the
  README are gone.

Records from 0.12.0 can be used.
