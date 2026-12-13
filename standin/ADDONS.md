# Updates, add-on content and containers (nx2 fork): what works, and the plan

## Updates

An update's RomFS is the whole RomFS of the game at that version, rebuilt from the base and the update's patch (an update's NCA
holds only the differences, BKTR, against the base). The latest update carries every earlier one, so one is enough.

- **Works now**: the updated RomFS as one image, either built into `romfs.bin` (nx2-layered `make --update`), or kept apart as
  the layer (`romfs.layer.bin`, or `layer = <path>` in `nx2.ini`) over the base `romfs.bin`. The ExeFS comes from the update.
- **Straight from an update NSP**: not possible in LayeredFS. The patch only reads against the base, and the console's FS
  applies it only for an installed title (by program id), not for files on the SD card. LayeredFS's resident serves raw bytes
  of SD files and can't apply BKTR.

## Add-on content (DLC)

A Switch game asks for its add-on content through `aoc:u` (how many, which indexes, the first id) and reads each one's RomFS
with `fsp-srv` `OpenDataStorageByDataId` (202; its id is the base's + index, the base being the game's id + 0x1000). A game run
in another title's place gets that title's installed add-on content, or none.

**Done** in the stand-in module (`source/standin.c`, "the game's add-on content on the SD card"); answers checked on a PC by
`tests/aoc_test.c` (`sh tests/run.sh <libounce>`). The format is the one nx2-flow's game loader and the companion's Unpack use:
`<game folder>/aoc/<16-digit title id>/romfs.bin`, one decrypted RomFS per add-on (not in parts). As with the saves, the
module is told by the tool that installs it, in its own file rather than `nx2.ini`: after the mark `NX2STANDIN-AOC1`, 0x200
bytes of the game's `aoc` folder (an SD path), the game's id, a count, a word, then up to 1024 indexes (u16, in order). The tool
lists the folder (nx2-flow's `aoc_listed`, `menu/source/lfs/lfs_core.h`).

- `aoc:u`: its session is seen as SM gives it (and as it is made a domain or copied). Count (2, and 0 by id), list (3, 1),
  base id (5, 4: the game's), prepare (7, 6), mounted, unmounted and mount status (11, 12, 50) are answered; "the list changed"
  (8, 10) is an event of the module's that never signals. The rest goes to the service. Command ids checked in the SDKs at
  hand: a Switch 1 game's (its loader log: 8, 3, 7, 5) and SDK 20/22's names (also `UpdateCachedList`,
  `SetupHostAddOnContent`, `GetRegisteredAddOnContentPath`, left to the service).
- `OpenDataStorageByDataId` for one of the listed ids (by the game's base or the title's) is answered with a storage of the
  module's own (a handle `0x51xxxxxx`, or an object `0x4E41xxxx` in a domain). Its reads are sent to the file on the SD card
  (through HEN's session, as in `SAVES.md`) as the file's reads, straight into the game's buffer; its size is the file's.
  Each file is opened once, at its first storage.
- With no list (no `aoc/` folder, or the tool's option off), nothing changes: the title's add-on content, as before.

On **Switch 2**, a native game's add-on content comes in the same NUP as the game (package kind 2); the same answers apply
once the tool lists each package's RomFS image. Not tried on a console yet.

## Containers (NSP, XCI, NUP) without extracting

- **NUP**: its RomFS is loose files, each compressed with zstd. They aren't raw ranges, and LayeredFS's resident can't
  decompress.
- **NSP, XCI**: NCAs encrypted with AES-CTR. They aren't raw ranges either.
- **The way that may work**: the console's FS decrypts. On system 23+, `OpenDataStorageByPath` opens a content's RomFS by its
  path. nx2-recomp's `layered/container_probe.c` checks whether it takes an NCA inside an NSP or XCI on the SD card, and
  whether a ticket is needed.
  - **If it does**: the RomFS is a storage, not an SD file, and the resident would have to read from it. That is a change in
    the resident.
  - **For add-on content**: the module could hand that storage to the game as it is (step 3 above), with no change in the
    resident.
