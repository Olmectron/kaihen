# kaiHEN (改変)

kaiHEN (改変) is a homebrew environment and minimal "custom firmware" for Switch 2.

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
