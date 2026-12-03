// SPDX-License-Identifier: GPL-2.0-or-later

// A game started by the console itself in place of a title installed on it, through kaiHEN's LayeredFS: what the menu asks of
// it (lfs_run.c, on the console only). The game's code and files are moved into sdmc:/kaihen/contents/<the title's folder>/,
// the game's saves put in the title's, and the system asked to start the title. The next start of the menu puts it all back.
// The way it is done is nx2-layered's (lfs_core.h, lfs_donor.h, shared with it; its layered/launcher.c), with the game's
// folders given when it starts rather than built in.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// What kaiHEN says of its LayeredFS.
typedef struct {
    int answered;      // kaiHEN answered at all (the menu runs under it)
    int protocol;      // its protocol's version; LayeredFS came with 13 (kaiHEN 20261128)
    int phase;         // HenLayeredFsPhase (-1: not asked: a kaiHEN without it)
    int usable;        // games can be started through it now
    char why[240];     // when not usable: why, in words
} LfsSupport;
void lfs_support(LfsSupport* out);

/// A game to start.
typedef struct {
    const char* home;       // the game's own folder: exefs/ (or exefs.nsp) and romfs.bin (or romfs/), as the C library takes it
    const char* data;       // nx2-flow's folder of the game (sdmc:/nx2-flow/<id>): its log is written there
    const char* saves;      // the folder of its saves on the card, one folder per user in it
    const char* mods;       // a folder of files laid over the game's (moved in as romfs/), or NULL
    const char* name;       // as shown
    uint64_t title;         // the game's title id
    int kind;               // 1 a compatibility-mode game, 2 a native game, 3 an enhanced edition, 4 a 32-bit compatibility-mode
                            // game (lfs_donor.h)
    int aspace;             // a 32-bit game's address space (its main.npdm's flags, bits 1-3); -1 not known
    uint64_t save, journal; // the size of a user's save, and of its journal, the game asks for (0 0: not known)
    int mode;               // 0 automatic, 1 the title the homebrew menu was opened over, 2 at random, 3 the title in `chosen`
    uint64_t chosen;
    int self;               // it may run in place of its own installed copy
    int warned;             // the user was told the title's save is smaller, and goes on: don't stop for it again
    int bits_ok;            // a 32-bit game: the user was told the title's kind can't be read (twice), and goes on
    int whole;              // romfs.bin is to be served as the whole RomFS: an empty romfs.whole is made beside it (deleted when
                            // not set). Needs a kaiHEN fork; stock kaiHEN ignores it
    const char* self_saves; // when it runs in place of itself (its installed copy): a slot's folder swapped in as with any other
                            // title; NULL: the console's own saves, as they are (nothing swapped)
    uint64_t card_save;     // the game's saves on the card, the largest user's of any slot (bytes; 0: none): what its save size is
                            // taken from when nothing else tells it
    int ngc;                // the name filter's stand-in (the game folder's ngc-sdk.nso, nx2-layered's) put in as its sdk
    int standin;            // the service stand-in (sdmc:/nx2-flow/standin.nso, the kaiHEN fork's standin/) put in its code: a
                            // service the title doesn't allow is answered with nothing instead of refused (kaiHEN 20261201)
    int sdsaves;            // its saves served straight from its slot on the card by the stand-in module (the title's own saves
                            // not swapped): needs the module and kaiHEN 20261201; else, or when not set, swapped as before
    int svc_ok;             // the user was told the title doesn't allow services the game uses, and goes on
} LfsGame;

/// What a start would do, told before it: the title it would run in place of and how its save compares. Nothing is moved.
typedef struct {
    uint64_t donor;          // 0: none (`why`)
    char name[256];
    int self;                // the game itself (its installed copy)
    int random;              // taken at random: another may be taken at the start
    int card_out;            // its game card isn't in
    int bits_unknown;        // a 32-bit game, and whether the title is 32-bit can't be read
    int bits;                // the title's: 32, 64, or 0 not read (through kaiHEN's fsp-ldr)
    int standin_old;         // the stand-in module on the card is an earlier one: 1 it is; 2 and this game isn't started with it
    char services[400];      // the services the game uses that the title doesn't allow ("a, b"); empty: none, or not known
    int small;               // 1: the title's save is smaller than the game's; 2: the game's save size isn't known
    int note;                // how the game's save size is known: 0 its control data, 1 its saves on the card, 2 not at all
    uint64_t save, journal;  // the title's save (0 0: none yet)
    uint64_t need, need_journal;  // the game's (or, with small 2, a size most games fit in: what Y enlarges it to)
    char why[300];
} LfsPreview;
/// 0, or -1 with `why`. A save found small (or of unknown size) can then be enlarged with lfs_enlarge.
int lfs_preview(const LfsGame* g, LfsPreview* out);

