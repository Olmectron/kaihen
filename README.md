# kaiHEN改変

kaiHEN改変 is a homebrew environment and minimal custom firmware for Switch 2.

## About this fork (nx2)

This branch, `nx2-20261201`, is ouncebrew's kaiHEN `20261201` with a few
additions for tools that run a game from SD card files (nx2-layered,
nx2-flow). A title folder that doesn't use them behaves exactly as with stock
kaiHEN. All of them are marked "(nx2 fork)" in the code.

| In `sdmc:/kaihen/contents/<id>/` | Effect |
| --- | --- |
| `romfs.layer.bin` | With `romfs.replace`: a second RomFS image, one file, laid over `romfs.bin` and under the loose files of `romfs/` (an update kept apart from the base, or a mod packed as an image). One whose header doesn't fit its size is left out. |
| `romfs.whole` | The earlier fork's name for `romfs.replace`, taken as it. |
| `nx2.ini` | Where the title's RomFS mods are read from, so that files kept elsewhere on the SD card need not be moved into this folder (see below). |

`nx2.ini` (paths start at the SD card's root; `;` or `#` start a comment):

```ini
[romfs]
image = /nx2/game/romfs.bin       ; instead of romfs.bin (a file or a folder of parts)
replace = 1                       ; the image replaces the game's RomFS (as romfs.replace)
layer = /nx2/game/update.bin      ; instead of romfs.layer.bin
dir = /nx2/game/mods/A/romfs      ; loose files, instead of romfs/ (up to 5;
dir = /nx2/game/mods/B/romfs      ;  a file in several is taken from the last)

[saves]
dir = /nx2/game/saves             ; read by tools; not used by HEN yet
```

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
- The branch `nx2-usb-romfs-autoloader-20261202.1` is the same on
  SeanHeuc/kaihen `20261202.1`.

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
- `attach/`: a small module that LayeredFS adds to Switch 2 games, so that
  plugins can reach the running game. See `attach/README.md`.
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

With Docker (or Podman), in the devkit's image.

```sh
docker build --output out .
```

writes `out/ro/main`, `out/hen/main`, `out/attach/subsdk`,
`out/bootstrap.bin` and `out/libkaihen/`.

```sh
docker build --build-arg RELEASE=1 --output out .
```

writes the release, `out/kaiHEN.zip`. Its `sdcard/` folder is the SD card:
nx-hbmenu (`sdcard/hbmenu.nro`), RO, kaiHEN and nx-hbloader
(`sdcard/kaihen/bin/ro/main`, `sdcard/kaihen/bin/hen/main`,
`sdcard/kaihen/bin/game/main`), the attach module
(`sdcard/kaihen/bin/attach/subsdk`), OunceShell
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
