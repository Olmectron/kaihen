# HEN

HEN is the resident homebrew environment. The native bootstrap starts it
and hands it the sessions it keeps for the whole boot: the FS proxy root,
FS's SM session and the process handles for game launches. Once startup is
over, HEN starts the plugins in `/kaihen/plugins` itself, as it does after a
reload, and writes `/kaihen/plugin-status.txt` (`../libkaihen/PLUGINS.md`).
Build it with `make` in kaiHEN (or `make -C hen`);
`sh hen/test.sh` runs its host tests.

One thread serves HEN's IPC and runs game arming as resumable steps. A
synchronous service call on that thread pauses the whole loop, so keep slow
work off it.

## Configuration

HEN reads `sdmc:/kaihen/config/kaihen.ini` once, when the bootstrap gives it
the FS root, before game arming, LayeredFS and the log sink start. It is an INI file, as
Atmosphère's configuration files are: `[section]` lines, then `key = value`
lines. A line that starts with `;` or `#` is a comment, and so is the rest
of a line after a `;` that follows a space. Without the file, or for a
missing key or a value that does not parse, HEN uses the default
(`source/config.hpp`). Changes apply at HEN's next start.

| Section | Key | Default | Values |
| --- | --- | --- | --- |
| `layeredfs` | `enabled` | `1` | `1`/`true`: HEN installs LayeredFS and games get their mods. `0`/`false`: no mods. |
| `modules` | `attach` | `1` | `1`: LayeredFS adds kaiHEN's attach module to every 64-bit game, so that RO holds the game's process handle while it runs and plugins can reach the game, and the modules that running plugins add to games (`../attach/README.md`). `0`: games run unchanged. Needs LayeredFS. |
| `modules` | `creport` | `1` | `1`: LayeredFS adds kaiHEN's creport replacement to the system's `creport` as its `rtld`, so that a crashing program leaves a full report in the error log (`../creport/README.md`). `0`: `creport` runs unchanged unless a mod gives it an `rtld` of its own. Needs LayeredFS. |
| `hbloader` | `override_key` | `R` | The button that, held when a game starts, opens hbmenu: `A`, `B`, `X`, `Y`, `LS`, `RS`, `L`, `R`, `ZL`, `ZR`, `PLUS`, `MINUS`, `DLEFT`, `DUP`, `DRIGHT` or `DDOWN`, as in Atmosphère's `override_config.ini`. Atmosphère's `!` (hbmenu unless the button is held) is not supported. |
| `log` | `sd` | `0` | `1`/`true`: HEN appends its diagnostics to `sdmc:/kaihen/hen-log.txt` every two seconds. `0`/`false`: no log. |
| `diag` | `heartbeat` | `0` | (nx2 fork) The seconds, 1 to 3600, between two lines that HEN appends to `sdmc:/kaihen/heartbeat.txt`; `0`: none. See below. |
| `rescue` | `buttons` | `0` | (nx2 fork) `1`/`true`: L + R + ZL + ZR + down held for five seconds on one controller ends the running application. See below. |
| `rescue` | `file` | `0` | (nx2 fork) `1`/`true`: a file `sdmc:/kaihen/end-application`, put there over the network, does the same; HEN deletes it. |
| `diag` | `reads` | `0` | (nx2 fork) `1`/`true`, with `heartbeat`: LayeredFS notes the reads it is serving, and the heartbeat writes the slow ones. Needs the fork's RO. |

A game's own section, `[game.<program ID>]` with the program ID in 16 hex
digits, overrides the global keys for that game. It can set `attach`. HEN
keeps up to 64 game sections.

For example:

```ini
[layeredfs]
enabled = 1

[hbloader]
override_key = ZR

; Every game but Ocarina of Time gets the attach module.
[game.0400486024dec000]
attach = 0
```