/// Starts a game. 0: the system is starting the title: the menu is to end now, at once (svcExitProcess). 1: set up, and the
/// title can't be started from here (its game card isn't in): `msg` says what to do. 2: not started: the title's save is
/// smaller than the game's, or the game's size isn't known (`msg` says so; with `warned` set, it is started all the same). 3: a 32-bit game, and the title's kind
/// can't be read (`msg`; with `bits_ok`, it is started all the same). 4: the title doesn't allow services the game uses (`msg`;
/// with `svc_ok`, it is started all the same). -1: nothing done, `msg` says why.
int lfs_launch(const LfsGame* g, char* msg, size_t size);

/// The save of each user of the title the last start found too small (2 above), made as large as the game asks, each copied
/// to the card first. It can't be undone: asked first, in red. 0: done; -1: not all, `msg` says what.
int lfs_enlarge(char* msg, size_t size);

/// What an earlier start moved, put back (nx2-flow's, and nx2-layered's own). 0: done, or there was nothing; -1: not all
/// could be: `msg` says what. Its log is sdmc:/nx2-flow/layered-restore.txt.
int lfs_put_back(char* msg, size_t size);

/// What the work says as it goes (each line of its log) and each file it moves or copies: for a screen of its progress. NULL: none.
void lfs_hooks(void (*said)(const char* line), void (*copied)(const char* path));
/// Whether a start's moves are still in place (the menu then puts them back before anything else).
int lfs_in_place(void);

/// The titles a game of this kind can run in place of, the game's own installed copy among them when `self` is set: their ids
/// and names, at most `max`. -1 when the console's list of games can't be read.
/// Whether the HEN on the card reads a RomFS image from a USB drive (the USB build of the nx2 fork).
int lfs_hen_reads_usb(void);
/// (nx2-usb) Every title on the console, unfiltered: ids and names, at most `max`; -1 when the list can't be read.
int lfs_all_titles(uint64_t* ids, char (*names)[80], int max);
int lfs_titles(int kind, int aspace, uint64_t game, int self, uint64_t* ids, char (*names)[80], int max);
/// A game an earlier start left in a title's place with no record of it: lfs_launch answers 5 when it finds one where its own
/// game was to go. lfs_left tells what is known of it (0: none found), lfs_left_fits whether a folder can take it (it has none
/// of the parts the left game has, or isn't there yet), and lfs_left_back moves it there (0: done; the title's own mods, set
/// aside, come back too). The title's saves are left as they are.
typedef struct {
    uint64_t folder;  // the title's folder in kaiHEN's (its id)
    uint64_t title;   // the game's own id, from its main.npdm there; 0 when not known
    char home[256];   // the game's folder, when the nx2.ini there names it; "" when not known
} LfsLeft;
int lfs_left(LfsLeft* out);
int lfs_left_fits(const char* home);
int lfs_left_back(const char* home, char* msg, size_t size);
/// (a game read from a USB drive) The game's RomFS image there, "usb:/<path>", written in nx2.ini with replace = 1 and the read size;
/// NULL: the game's own romfs.bin or romfs/.
extern const char* lfs_usb_image;
extern unsigned lfs_usb_urb, lfs_usb_urbs;
/// (nx2-usb) Set: the title chosen (mode 3) is taken whatever nx2-flow would say of it (only logged).
extern int lfs_unfiltered;
/// The title the homebrew menu was opened over (an enhanced edition's by its 01 record).
uint64_t lfs_host_title(void);

#ifdef __cplusplus
}
#endif
