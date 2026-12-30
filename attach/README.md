# attach

kaiHEN's attach module, `build/subsdk`. The release installs it as
`sdmc:/kaihen/bin/attach/subsdk`, and LayeredFS adds it to the code of every
64-bit game, Switch 2 or Switch 1, as one more `subsdk` while
`[modules] attach` is on (`../hen/README.md`). It is on by default: plugins
that reach the running game, such as a cheat engine, need it; `attach = 0`
turns it off for every game or for one.

rtld runs the module's initializer before the game's `main`. It opens
`ldr:ro` and sends `KaihenRoCommand_AttachProcess` with the game's process
handle. RO holds the handle while the session is open, which is for as long
as the game runs, so plugins find the game through `ro:dmnt`'s
`GetApplicationProcess` (`../libkaihen/PLUGINS.md`). The session is not the
game's NRO context, so the game can still use `nn::ro`.

A process can hold one connection to the `sm:` port at a time, and the
game's SDK already holds it. The module therefore gets `ldr:ro` through the
SDK's own `nn::sm::Initialize`, `nn::sm::GetServiceHandle` and
`nn::sm::Finalize`, which rtld binds when it relocates the module. They are
weak imports: a game whose SDK lacks them starts without the module's work.

On Switch 2, Loader loads `subsdk0`, `subsdk1` and so on up to the first
missing one, so LayeredFS puts the module in the next free slot.

The module is linked as a shared object without startup files
(`attach.ld`, `source/crt0.s`): MOD0 at the start, `kaihenAttachInit` as its
`DT_INIT`, and no symbols of its own visible to the game.

## Core load

The module does not measure the game's cores. A plugin may run on cores 0-7
(`../libkaihen/PLUGINS.md`) and reads each core's idle ticks itself.

## Plugins' modules for games

A plugin can have modules added to games. It opens a HEN session and sends
`HenHomebrewCommand_AddGameModules` (`henAddGameModules` in `kaihen.h`) with a
folder on the SD card, such as `/SaltySD`. While that session is open, every
game that gets kaiHEN's module also gets, in the subsdk slots after it and in
this order:

```
<folder>/
├── core.nso
├── plugins/
│   ├── *.nso                  every game
│   └── <program ID>/*.nso     one game
└── exceptions.txt
```

The path is absolute, at most 63 characters, without a slash at its end. Other
files in the folder are left alone. The files of a folder go by name. `<program ID>` is the game's folder name in
`/kaihen/contents/`: 16 hex digits, the last three zero. Every part is optional.

A line of `exceptions.txt` that starts with a program ID keeps the modules in
`plugins/` out of that game. With an `X` before the ID, `core.nso` is kept out
too. The rest of the line is free for a note.

The session closes when the plugin ends, so stopping the plugin is enough to
turn its modules off. All of this applies when a game starts; a running game
keeps its modules. `[modules] attach = 0` turns the modules off as well, for
every game or for one.

A module is an NSO linked like kaiHEN's: 64-bit, MOD0 at the start, and a
`DT_INIT`, if it has one, that sets up its work and returns, because the game's
`main` waits for it. A game has ten `subsdk` slots for its own modules, its
mod's, kaiHEN's and the plugins'; those that find none free are left out. A
file that is not an NSO is left out as well.

At most four folders can be added at a time, each once. A kaiHEN without the command
answers `KAIHEN_RESULT_UNKNOWN_COMMAND`.

kaiHEN's module does not count the game's frame rate: that is a plugin's
work.

Homebrew runs in hbloader's process instead of a game's, so no module is
there. kaiHEN's hbloader keeps a frame rate block for it
(`release/patches/hbloader-frame-counter.patch`).
