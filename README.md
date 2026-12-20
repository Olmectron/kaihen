# kaiHEN (改変)

kaiHEN (改変) is a homebrew environment and minimal "custom firmware" for Switch 2.

## About this fork (nx2)

This branch, `nx2-1.0.0`, is
[ouncebrew/kaihen](https://github.com/ouncebrew/kaihen) `1.0.0` (crash
reports, plugins on all cores, code views for system programs) with a few
additions for tools that run a game from SD card files (nx2-layered,
nx2-flow). A title folder that doesn't use them behaves exactly as with stock
kaiHEN. All of them are marked "(nx2 fork)" in the code.

It changes two of kaiHEN's files, `kaihen/bin/hen/main` and
`kaihen/bin/ro/main`; the rest of the card is `1.0.0`'s own, and must be
that version. The earlier line of the same work, on SeanHeuc/kaihen
`20261208.1`, is the branch `nx2-usb-romfs-autoloader-20261208.1`.

### What this branch changes over kaiHEN 1.0.0

| Change | Where | What it is for |
| --- | --- | --- |
| **The game's image stays open between reads** | `layeredfs/romfs_path_source.cpp` | Every read of `romfs.bin` used to open the file, read and close it again (about 4 ms a read on the console it was measured on). The file is now opened once and kept. Measured there: a game's videos went from stuttering (250 reads a second) to smooth, loading reached 1800 to 2900 reads a second, and one game's start went from about a minute to about 15 seconds. |
| The kept file is given back | same file, `layeredfsCloseImageFiles()` | It is closed when the game's storage is retired, so the image can be renamed or deleted once the game is closed. A kept file whose read fails is closed and opened again once before the read is given up. Tried on a console: closing a game, and sleeping for 4, 6 and 30 minutes in the middle of a video. |
| `romfs.whole`, `romfs.layer.bin`, `nx2.ini` | `layeredfs/`, `hen/source/` | As below: a whole RomFS image, a second image over it, and files named where they are. |
| An image on a USB drive or a PC (`usb:/`, `net:/`) | `usbms/`, `hen/source/net_client.cpp`, `ro/source/fs_memory.cpp` | As below. This is the part that changes RO. Loose mod files and these two sources are read as before: only an image on the SD card is kept open. |
| `[rescue]` in `sdmc:/kaihen/config/kaihen.ini` | `hen/source/rescue.cpp` | Off unless asked for. `buttons = 1`: L + R + ZL + ZR + down, held for five seconds, ends an application that hangs; `file = 1`: so does a file `sd:/kaihen/end-application` put there over the network. |
| `[diag]` in `sdmc:/kaihen/config/kaihen.ini` | `hen/source/diag.cpp`, `layeredfs/read_diag.cpp` | Off unless asked for. `heartbeat = 5` writes a line to `sd:/kaihen/heartbeat.txt` every 5 seconds while a game runs; `reads = 1` adds the game's reads to it: how many, the longest one, how many failed (with the last one's result, offset and size) and how many times the kept file was opened again. For reports of freezes and stutter. |
| `sd:/kaihen/layeredfs/status.txt` | `hen/source/` | After each start: which files served the game and whether the view was made, or why not. |
| `tools/hen-reload` | a program for hbmenu | Asks HEN for its reload, and shows each step. |

Known limits of this build:

- **A HEN reload with `[diag] reads = 1` leaves LayeredFS off** until the
  console restarts (the fork's own guard: the diagnostics' pages are still
  mapped in FS). With `reads` off the reload wasn't tried.
- A reload reported that RO wasn't replaced (result 0x1759) on the one
  console it was tried on. Restart the console after replacing these files.
- A sleep of days was not tried, nor a USB drive or a PC with this build
  (that code is the same as on the `20261202.1` branch).
- `layeredfs`'s resident runs inside FS from read-only pages of a fixed size
  (`BUILTIN_CODE_SIZE`): the state it changes lives in `ResidentRoot`, which
  holds kaiHEN's words and the fork's (0x98 of 0xa0 bytes), so HEN places it
  0x20 lower in its page than stock kaiHEN does (`VersionRootOffset`).

Tests: `make -C layeredfs test` on a PC includes
`build/romfs-path-source-test`, which reads two images from several threads
while they are opened, closed and replaced, and fails if a read ever gets
another image's file.

| In `sdmc:/kaihen/contents/<id>/` | Effect |
| --- | --- |
| `romfs.layer.bin` | With `romfs.replace`: a second RomFS image, one file, laid over `romfs.bin` and under the loose files of `romfs/` (an update kept apart from the base, or a mod packed as an image). One whose header doesn't fit its size is left out. |
| `romfs.whole` | An empty file. As `romfs.replace`, `romfs.bin` stands in for the game's RomFS, but served the fork's own way (see "Whole and replace" below). With both files, `romfs.whole` wins. It is also found beside the image that `nx2.ini` names (`x.bin` has `x.whole`). |
| `nx2.ini` | Where the title's RomFS mods are read from, so that files kept elsewhere on the SD card need not be moved into this folder (see below). |

