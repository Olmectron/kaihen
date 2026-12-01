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

A Switch game asks for its add-on content through `aoc:u` (how many, which indexes) and reads each one's RomFS with `fsp-srv`
`OpenDataStorageByDataId` (its id is the base's + 0x1000 + index). A game run in another title's place gets that title's
installed add-on content, or none.

The plan, in the stand-in module (it already sees every request the game's SDK sends):

1. `nx2.ini` lists the add-on content: `[aoc]` with `<index> = <path>` lines, each an extracted RomFS image (`romfs.bin` of
   that DLC).
2. `aoc:u` (count, list, base id, prepare) is answered with those indexes; its "list changed" event never signals.
3. `OpenDataStorageByDataId` for one of those ids is answered with a storage of the module's own, whose reads are reads of
   that file on the SD card (through HEN's full-access session, as in `SAVES.md`).

Every DLC is then one file; the count is up to the game.

On **Switch 2**, a native game's add-on content comes in the same NUP as the game (package kind 2). The same answers apply:
the tool lists each package's RomFS image in `[aoc]`. A Switch 2 game reads add-on content through the same two services.

What has to be checked on a console first (the same as for saves):

- that a game module gets HEN's session and the SD card;
- the `aoc:u` commands of the SDKs at hand.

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