`[log] sd` queues new lines in a fixed-size buffer and appends them to
`sdmc:/kaihen/hen-log.txt` every two seconds; a log over 1 MiB is started
afresh at HEN's first write. It is off by default, and nothing is kept then.

`[diag]` (nx2 fork) is for a game that stops answering where no PC watches
the console. With `heartbeat = 5`, a thread of HEN's appends a line to
`sdmc:/kaihen/heartbeat.txt` every five seconds, with the time since the
console started and how long the write before took. After a stop, the last
line tells when the card stopped taking writes: lines that end where the
game stopped mean that FS or the card stopped, and lines that go on mean
that they did not. The file starts anew past 512 KiB. With `reads = 1` as
well, the LayeredFS resident notes each read it is serving, of the game's
RomFS and of a file of the card for it, and the heartbeat adds the count,
the longest read and every read that has been in flight for over a second
(`IN FLIGHT`). The notes start with the first game that has mods. Both are
off by default, and a change applies at HEN's next start.

`[rescue]` (nx2 fork) is for an application that hangs with HOME dead too.
HEN is a process of its own and goes on running then, so a thread of its own
asks PM to end the application: the console shows its "the software was
closed" message and goes back to HOME. `hen-log.txt` says who asked and what
was ended. It cannot help when a system module aborts, as that stops the
whole console. Both ways are off by default.

## Control interface

The bootstrap and RO use the control interface (`common/control.h`, HEN's
own CMIF commands). It adopts the sessions and handles above, creates
homebrew sessions, starts game arming and reports its state, and, for each
plugin, creates an SM proxy session and a clone of the FS root.

## Homebrew interface

Homebrew programs get a HEN session through RO
(`kaihenOpenHomebrewSession` in `libkaihen/include/kaihen.h`). Its
commands are declared in `libkaihen/include/kaihen/protocol.h`, protocol
version 15:

| Command | Returns |
|---|---|
| 0 `GetStatus` | HEN's process ID, protocol version and startup result |
| 16 `GetFilesystemRoot` | a new clone of the FS proxy root |
| 17 `GetSettingsSession` | a new clone of HEN's `set:sys` session |
| 18 `GetProcessHandle` | a copy of the caller's process handle |
| 19 `GetServiceManager` | a new session on HEN's SM proxy |
| 20, 21 `GetPluginCount`, `GetPluginName` | the plugins that publish IPC |
| 22 `OpenPlugin` | a new session with a plugin |
| 23 `GetLoaderRoot` | a new clone of the fsp-ldr root |
| 24 `GetLayeredFsStatus` | the built-in LayeredFS resident's status |
| 25 `GetApplicationLaunchStatus` | the application creation hook and the last resume |
| 26 `GetCurrentGameProcessHandle` | a copy of the current application's retained process handle, when RO has supplied one |
| 27 `GetFilesystemProcess` | a copy of FS's process handle, for `kaihen/patch.h` |
| 28 `AddGameModules` | nothing; games that start get the modules of a folder on the SD card while the session is open (`../attach/README.md`) |
| 100 `RunPluginAction` | nothing; HEN starts, stops or restarts a plugin |
| 101 `GetPluginActionStatus` | the progress and result of the last plugin action |
| 102 `GetRunningPluginName` | the running plugins, with or without IPC |
| 103 `GetPluginProcess` | whether a plugin runs, and its process ID |
| 105 `GetReloadStatus` | the progress and result of the last reload |
| 106 `CancelReload` | nothing; withdraws a reload that has changed nothing yet |
| 107 `ReloadHenFromApplication` | a session with the new HEN, which replaces this one while the calling application stays open |

A HEN without commands 28, 100 to 103 or 105 to 107 answers `KAIHEN_RESULT_UNKNOWN_COMMAND`.

The FS root is already initialized. libounce installs it as the `fsp-srv`
override and clones it without sending `SetCurrentProcess`, which would
change the process identity that FS uses for every holder of the root.

