# standin (nx2 fork)

A fallback for services the console refuses a game, `build/subsdk`. A tool
that runs a game over another title's description (its `main.npdm`), such as
nx2-layered, adds it to the game's ExeFS as one more module
(`sdmc:/kaihen/contents/<id>/exefs/subsdk9`; LayeredFS gives it the next free
slot). Stock kaiHEN loads it as any mod's module.

It only acts when SM refuses a service ("not allowed", `0x1015`). Then,
instead of the refusal that makes the game's SDK end the game, the game gets
a session of the module's own that answers every request with "done,
nothing" (sockets: the network is down; name lookups: no such host; bcat: no
such file). What the game does with that service doesn't work; the game goes
on. Every other request reaches the kernel as before.

## How

rtld runs the module's initializer before the game's `main`. It finds the
game SDK's code (the region of `nn::sm::GetServiceHandle`) and the system
calls in it that take a handle: send a request (`0x21`, `0x22`), close
(`0x16`), clear and reset (`0x12`, `0x17`) and wait (`0x18`). Through RO
(`kaihenAttachProcess`, `kaihenWriteCode`) it writes a trampoline for each in
its own code, then replaces each call with a branch to its trampoline; every
call is checked to be the instruction expected before any is written. The
module's handles have a bit no kernel handle has (`0x4xxxxxxx`), so a call on
one is answered by the module and never reaches the kernel; the others go to
the kernel unchanged (`source/hooks.s` keeps every register the call keeps).

Nothing is patched (the game runs as without the module) when the SDK has no
SM client, RO can't be reached, or the SDK has more than 64 such calls.

Not stood in for: services without which nothing works (graphics, input,
files, applets, audio, settings, time and the like). Their refusal stays.

## The startup logo

A title's control data says who takes the console's startup logo off the screen: the console, or the title. In place of a title
that does it, a game that leaves it to the console kept the logo over its picture as long as it ran. The module asks for the
logo's end: in a Switch 2 game through its own applet session, a second after its first frame; in a Switch game, whose session
the console's compatibility modules keep, through the SDK's `nn::oe::FinishStartupLogo`, six seconds after the start. A game that
does it by itself is not disturbed.

## The game's language

The system tells a game the console's language, or the nearest one of those in the control data of the title it started. In
another title's place those are that title's: a game with British English alone was told American English, looked for files it
doesn't have, and ended. The installing tool writes the game's own languages (the `SupportedLanguageFlag` of its `control.nacp`)
after the 16 bytes `NX2STANDIN-LAN1\0`: a `u32` with them, a `u32` reserved, and eight bytes for a language's code to be told in
place of the console's (zeros: the console's). The answer to `GetDesiredLanguage` is then changed when it is one the game doesn't
have (`source/gamelang.h`). A Switch game's is not seen by the module, and stays.

## The game's service list

An SDK often asks for the fuller form of a service first (`nifm:a`) and
settles for another (`nifm:u`) when that is refused. The module must leave
those refusals alone. Its data segment is stored uncompressed (`nso_plain.py`)
and holds `standinAllowed`: after the 16 bytes `NX2STANDIN-SAC1\0`, a `u32`
count, a `u32` reserved, then up to 192 names of 8 bytes, zero-padded. The
installing tool writes there the services of the description the game runs
under. A refused service is then stood in for only when no other form of its
name is on the list. Without a list, the forms SDKs ask for first (`:a`,
`:s`, `:sys`, `:m`, `:r`) are left refused.

## Building

```sh
make
```

needs Python 3 for `nso_plain.py` (`make PYTHON=...`).
