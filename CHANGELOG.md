# Changes

The notes of the versions before 0.12.1 are on the
[release page](https://github.com/Revengesuzuki/rsUnbuilt/releases).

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
