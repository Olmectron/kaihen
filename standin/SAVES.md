# Saves on the SD card (nx2 fork)

Implemented in the stand-in module (`source/standin.c`, "the game's saves on the SD card") and tried on a console: a game
run in another title's place read and wrote its account saves in a folder of the SD card, with that title's saves deleted
from the console. The tool that installs the module writes the folder into it (after the mark `NX2STANDIN-SAV1`: 0x200 bytes
of path, then the game's id) and then swaps no saves. What follows is the design it was made from; where the two differ, the
code is right. (The `[saves]` section of `nx2.ini` is not what the module reads: it is told the folder in its own file.)

## Format

The title's `nx2.ini` (`sdmc:/kaihen/contents/<id>/nx2.ini`, read by the fork's HEN for `[romfs]`), section `[saves]`:

```ini
[saves]
dir = /nx2/game/save-lfs        ; the game's saves on the SD card: one folder per user (its user id, 32 hex digits)
```

Only while the file is there: a tool puts it in the title's folder while it runs a game there, and removes it afterwards, so a
plain launch of the title keeps using the console's own saves, as LayeredFS mods are on or off by their folder. Without a
`[saves]` section nothing changes. The folder layout is nx2-layered's `save-lfs` (one folder per user), so its slots can be
pointed at directly instead of being swapped into the console's saves and back.

## How (game side, in the stand-in module)

A game can't open the SD card: its description has no SD permission. But kaiHEN's RO serves `ldr:ro` to every process, and
through it HEN gives a session whose file system root has full access (`hen/README.md`; the chain is in nx2-recomp's
`layered/probe.c`: `ldr:ro` Initialize, GetHomebrewSession 65004, HEN GetFilesystemRoot 16, `fsp-srv` OpenSdCardFileSystem 18).

The stand-in module already sees every request the game's SDK sends (`standinSvc`). With a `[saves]` folder:

1. At start (DT_INIT), open the SD card through that chain, read the title's `nx2.ini`, and keep the SD file system session
   only when `[saves] dir` is set.
2. On the game's `fsp-srv` session, a request for its save data (`OpenSaveDataFileSystem`, command 51, for the game's own
   account save; the save data attribute carries the user id) is answered by the module: it hands back a file system of its
   own (a handle with the module's bit, or, in a domain, an object number of its own).
3. Requests on that file system (`IFileSystem`: create, delete, rename, open file or directory, entry type, commit, free and
   total space) are sent on to the SD file system, with `<dir>/<user id>` put before each path (the path is in the request's
   pointer buffer). The `IFile` and `IDirectory` the SD card hands back are real objects of the SD session and are passed
   to the game as they are: reads and writes then go straight to the card.
4. `Commit` succeeds (the SD card has no journal); free space is the card's.

The game's save for the console (device save, kind 3, no user) is served the same way, in `<dir>/device`: a game that has one
ends its program when it can't be opened, and the title usually lacks the permission for it.

So are its cache storages (kind 5, in `<dir>/cache/<index, four hex digits>`) and its temporary storage (kind 4, in
`<dir>/temp`, emptied when the game first opens it): the system makes a program's by the control data of the title that runs,
and a game that needs one ends when the title declares none. The game makes a cache storage through the applet manager
(`IApplicationFunctions` 27), asks `fsp-srv` how large it is (34) and deletes it (33): these are answered here on a session
the module knows; on another, the first two over a refusal of the file system's. Cache storage 0 is always there, as the system
makes that one itself; another only once the game made it, when the module sees the requests that make them. How large the user's or the console's save is, growing it and the most it
may take (`IApplicationFunctions` 26, 25, 28 and 35) are answered too: the applet manager would tell the title's, and the card
has no quota. Not covered: the list of the cache storages (62) and the most a game may make (`IApplicationFunctions` 29), which
are still the title's.

The mark `NX2STANDIN-STO1` in the module's data tells a tool that it does what this paragraph says.

Other save kinds (BCAT) and anything else go to `fsp-srv` as before.

## What has to be checked on a console first

- That a game module gets the HEN session and the SD card on 20261201 (the probe's chain, from DT_INIT).
- Whether the SDK talks to `fsp-srv` as a domain (then the save file system is an object number in its domain, not a handle,
  and step 2 answers within the domain).
- The exact layout of `OpenSaveDataFileSystem`'s request in the SDKs at hand (space id, then the 0x40-byte attribute).

## Alternative (system side)

HEN could serve it inside FS, as LayeredFS serves RomFS: FS's own `OpenSaveDataFileSystem` for the title's program, while
`[saves]` is set, returning a subdirectory file system of the SD card. Every game then gets it without a module, but it needs
FS's code found per firmware (as LayeredFS finds its hooks), which is reversing work on a console.