`GetCurrentGameProcessHandle` compares the live application PID from
`pm:dmnt` with the handles that RO supplied to HEN. It returns NotFound for
a stock game that has not opened a kaiHEN homebrew session. The copied handle
identifies the target; memory mapping still depends on the caller's syscall
permissions and the target memory region. RO's ro:dmnt service gives the
handle of a game that has only an ldr:ro session, and reads and writes the
game's memory (`kaihenGetApplicationProcess` and the functions after it in
libkaihen's `kaihen.h`). HEN does not ask RO for it: RO waits on HEN while it
creates a homebrew session, so a request from HEN to RO at that moment would
stop both.

The loader passes each libounce Switch 2 program a clone of the fsp-ldr
root as its `fsp-ldr` override, so `fsldrInitialize` and
`fsldrOpenCodeFileSystem` work as on Switch 1. libounce does not send
`SetCurrentProcess` on the override either: every clone shares the system
Loader's object. A program without libounce's Switch 2 mark gets no
override.

## Reloading HEN

HEN can replace itself without a restart of the console
(`source/hen_reloader.cpp`). A homebrew app asks for it with
`ReloadHenFromApplication` and stays open meanwhile. It must then close to
the HOME Menu: hbmenu's sessions with the old HEN are gone.

1. HEN starts the new HEN beside itself, as it starts a plugin, and copies it
   every handle that the bootstrap gave. Up to here a failure ends the new
   process and the old HEN goes on. So does closing the app that asked, or
   `CancelReload`. From step 3 on the reload finishes without the app.
2. It stops the plugins. If the reload fails before LayeredFS changes, the old
   HEN starts them again.
3. With Loader's FS requests held, it removes LayeredFS's entry branches from
   FS, waits until no FS worker is in the resident, and removes the rest. The
   6 MiB that LayeredFS added to FS's heap stay, and the new HEN uses them
   again, so FS does not grow with each reload. Only a HEN that needs a larger
   region adds its own.
4. It points RO at the new HEN and exits.
5. The new HEN replaces RO (`source/ro_reloader.cpp`): it starts
   `/kaihen/bin/ro/main` beside the running RO, ends that one, and connects to
   the new one. Up to the old RO's end a failure leaves it running.
6. It reads `kaihen.ini`, installs its own LayeredFS and starts the plugins
   in `/kaihen/plugins` as at boot, without those whose folder has
   `flags/manual.flag`.

When LayeredFS cannot be removed completely, the new HEN runs without mods
until the console restarts. `/kaihen/hen-reload.txt` has the last reload's
result. The bootstrap only runs when the console starts, so there is nothing
of it to reload. The first installation of a HEN that can reload needs a
restart.

## SM proxy

Programs never receive FS's SM session: SM closes a session after a request
it cannot process, and a shared session would then take SM from every
program until HEN restarted. Each program gets its own session on HEN's SM
proxy (`source/sm_proxy.cpp`), served on a thread of its own so that a
lookup that waits does not stop HEN's main loop. The proxy answers
RegisterClient and DetachClient itself and forwards GetServiceHandle to SM
as a request it builds from the decoded arguments; it refuses
RegisterService and UnregisterService. A request it cannot decode closes
only that program's session.

## Game arming

When the player holds R while starting a native game, HEN lets the game's
process start with the homebrew loader in place of the game. The first such
launch runs the game normally while HEN saves its signed policy to the SD
card; later launches start hbloader, which runs hbmenu. Only a Switch 2
(04) program supplies that policy: a Switch 1 game, or a Switch 2 Edition
running its Switch 1 program, is served through LayeredFS's rtld and needs
no saved policy. A saved policy that is not a Switch 2 program's is ignored,
so an SD card left with a Switch 1 policy by an older kaiHEN heals itself on
the next native R launch.

R must be held until the game starts. HEN parks Loader only while R is held
and no application runs, so R pressed in a game, or let go in the HOME Menu,
does nothing.
