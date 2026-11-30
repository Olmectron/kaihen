# kaiHEN改変

kaiHEN改変 is a homebrew environment and minimal custom firmware for Switch 2.

## About this fork (nx2)

This is a fork of [ouncebrew/kaihen](https://github.com/ouncebrew/kaihen).
This branch, `nx2-whole-romfs-autoloader-1.4`, is based on the kaiHEN that
[civ-autoloader](https://github.com/SeanHeuc/civ-autoloader) v1.4-beta
installs ([SeanHeuc/kaihen](https://github.com/SeanHeuc/kaihen) release
`20261130.1`, `1c9cada`: Switch 1 and Switch 2 Edition games open hbmenu
with R through nx-hbloader as their `rtld`, with no donor package): use it
with that release's RO and bootstrap, which are not changed here. Its R
launch is upstream's, untouched. Branch `nx2-whole-romfs-autoloader` has
the same changes on civ-autoloader v1.3-beta's kaiHEN (`8e45aba`), and
branch `nx2-whole-romfs` on ouncebrew's `20261128.1`, each for its own RO
and bootstrap. A HEN from one base with the other base's RO
and bootstrap started and ran games, but R did not open hbmenu. It changes
only HEN's LayeredFS views, for tools that run a game from SD card files
(such as nx2-layered). Everything else is stock kaiHEN, and a game folder
that does not use the new files behaves exactly as with stock kaiHEN.

What it adds, in `sdmc:/kaihen/contents/<folder-id>/`
(details in [`layeredfs/README.md`, "Whole RomFS"](layeredfs/README.md#whole-romfs-nx2-fork)):

| File | Effect |
| --- | --- |
| `romfs.whole` | Empty. `romfs.bin` becomes the game's whole RomFS, in place of the installed one, whatever its file count. Per game: a folder without it is unchanged. |
| `romfs.layer.bin` | Optional, with `romfs.whole`: a second RomFS image laid over `romfs.bin`, such as an update's RomFS kept apart from the base. |
| `romfs/` | Loose files, as always; with `romfs.whole` they lie over both images. |
| `exefs/main.npdm.srs.<8 hex digits>` | Empty. The title's own `main.npdm` is served with its system resource size (the word at 0x14 of its META header: the memory the kernel keeps for the process's objects) set to that hexadecimal value, in bytes. Nothing else of it changes. See [System resource size](layeredfs/README.md#system-resource-size-nx2-fork). |

Why: a normal view keeps one range per file it lays over the installed
RomFS, so a `romfs.bin` holding a whole game of many files (186,808 in one
case) did not fit the 6 MiB of view space, and the game ran without it.
And a game run with another title's `main.npdm` gets that title's system
resource size: a game that asks for more than the title keeps closed as it
started (16 MiB asked, none kept).

The changes, all marked "(nx2 fork)" in the code:

- `hen/source/layeredfs_snapshot.cpp`: `buildWholeSnapshot`, the whole-RomFS
  view: the layer and the loose files composed over `romfs.bin` as the base.
- `layeredfs/romfs_whole.cpp`, `.hpp`: the view's ranges: every byte that
  would read the installed RomFS reads `romfs.bin` instead.
- `hen/source/layeredfs_views.cpp`, `layeredfs_install_plan.hpp`,
  `layeredfs_service_catalog.*`: finding and opening `romfs.whole` and
  `romfs.layer.bin`.
- `hen/source/layeredfs_controller.*`: `status.txt` says when a game used
  them.
- `layeredfs/romfs_whole_test.cpp`, `romfs_whole_test.py`, and the
  Makefile's `whole-test`: the host check.
- `layeredfs/codefs_mount.*` (the `main.npdm.srs.<hex>` name, read as a
  mark, never served), `codefs_runtime.cpp` and `codefs_ips_runtime.cpp`
  (`main.npdm` opened from the title and served through a virtual file that
  reads it and changes those 4 bytes, as an IPS patch is served): the system
  resource size.

Tested on a Switch 2 with kaiHEN 20261128.1: a game installed at version 0
loaded its version 2 RomFS of 186,808 files through `romfs.whole` (one
range); R still opened hbmenu. The layer has passed the host check and
awaits a test on the console. The system resource size was tried on the
autoloader branch: a game asking for 16 MiB, run over a title keeping none,
closed at once without it and started with it.

### Installing and going back

Only HEN changes: replace `sdmc:/kaihen/bin/hen/main` with this fork's
`hen/build/main`, after keeping the original (for example as
`main.orig`), and restart the console. To go back, put the original back
and restart. The bootstrap writes HEN's package from `main` at each start;
nothing is installed to the system.

### Building it

Build HEN against the same libounce as the kaiHEN release it replaces:
release `20261128.1` lists libounce `20261127-1` in
`sdmc:/kaihen/system.json`. HEN links libounce statically. With the matching
libounce, ouncebrew's sources build to its release's HEN byte for byte except
for the build ID; the autoloader's build to a HEN of the same segments and
strings, its instructions scheduled differently (another compiler).

```sh
make -C hen LIBOUNCE=/path/to/libounce-20261127
```

Replace only `sdmc:/kaihen/bin/hen/main`, and use the HEN of the branch whose
base matches the card's RO and bootstrap (see above): that mismatch, not the
fork's changes, is what kept R from opening hbmenu in the first tests.

The fork also keeps HEN's segments where its base has them (on this branch:
text from 0, read-only data from `0x3e000`, data from `0x50000`). That is
not known to be needed, but it costs nothing: two of the objects this fork
changes are built with `-Os` (`FORK_SIZE_FLAGS` and `FORK_OBJECTS` in
`hen/Makefile`; same code, built for size), and the build stops when the
segments move (`make -C hen check-layout`; `FORK_LAYOUT=any` skips it).

## Warning

It's still a work in progress, and might have bugs.

We allow full access to the system, including the system NAND. A malicious
homebrew might write to your Switch 2 and brick it forever, so be warned.

## Components

- `ro/`: an `ldr:ro` service. It maps NROs into its clients' processes,
  publishes JIT code for them, and gives initialized clients a session with
  HEN.
- `bootstrap/`: the startup program. It starts HEN and the plugins, hands
  them the sessions they keep, and connects RO to HEN.
- `hen/`: HEN service. It starts the homebrew loader when a
  native game is opened with R held, gives each program its own session on
  an SM proxy, and serves the homebrew interface. See `hen/README.md`.
- `layeredfs/`: game mods from the SD card. HEN installs it into the FS
  process when it starts. See `layeredfs/README.md`.
- `libkaihen/`: kaiHEN's homebrew API, with added JIT support.
- `common/`: code and protocol definitions.

## Starting it

HEN is started from various acquisition tools available for Switch 2. Run a
native game by holding R. The second launch and onwards will launch into
hbmenu. Holding R on a 64-bit Switch 1 game, or on a Switch 2 Edition that
runs as one, opens hbmenu too, while LayeredFS is on.

A Switch 1 game started with R held launches into hbmenu when a donor
package is on the SD card: its own at `/kaihen/bin/s1/<program ID>.nsp`, or
the shared `/kaihen/bin/s1/default.nsp` built from another Switch 1 game (see
`hen/README.md`). Without one it starts normally. A Switch 1 game does not
need a native game to have been launched first. HEN records the hbloader's
hash in `/kaihen/bin/s1/default.stamp` and clears the donors when
`game/main` changes, so an update rebuilds them with the current hbloader.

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

With Docker (or Podman), in the devkit's image.

```sh
docker build --output out .
```

writes `out/ro/main`, `out/hen/main`, `out/bootstrap.bin` and
`out/libkaihen/`.

```sh
docker build --build-arg RELEASE=1 --output out .
```

writes the release, `out/kaiHEN.zip`. Its `sdcard/` folder is the SD card:
nx-hbmenu (`sdcard/hbmenu.nro`), RO, kaiHEN and nx-hbloader
(`sdcard/kaihen/bin/ro/main`, `sdcard/kaihen/bin/hen/main`,
`sdcard/kaihen/bin/game/main`), OunceShell
(`sdcard/switch/ounceshell/ounceshell.nro`, a file manager with an FTP server), and the
shared libraries of dynamically linked programs from the devkit's packages
(`sdcard/kaihen/lib/`), all built at the commits that the Dockerfile names.
The acquisition tool also reads RO from there during startup. It reads
`bootstrap.bin` itself, and that file does not go on the SD card. `licenses/` has the licenses of
everything in the zip.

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

Thanks to

- All kaiHEN改変 private beta testers.
- r/switch2hacks discord for a place to do and share research.