`nx2.ini` (paths start at the SD card's root; `;` or `#` start a comment):

```ini
[romfs]
image = /nx2/game/romfs.bin       ; instead of romfs.bin (a file or a folder of parts)
replace = 1                       ; the image replaces the game's RomFS (as romfs.replace)
whole = 1                         ; the same, the fork's own way (as romfs.whole); it wins over replace
layer = /nx2/game/update.bin      ; instead of romfs.layer.bin
dir = /nx2/game/mods/A/romfs      ; loose files, instead of romfs/ (up to 5;
dir = /nx2/game/mods/B/romfs      ;  a file in several is taken from the last)

[saves]
dir = /nx2/game/saves             ; read by tools; not used by HEN yet
```

### Whole and replace

Both make `romfs.bin` the game's entire RomFS, and both read it through the
same code inside FS. With either, an image whose header doesn't fit its
size (an incomplete copy) gets no view: the game then starts with its own
RomFS, and the status file says why. They differ in one thing:

| | `romfs.replace` (kaiHEN's) | `romfs.whole` (the fork's) |
| --- | --- | --- |
| Bytes of the view beyond the image's end (the padding between files laid over it, or the end of a game's RomFS that is longer than the image) | Read from the game's RomFS, or zero beyond it. | Read from the image's start: nothing is ever read from the game's RomFS. |

