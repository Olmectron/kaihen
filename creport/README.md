# creport

`build/rtld` is kaiHEN's creport replacement. The release installs it as
`sdmc:/kaihen/bin/creport/rtld`, and LayeredFS adds it to the code of the
system's `creport` (`0400000000000036`) as its `rtld` while
`[modules] creport` is on (`../hen/README.md`). It is on by default. An
`rtld` in `sdmc:/kaihen/contents/0400000000000036/exefs/` takes its place
(`../layeredfs/README.md`).

When a program crashes, the system starts `creport` and passes the crashed
process's ID in its launch arguments. `creport` has no `rtld` of its own, so
Loader starts the process in this one, and `creport`'s `main` never runs. It
attaches to the crashed process with `creport`'s debug permissions and
records:

- the launch arguments and the debug events
- the process's modules: their address ranges, names and build IDs
- the crash, its error code and the program's dying message
- every thread's name, PC, LR and frame-pointer backtrace
- the names of the exported functions that those addresses fall in
- the faulting thread's registers, stack and IPC buffer, the instructions
  around its PC and LR, and the memory that its registers point at
- the process's memory map

`creport` cannot open `fsp-srv`, so it cannot write to the SD card. It files
the record through `erpt:c` as an error report that has `creport`'s error
code and ErrorInfo fields and a `crash-report.txt` attachment. When the system
asks for a screenshot of a crashed game, the report also has an attachment
named `screenshot` with a JPEG of the screen. A game's report is hidden in
the error log, and another program's is shown. A program with `erpt:r` can
read the record back. Its first line is `kaihen-creport` and the kaiHEN
version. The build takes the version from `VERSION`; without it, the version
is `dev`.

When the launch arguments ask for it, the module ends the crashed process
through `pgl`: a game after its report is filed, and any other program
before. Closing the debug handle alone would leave a game hung. Errors that
the system handles itself (`leftToSystem` in `source/creport.c`) are left
to it.

The module is linked as a shared object without startup files or imports
(`creport.ld`, `source/crt0.s`). Its first word branches to its entry, and
the next one locates its MOD0. It relocates itself before anything else
runs. It has no heap, mutexes or thread-local variables. It calls the kernel
through libnx's system call stubs, and makes IPC calls only on handles that
it opens and closes itself.