Those bytes belong to no file, so a game shouldn't read them either way;
`romfs.whole` is there to tell whether one does. After each start of a game
with mods, `sdmc:/kaihen/layeredfs/status.txt` says which of the two served
the image, and whether the view was made (`View: made; ...`) or not (`View:
NOT made, so the game reads its own RomFS: ...`, with the result, the step
that failed and the image's size).

### Highly experimental: an image on a USB drive or on a PC (branch `nx2-usb-romfs`)

**Try it at your own risk: no warranty, and no responsibility taken for any
damage or loss.** On this branch `image` may also name a RomFS image that
isn't on the SD card, read as the game runs:

```ini
[romfs]
image = usb:/Game/romfs.bin       ; on a USB drive (FAT32 or exFAT; a file or a folder of parts)
replace = 1

[romfs]
image = net:/Game/romfs.bin       ; on a PC of the local network, which serves it
net_host = 192.168.0.67:28380     ;  (nx2-flow companion's Serve games, or tools/net_image_server.py)
replace = 1
```

- It changes **HEN and RO**: HEN asks RO about FS's memory, so
  `kaihen/bin/hen/main` and `kaihen/bin/ro/main` of this branch go on the card
  together. The stock RO with this HEN reads images from the SD card only.
- `usbms/` is the USB mass storage reader (HEN's, and a tool's);
  `hen/source/net_client.cpp` is the PC's client, over `bsd:u`.
- `sd:/kaihen/layeredfs/usb-status.txt` says what the last game read from the
  drive or the PC: how much, how fast, and what failed.
- The drive must stay in, and the PC must keep serving, while the game runs.
- Older lines of the same work: `nx2-usb-romfs` (on the official
  `20261201.1`) and `nx2-usb-romfs-autoloader-20261202.1` (on SeanHeuc/kaihen
  `20261202.1`), without the image kept open.

Each key is optional; without `dir` lines the loose files still come from
`romfs/`. A folder that isn't there is skipped. `status.txt` says when the
last game had an `nx2.ini`, and when some of its lines weren't understood.
The ExeFS still comes from the title's `exefs/` folder.

`standin/` builds a module that tools add to such a game's `exefs/`: when the
console refuses the game a service, it hands the game a session of its own
that answers with nothing instead of letting the game end. See
[`standin/README.md`](standin/README.md).

Stock 20261201 already has what the earlier fork added for this
(`romfs.replace` for a whole RomFS image; a loose `main.npdm` with the
game's ACID and ACI0 for its header fields, such as the system resource size
and the main thread's stack size), so those are used as they are.

## Warning

kaiHEN is still a work in progress, and might have bugs.

kaiHEN allows full access to the system, including the system NAND. A malicious
homebrew might write to the NAND and brick your console forever, so be warned.

There are also various fake kaiHEN downloads going around, so please be careful!

## Components

- `ro/`: an `ldr:ro` service. It maps NROs into its clients' processes,
  publishes JIT code for them, and gives initialized clients a session with
  HEN.
- `bootstrap/`: the startup program. It starts HEN, hands it the sessions it
  keeps, and connects RO to HEN. HEN starts the plugins once startup is over.
- `hen/`: HEN service. It starts the homebrew loader when a
  native game is opened with R held, gives each program its own session on
  an SM proxy, and serves the homebrew interface. See `hen/README.md`.
- `layeredfs/`: game and system program mods from the SD card. HEN installs it
  into the FS process when it starts. See `layeredfs/README.md`.
- `attach/`: a small module that LayeredFS adds to Switch 2 games, so that
  plugins can reach the running game. See `attach/README.md`.
- `creport/`: a creport replacement that LayeredFS adds to the system's
  `creport`, so that a crashing program leaves a full report in the error log.
  See `creport/README.md`.
- `libkaihen/`: kaiHEN's homebrew API, with added JIT support.
- `common/`: code and protocol definitions.

## Starting it

HEN is started from various acquisition tools available for Switch 2. Run a
native game by holding R. The second launch and onwards will launch into
hbmenu. `sdmc:/kaihen/config/kaihen.ini` can change the button and turn
mods off; see [`hen/README.md`](hen/README.md#configuration). Holding R on a 64-bit Switch 1 game, or on a Switch 2 Edition that
runs as one, opens hbmenu too, while LayeredFS is on.

## Mods

kaiHEN loads game mods from the SD card, in a layout like Atmosphère's
LayeredFS. See [`layeredfs/README.md`](layeredfs/README.md).

## Developing homebrew

See the devkit repository,
[ouncebrew/ounce-devkit](https://github.com/ouncebrew/ounce-devkit), to
build homebrew. Existing Switch 1 homebrew that uses libnx and OpenGL or
Vulkan can be compiled for Switch 2 with it.

Homebrew and plugins are allowed access to all system modules fs can access,
so a large number of them.

## Building

With the Switch 2 devkit installed in devkitPro (see the devkit repository,
ouncebrew/ounce-devkit):

```sh
make
```

This builds RO (`ro/build/main`), HEN (`hen/build/main`), the bootstrap
(`bootstrap/build/bootstrap.bin`) and libkaihen (`libkaihen/build/`).
`make LIBOUNCE=DIR` can build against another libounce.

```sh
make sdout [BASE_ZIP=path/to/kaiHEN.zip]
```

writes `sdout/`, everything a console needs laid out as the SD card's root:
kaiHEN's own binaries and nx-hbloader built here, and nx-hbmenu, OunceShell, the
shared libraries (`kaihen/lib/`), `kaihen/system.json` and the licenses
(`kaihen/licenses/`) from a kaiHEN release zip, downloaded once from `BASE_URL`
(release `BASE_VERSION`) unless `BASE_ZIP` names a local one.

With Docker (or Podman), in the devkit's image.

```sh
docker build --output out .
```

writes `out/ro/main`, `out/hen/main`, `out/attach/subsdk`,
`out/creport/rtld`, `out/bootstrap.bin` and `out/libkaihen/`.

```sh
docker build --build-arg RELEASE=1 --output out .
```

writes the release, `out/kaiHEN.zip`. Its `sdcard/` folder is the SD card:
nx-hbmenu (`sdcard/hbmenu.nro`), RO, kaiHEN and nx-hbloader
(`sdcard/kaihen/bin/ro/main`, `sdcard/kaihen/bin/hen/main`,
`sdcard/kaihen/bin/game/main`), the attach module
(`sdcard/kaihen/bin/attach/subsdk`), the creport replacement
(`sdcard/kaihen/bin/creport/rtld`), OunceShell
(`sdcard/switch/ounceshell/ounceshell.nro`, a file manager with an FTP server), and the
shared libraries of dynamically linked programs from the devkit's packages
(`sdcard/kaihen/lib/`), all built at the commits that the Dockerfile names.
The acquisition tool also reads RO from there during startup. It reads
`bootstrap.bin` itself; `sdcard/kaihen/bootstrap.bin` is the same file, for
loaders that start kaiHEN from the card (Civ-Autoloader). `licenses/` has the
licenses of everything in the zip.

The host tests, `sh hen/test.sh` and `sh ro/test.sh`,
build with the host compiler and read libounce's headers from
`LIBOUNCE`.

## License

Copyright (c) 2026 kaiHEN contributors.

kaiHEN is licensed under the GNU General Public License, version 2 only
(GPL-2.0-only, `LICENSE`), with the exemption below. `libkaihen/` is ISC.

Each file names its license in an SPDX header.

Exemptions:

- [Nintendo](https://github.com/Nintendo) is exempt from GPLv2 licensing
  and may (at its option) instead license any source code authored for the
  kaiHEN project under the Zero-Clause BSD license.

Contributions to kaiHEN are accepted under these terms: GPL-2.0-only with
this exemption, or the permissive license of the part they change.

A special thanks goes to these people (in not particular order)
- Malev, for implementing Hot Reload, making all our lives easier
- kurumuz, for creating and mantaining this project originally
- All kaiHEN private beta testers.
- r/switch2hacks discord for a place to do and share research.
