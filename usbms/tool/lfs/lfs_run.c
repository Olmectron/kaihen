// SPDX-License-Identifier: GPL-2.0-or-later

// A game started in place of a title installed on the console, through kaiHEN's LayeredFS (lfs_run.h). The steps and their
// care are nx2-layered's (its layered/launcher.c, MIT), with the game's folders given when it starts:
//   1. what an earlier start moved is put back (nx2-flow's state, sdmc:/nx2-flow/.layered, and nx2-layered's, sdmc:/nx2/.layered);
//   2. the title to run in place of, the "donor", is picked as the game's settings say;
//   3. the game's code and files, and its mods, are moved into sdmc:/kaihen/contents/<donor's folder>/ (renamed on the card,
//      nothing copied), setting aside a folder of mods the donor had there;
//   4. the donor's saves are copied to the card the first time (sdmc:/nx2/.donor-saves/, shared with nx2-layered), and the
//      game's own saves from the card put in their place;
//   5. the system is asked to start the donor: kaiHEN serves the game's code and files in its place.
// What it did is in <nx2-flow's folder of the game>/layered-log.txt; what putting back did, in sdmc:/nx2-flow/layered-restore.txt.
#include "lfs_core.h"
#include "lfs_donor.h"
#include "lfs_run.h"

#include <strings.h>

// (a game read from a USB drive, nx2-flow's and nx2-usb's: its RomFS image there, named in nx2.ini as usb:/<path>;
// NULL: the game's own romfs.bin)
const char *lfs_usb_image;
unsigned lfs_usb_urb, lfs_usb_urbs;
int lfs_unfiltered;  // (nx2-usb: the chosen title is taken whatever its kind)

#ifndef FLOW_STATE  // (lfs_core.h has it: nx2-layered refuses to start while it is there)
#define FLOW_STATE "sdmc:/nx2-flow/.layered"
#endif
#define SAVES_ROOT ROOT                                    // (.donor-saves/: nx2-layered's, so a donor's are copied once for both)
#define PATCHES "sdmc:/kaihen/exefs_patches/nx2-flow"      // (a game's exefs_patches/ while it runs: kaiHEN reads them there)

// ---------------------------------------------------------------- what kaiHEN says of its LayeredFS
// (kaiHEN's libkaihen/include/kaihen.h: the homebrew loader passes RO's session; RO gives a session of HEN's)
enum { RO_GET_HOMEBREW_SESSION = 65004, HEN_GET_STATUS = 0, HEN_GET_LAYEREDFS_STATUS = 24, PROTOCOL_LAYEREDFS = 13 };
enum { PHASE_READY = 10, PHASE_FAILED = 11, PHASE_UNSAFE = 12, PHASE_DISABLED = 13 };

void lfs_support(LfsSupport *o) {
    memset(o, 0, sizeof *o);
    o->phase = -1;
    const Handle ro_handle = smGetServiceOverride(smEncodeName("ldr:ro"));
    if (ro_handle == INVALID_HANDLE) {
        snprintf(o->why, sizeof o->why, "This wasn't started by kaiHEN's homebrew loader, so kaiHEN can't be asked of LayeredFS.");
        return;
    }
    Service ro;
    serviceCreate(&ro, ro_handle);
    ro.own_handle = 0;  // (the loader's: not closed here)
    Handle hen_handle = INVALID_HANDLE;
    const u64 pid = 0;
    Result rc = serviceDispatchIn(&ro, RO_GET_HOMEBREW_SESSION, pid, .in_send_pid = true,
                                  .out_handle_attrs = {SfOutHandleAttr_HipcCopy}, .out_handles = &hen_handle);
    if (R_FAILED(rc)) {
        snprintf(o->why, sizeof o->why, "kaiHEN didn't answer (%x): games start with the game loader.", rc);
        return;
    }
    Service hen;
    serviceCreate(&hen, hen_handle);
    struct {
        u64 process_id;
        u32 protocol_version;
        Result initialization_result;
    } status = {0};
    rc = serviceDispatchOut(&hen, HEN_GET_STATUS, status);
    if (R_FAILED(rc)) {
        snprintf(o->why, sizeof o->why, "kaiHEN didn't say what it is (%x): games start with the game loader.", rc);
        serviceClose(&hen);
        return;
    }
    o->answered = 1;
    o->protocol = (int)status.protocol_version;
    if (o->protocol < PROTOCOL_LAYEREDFS) {
        snprintf(o->why, sizeof o->why, "This kaiHEN is older than 20261128.1 (its protocol is %d), which has no LayeredFS. Games start "
                 "with the game loader; update kaiHEN to start them through LayeredFS.", o->protocol);
        serviceClose(&hen);
        return;
    }
    struct {
        u32 phase;
        Result result;
        u64 detail;
    } lfs = {0};
    rc = serviceDispatchOut(&hen, HEN_GET_LAYEREDFS_STATUS, lfs);
    serviceClose(&hen);
    if (R_FAILED(rc)) {
        snprintf(o->why, sizeof o->why, "kaiHEN didn't say how its LayeredFS is (%x): games start with the game loader.", rc);
        return;
    }
    o->phase = (int)lfs.phase;
    if (o->phase == PHASE_READY) {
        o->usable = 1;
    } else if (o->phase == PHASE_DISABLED) {
        snprintf(o->why, sizeof o->why, lfs.detail == 1 ? "kaiHEN's LayeredFS is turned off (sdmc:/kaihen/layeredfs/disabled is there): games "
                 "start with the game loader." : "kaiHEN turned its LayeredFS off for now (reason %llu): games start with the game loader. "
                 "Restarting kaiHEN may bring it back.", (unsigned long long)lfs.detail);
    } else if (o->phase == PHASE_FAILED || o->phase == PHASE_UNSAFE) {
        snprintf(o->why, sizeof o->why, "kaiHEN's LayeredFS couldn't be set up on this console (%s, %x): games start with the game loader. "
                 "sdmc:/kaihen/layeredfs/status.txt says more.", o->phase == PHASE_UNSAFE ? "unsafe" : "failed", lfs.result);
    } else {
        snprintf(o->why, sizeof o->why, "kaiHEN is still setting up its LayeredFS (step %d). Open the menu again in a moment.", o->phase);
    }
}

// ---------------------------------------------------------------- nx2-flow's state: what a start moved
// Lines of key<tab>value: the game's folder, the donor's folder in kaiHEN's, whether the donor's own mods were set aside, the
// donor, whether saves were swapped, the saves' folder, the mods' set copied in as romfs/ (empty: none), the patches' folder copied
// in (empty: none), and whether the game's own files were a romfs/ folder.
typedef struct {
    char home[256], slot[256], mods[256], patches[256];
    u64 folder, donor;
    int kept, saves, romfs_dir;
} FlowState;

static int flow_state_write(const FlowState *s) {
    FILE *f = fopen(FLOW_STATE, "w");
    if (!f) return -1;
    fprintf(f, "nx2-flow layered 1\nhome\t%s\nfolder\t%016llx\nkept\t%d\ndonor\t%016llx\nsaves\t%d\nslot\t%s\nmods\t%s\npatches\t%s\nromfs_dir\t%d\n",
            s->home, (unsigned long long)s->folder, s->kept, (unsigned long long)s->donor, s->saves, s->slot, s->mods, s->patches,
            s->romfs_dir);
    return fclose(f) ? -1 : 0;
}
static int flow_state_read(FlowState *s) {
    memset(s, 0, sizeof *s);
    FILE *f = fopen(FLOW_STATE, "r");
    if (!f) return 0;
    char line[400];
    int got = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '\t');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "home")) snprintf(s->home, sizeof s->home, "%s", v), got |= 1;
        else if (!strcmp(line, "folder")) s->folder = strtoull(v, NULL, 16), got |= 2;
        else if (!strcmp(line, "kept")) s->kept = atoi(v);
        else if (!strcmp(line, "donor")) s->donor = strtoull(v, NULL, 16);
        else if (!strcmp(line, "saves")) s->saves = atoi(v);
        else if (!strcmp(line, "slot")) snprintf(s->slot, sizeof s->slot, "%s", v);
        else if (!strcmp(line, "mods")) snprintf(s->mods, sizeof s->mods, "%s", v);
        else if (!strcmp(line, "patches")) snprintf(s->patches, sizeof s->patches, "%s", v);
        else if (!strcmp(line, "romfs_dir")) s->romfs_dir = atoi(v);
    }
    fclose(f);
    return got == 3 ? 1 : -1;
}

// A folder copied file by file on the card (the mods: copied in, never moved). `skip`: a folder of the first level left out.
static int mods_errors, mods_files;
static void copy_tree(const char *from, const char *to, const char *skip, int depth) {
    if (depth > 24) return;
    DIR *d = opendir(from);
    if (!d) {
        mods_errors++;
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (skip && depth == 0 && !strcasecmp(e->d_name, skip)) continue;
        char src[FS_MAX_PATH], dst[FS_MAX_PATH];
        snprintf(src, sizeof src, "%s/%s", from, e->d_name);
        snprintf(dst, sizeof dst, "%s/%s", to, e->d_name);
        if (is_dir(src)) {
            mkdir(dst, 0777);
            copy_tree(src, dst, skip, depth + 1);
            continue;
        }
        FILE *in = fopen(src, "rb"), *out = in ? fopen(dst, "wb") : NULL;
        size_t n = 0;
        int ok = in && out;
        while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0)
            if (fwrite(buf, 1, n, out) != n) ok = 0;
        if (in && ferror(in)) ok = 0;
        if (out && fclose(out)) ok = 0;
        if (in) fclose(in);
        if (ok) mods_files++;
        else mods_errors++, remove(dst);
    }
    closedir(d);
}

static int moved_back;  // (how many things a put back found in the title's place and moved home)
static int move_back(const char *from, const char *to, int *bad) {
    if (!to[0] || !exists(from)) return 0;
    moved_back++;
    if (rename(from, to)) {
        say("  %s not moved back to %s\n", from, to);
        *bad = 1;
        return -1;
    }
    return 0;
}

static int flow_put_back(void) {
    FlowState s;
    const int got = flow_state_read(&s);
    if (got == 0) return 0;
    if (got < 0) {
        say("the state file " FLOW_STATE " can't be read: left as it is\n");
        return -1;
    }
    char at[256], from[300], to[300];
    snprintf(at, sizeof at, CONTENTS "/%016llx", (unsigned long long)s.folder);
    int bad = 0;
    moved_back = 0;
    // (nothing of the game in the title's place, nor its folder there: it was put back already, by nx2-layered or by hand. The
    // title's saves are then its own again, whoever did it: swapped "back" now, an empty or old copy would take their place. So
    // nothing is touched, and only this out-of-date record goes)
    if (!is_dir(at) && !listed_in(CONTENTS, at + strlen(CONTENTS "/"))) {
        say("%s: nothing of it is in the place of %016llx (put back already): its saves and everything else left as they are\n",
            s.home, (unsigned long long)s.folder);
        remove(FLOW_STATE);
        return 0;
    }
    snprintf(from, sizeof from, "%s/exefs", at);
    stand_in_out(from, s.home);  // (what the start added to the game's code, out first: the name filter's sdk, the srs mark)
    snprintf(to, sizeof to, "%s/exefs", s.home), move_back(from, to, &bad);
    snprintf(from, sizeof from, "%s/exefs.nsp", at), snprintf(to, sizeof to, "%s/exefs.nsp", s.home), move_back(from, to, &bad);
    snprintf(from, sizeof from, "%s/romfs.bin", at), snprintf(to, sizeof to, "%s/romfs.bin", s.home), move_back(from, to, &bad);
    snprintf(from, sizeof from, "%s/romfs.whole", at), snprintf(to, sizeof to, "%s/romfs.whole", s.home);
    if (exists(from) && exists(to)) remove(from);  // (an empty mark: the game's folder has one already)
    move_back(from, to, &bad);
    snprintf(from, sizeof from, "%s/romfs.layer.bin", at), snprintf(to, sizeof to, "%s/romfs.layer.bin", s.home), move_back(from, to, &bad);
    // (kaiHEN 20261201's romfs.replace and the nx2 fork's nx2.ini: made by the start, only taken out)
    snprintf(from, sizeof from, "%s/romfs.replace", at);
    if (exists(from) && remove(from)) say("  %s not removed\n", from), bad = 1;
    snprintf(from, sizeof from, "%s/nx2.ini", at);
    if (exists(from) && remove(from)) say("  %s not removed\n", from), bad = 1;
    snprintf(from, sizeof from, "%s/romfs", at);
    if (s.romfs_dir) snprintf(to, sizeof to, "%s/romfs", s.home), move_back(from, to, &bad);
    else if (s.mods[0]) rm_tree(from);           // (a copy of the mods: the set itself was never moved)
    if (s.patches[0] && is_dir(PATCHES)) rm_tree(PATCHES);  // (a copy too)
    if (s.mods[0] && !s.romfs_dir && exists(from)) say("  the copy of the mods, %s, couldn't all be deleted\n", from), bad = 1;
    // (anything of the game's still listed in the title's place: not moved, whatever a stat said)
    if (listed_in(at, "exefs") || listed_in(at, "romfs.bin") || listed_in(at, "exefs.nsp")) {
        say("  %s still holds the game's code or files\n", at);
        bad = 1;
    }
    if (!bad) {
        rmdir(at);
        if (s.kept) {
            snprintf(from, sizeof from, "%s.kept", at);
            if (!exists(from) && !is_dir(from)) say("  the donor's own mods, %s, aren't there (put back already, or never set aside)\n", from);
            else if (rename(from, at)) say("  the donor's own mods, %s, not put back as %s\n", from, at), bad = 1;
        }
    }
    say("%s: its code and files %s from the place of %016llx\n", s.home, bad ? "NOT all moved back" : "moved back", (unsigned long long)s.folder);
    // (the saves only once the game's code and files are out of the title's place: swapped while the game is still there, the
    // title's saves would be the game's again at its next start, and every retry would copy one over the other)
    if (s.saves && !bad && swap_out_dir(s.donor, s.slot, SAVES_ROOT) < 0) bad = 1;
    if (s.saves && bad) say("saves: left as they are, until the code and files are back\n");
    if (!bad) remove(FLOW_STATE);
    return bad ? -1 : 0;
}

void lfs_hooks(void (*said)(const char *line), void (*copied)(const char *path)) {
    lfs_said = said;
    lfs_copied = copied;
}

int lfs_in_place(void) { return exists(FLOW_STATE) || state_left(); }

// Whether nx2-flow's own state and nx2-layered's name the same title's place: then one of them is old (a start made after it by
// the other program), and which is can't be told from here. Nothing is moved then, either way, until one of them is taken away.
static int states_clash(u64 *folder) {
    FlowState s;
    if (flow_state_read(&s) != 1) return 0;
    FILE *f = fopen(STATE, "r");
    if (!f) return 0;
    char game[64] = {0};
    unsigned long long theirs = 0;
    const int got = fscanf(f, "%63s %llx", game, &theirs);
    fclose(f);
    *folder = s.folder;
    return got == 2 && theirs == s.folder;
}

int lfs_put_back(char *msg, size_t size) {
    msg[0] = 0;
    if (!lfs_in_place()) return 0;
    u64 clash = 0;
    if (states_clash(&clash)) {
        snprintf(msg, size,
                 "Both nx2-flow (sdmc:/nx2-flow/.layered) and nx2-layered (" STATE ") say they put a game in the place of %016llx, "
                 "so one of them is out of date. Nothing was moved and no game starts through LayeredFS until this is settled: put it "
                 "back from the program that started the game last (nx2-layered's own menu, if it was that one), then delete the "
                 "other's file.",
                 (unsigned long long)clash);
        return -1;
    }
    mkdir("sdmc:/nx2-flow", 0777);
    log_file = fopen("sdmc:/nx2-flow/layered-restore.txt", "w");
    say("putting back what an earlier start moved\n");
    const int a = flow_put_back();
    const int b = put_back();  // (nx2-layered's own: a game it left in a title's place)
    if (log_file) fclose(log_file), log_file = NULL;
    if (a < 0 || b < 0) {
        snprintf(msg, size, "What an earlier start moved couldn't all be put back, so no game is started through LayeredFS now. "
                 "sdmc:/nx2-flow/layered-restore.txt says what is left.");
        return -1;
    }
    return 0;
}

// ---------------------------------------------------------------- a game left in a title's place, with no record of it
// (found by a start: move_in. Its state file was lost, or another program put it there. It can be put back all the same: into
// its own folder when that can be told, else into one the user chooses)
static u64 left_folder;      // (the title's folder in kaiHEN's where the last start found one; 0 none)
static char move_why[300];   // (why the last start couldn't put its game in place, for its message)

static void left_at(char *at, size_t size) { snprintf(at, size, CONTENTS "/%016llx", (unsigned long long)left_folder); }
// the parts of a game a folder holds: 1 exefs, 2 exefs.nsp, 4 romfs.bin, 8 romfs
static int parts_of(const char *dir) {
    char p[400];
    int m = 0;
    snprintf(p, sizeof p, "%s/exefs", dir), m |= is_dir(p) ? 1 : 0;
    snprintf(p, sizeof p, "%s/exefs.nsp", dir), m |= exists(p) ? 2 : 0;
    snprintf(p, sizeof p, "%s/romfs.bin", dir), m |= exists(p) ? 4 : 0;
    snprintf(p, sizeof p, "%s/romfs", dir), m |= is_dir(p) ? 8 : 0;
    return m;
}
// the program id a main.npdm is of (its ACI0's); 0 when it can't be read
static u64 npdm_id_of(const char *path) {
    static u8 d[0x4000];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const size_t n = fread(d, 1, sizeof d, f);
    fclose(f);
    u32 aci = 0;
    u64 id = 0;
    if (n < 0x80 || memcmp(d, "META", 4)) return 0;
    memcpy(&aci, d + 0x70, 4);
    if ((size_t)aci + 0x18 > n || memcmp(d + aci, "ACI0", 4)) return 0;
    memcpy(&id, d + aci + 0x10, 8);
    return id;
}

int lfs_left(LfsLeft *out) {
    memset(out, 0, sizeof *out);
    if (!left_folder) return 0;
    char at[256], p[400], line[400];
    left_at(at, sizeof at);
    if (!is_dir(at)) return 0;
    out->folder = left_folder;
    // (the nx2 fork's nx2.ini names the game's files where they are: its folder is the one its image, or its files' folder, is in)
    snprintf(p, sizeof p, "%s/nx2.ini", at);
    FILE *f = fopen(p, "r");
    while (f && fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        if (!v || (strncmp(line, "image", 5) && strncmp(line, "dir", 3))) continue;
        for (v++; *v == ' '; v++) {}
        v[strcspn(v, "\r\n")] = 0;
        char *cut = strrchr(v, '/');
        if (!cut || out->home[0]) continue;
        *cut = 0;
        if (is_dir(v)) snprintf(out->home, sizeof out->home, "%s", v);
    }
    if (f) fclose(f);
    // (the game's own main.npdm: set aside as main.npdm.game.nx2 when the title's was put in, else the one there)
    snprintf(p, sizeof p, "%s/exefs/main.npdm.game.nx2", at);
    out->title = npdm_id_of(p);
    snprintf(line, sizeof line, "%s/exefs/main.npdm.nx2", at);
    snprintf(p, sizeof p, "%s/exefs/main.npdm", at);
    if (!out->title && !exists(line)) out->title = npdm_id_of(p);
    return 1;
}

int lfs_left_fits(const char *home) {
    if (!left_folder || !home || !home[0]) return 0;
    char at[256];
    left_at(at, sizeof at);
    if (!is_dir(home)) return 1;  // (a folder to be made)
    return !(parts_of(at) & parts_of(home) & 7) && !((parts_of(at) & 1) && (parts_of(home) & 2)) && !((parts_of(at) & 2) && (parts_of(home) & 1));
}

int lfs_left_back(const char *home, char *msg, size_t size) {
    msg[0] = 0;
    char at[256], from[400], to[400];
    left_at(at, sizeof at);
    if (!left_folder || !is_dir(at)) {
        snprintf(msg, size, "Nothing is left in that title's place now.");
        return -1;
    }
    if (lfs_in_place()) {
        snprintf(msg, size, "A game is recorded as in a title's place already: open nx2-flow again (it puts that one back) and then try this.");
        return -1;
    }
    if (!lfs_left_fits(home)) {
        snprintf(msg, size, "%s has code or files of its own already: choose a folder without them, or a new one.", home);
        return -1;
    }
    snprintf(to, sizeof to, "%s/x", home);
    mkdirs_for(to);
    mkdir(home, 0777);
    if (!is_dir(home)) {
        snprintf(msg, size, "The folder %s couldn't be made.", home);
        return -1;
    }
    mkdir("sdmc:/nx2-flow", 0777);
    log_file = fopen("sdmc:/nx2-flow/layered-restore.txt", "w");
    say("a game left in the place of %016llx with no record of it: put back into %s\n", (unsigned long long)left_folder, home);
    FlowState s;
    memset(&s, 0, sizeof s);
    snprintf(s.home, sizeof s.home, "%s", home);
    s.folder = left_folder;
    snprintf(from, sizeof from, "%s.kept", at);
    s.kept = is_dir(from);
    // (a romfs/ there: the game's own files when it has no image, here or in its folder; else a copy of mods a start laid over
    // them, which is kept beside the game rather than deleted, as what it is can't be told)
    snprintf(from, sizeof from, "%s/romfs", at);
    if (is_dir(from)) {
        const int image = (parts_of(at) | parts_of(home)) & 4;
        if (!image && !(parts_of(home) & 8)) s.romfs_dir = 1;
        else {
            snprintf(to, sizeof to, "%s/romfs-left-in-place", home);
            if (exists(to) || is_dir(to) || rename(from, to)) say("  %s couldn't be moved to %s: left where it is\n", from, to);
            else say("  a romfs/ folder that was laid over the game's files: kept as %s\n", to);
        }
    }
    int result = -1;
    if (flow_state_write(&s)) say("the state file can't be written: nothing moved\n");
    else result = flow_put_back();
    if (log_file) fclose(log_file), log_file = NULL;
    if (result < 0) {
        snprintf(msg, size, "The game couldn't all be put back into %s. sdmc:/nx2-flow/layered-restore.txt says what is left.", home);
        return -1;
    }
    left_folder = 0;
    snprintf(msg, size, "The game that was in that title's place is back in %s. The title's saves were left as they are: if that game's "
             "saves had been put in them, the title's own are copied in sdmc:/nx2/.donor-saves/%016llx.", home, (unsigned long long)s.folder);
    return 0;
}

// ---------------------------------------------------------------- the donor
static const LfsGame *G;
static u64 host;
static char why[300];
static u64 need_save, need_journal;
static int save_first;

static int is_self(u64 d) { return folder_of(d) == folder_of(G->title); }

// The game's own main.npdm (its folder's exefs/main.npdm), as nx2-layered's build reads it: its system resource size (word 0x14:
// a title known to keep less isn't taken, unless Whole RomFS gives the game its own through the modified kaiHEN) and the
// services its ACI uses (a title that doesn't allow one is warned of). Not known for a game whose code is an exefs.nsp.
static u32 game_srs, game_stack, game_gpu;  // (game_gpu: its graphics memory, the header's word 0x10)
static int game_srs_known, game_flags = -1, game_flags_low;  // (game_flags_low: only its low four bits are the game's)
static char game_sac[1024];
// the flags byte for the title's main.npdm made the game's: all of the game's, or its low bits with the title's high ones
static int game_flags_for(u64 donor) {
    if (game_flags < 0 || !game_flags_low) return game_flags;
    const int t = npdm_flags(donor);
    return ((t < 0 ? 0x20 : t) & 0xF0) | (game_flags & 0x0F);
}
static void game_npdm(void) {
    game_srs = 0, game_stack = 0, game_gpu = 0, game_srs_known = 0, game_sac[0] = 0, game_flags = -1, game_flags_low = 0;
    char p[300];
    snprintf(p, sizeof p, "%s/exefs/main.npdm", G->home);
    FILE *f = fopen(p, "rb");
    if (!f) {
        // (a folder made by nx2-layered keeps no main.npdm: its direct.txt tells the same, in lines after the first: "srs <bytes>",
        // and from nx2-layered 0.3.1 "stack <bytes>", "flags <byte>" and "services <names>")
        snprintf(p, sizeof p, "%s/direct.txt", G->home);
        if (!(f = fopen(p, "rb"))) return;
        static char line[1200];
        while (fgets(line, sizeof line, f)) {
            unsigned long long v = 0;
            int fl = -1;
            if (sscanf(line, "srs %llu", &v) == 1) game_srs = (u32)v, game_srs_known = 1;
            else if (sscanf(line, "stack %llu", &v) == 1) game_stack = (u32)v;
            else if (sscanf(line, "gpu %llu", &v) == 1) game_gpu = (u32)v;
            else if (sscanf(line, "flags %d", &fl) == 1 && fl >= 0 && fl < 256) game_flags = fl;
            else if (!strncmp(line, "services ", 9)) {
                snprintf(game_sac, sizeof game_sac, "%s", line + 9);
                game_sac[strcspn(game_sac, "\r\n")] = 0;
            }
        }
        fclose(f);
        // (an earlier nx2-layered's direct.txt has no flags line: a 32-bit game's are its address space (bits 1-3, the 64-bit
        // bit clear); the other bits are taken from the title's own when its main.npdm is made: game_flags_for)
        if (game_flags < 0 && G->kind == 4 && G->aspace >= 0 && G->aspace <= 7) game_flags = G->aspace << 1, game_flags_low = 1;
        return;
    }
    static u8 d[0x10000];
    const size_t n = fread(d, 1, sizeof d, f);
    fclose(f);
    if (n < 0x80 || memcmp(d, "META", 4)) return;
    memcpy(&game_srs, d + 0x14, 4), memcpy(&game_stack, d + 0x1C, 4), memcpy(&game_gpu, d + 0x10, 4);
    game_flags = d[0x0C];
    game_srs_known = 1;
    npdm_services(d, n);
    snprintf(game_sac, sizeof game_sac, "%s", npdm_sac_last);
    npdm_sac_last[0] = 0;
}
// The services the game uses that the title doesn't allow its process (it runs with the title's main.npdm), into out; how many.
// 0 when either list isn't known, and for the game itself. ngc:u isn't needed with the name filter's stand-in.
#define STANDIN_NSO "sdmc:/nx2-flow/standin.nso"  // (the service stand-in, the kaiHEN fork's standin/: standin_in, lfs_core.h)
// The stand-in module isn't put in a 32-bit game (it is 64-bit code). For the others the game's options say (G->standin): on
// by default for a game of the earlier console, off for a native game and an enhanced edition: a native game closed with an
// error as it started with the module in, with the saves on the card and without (2026-12-01), and started well without it.
static int standin_fits(int kind) { return kind != 4; }
static int game_services_missing(u64 donor, char *out, size_t size) {
    out[0] = 0;
    if (is_self(donor) || !game_sac[0]) return 0;
    const char *allowed = title_services(donor);
    if (!allowed) return 0;
    static char with_ngc[1100];
    char ngc_sdk[300];
    snprintf(ngc_sdk, sizeof ngc_sdk, "%s/ngc-sdk.nso", G->home);
    if (G->ngc && exists(ngc_sdk)) snprintf(with_ngc, sizeof with_ngc, "%s ngc:u ", allowed), allowed = with_ngc;
    static char with_standin[1400];  // (a refused service the stand-in answers: the game isn't closed for it)
    if (G->standin && standin_fits(G->kind) && exists(STANDIN_NSO)) allowed = standin_allowed(allowed, game_sac, with_standin, sizeof with_standin);
    return services_missing(game_sac, allowed, out, size);
}
// Whether the game's saves will be served from the card by the stand-in module (move_in decides the same): the title's save is
// then never written, so its size doesn't matter: no title is left out for a small save, nothing is warned of, and no
// enlarging is offered. Not for the game in its own place (no module there; nothing is warned of there either).
static int card_saves_planned(void) {
    if (!G->sdsaves || !G->standin || !standin_fits(G->kind) || !G->saves || !G->saves[0]) return 0;
    const int is = standin_file(STANDIN_NSO);  // (an earlier one that can't serve them: they are swapped with the title's)
    return is > 0 && (is & STANDIN_SAVES) && hen_serves_npdm();
}
// Whether the module on the card is an earlier one, for a start that would put it in: 1 it is (a game of the earlier console
// runs with it all the same), 2 it is and the game is a native one, which it closes as it starts: not started with it.
static int standin_old(u64 donor) {
    char ex[300];
    snprintf(ex, sizeof ex, "%s/exefs", G->home);
    if (!G->standin || !standin_fits(G->kind) || is_self(donor) || !is_dir(ex)) return 0;  // (not put in)
    const int is = standin_file(STANDIN_NSO);
    return is <= 0 || (is & STANDIN_NATIVE) ? 0 : G->kind == 2 ? 2 : 1;
}
static int save_note;
static void need_none_on_card(void) {
    if (!card_saves_planned()) return;
    if (need_save || need_journal || save_note) say("saves on the card: the title's save size doesn't matter (it isn't written)\n");
    need_save = need_journal = 0, save_note = 0;
}
static int allowed(u64 d, int prefer) {
    return listed(d) && of_kind(G->kind, d, prefer) && (G->self || !is_self(d)) &&
           (!save_first || is_self(d) || save_fits(d, need_save, need_journal));
}
static u64 a_card(void) {
    for (int pass = 0; pass < (G->kind == 3 ? 2 : 1); pass++)
        for (int k = 0; k < lfs_n; k++)
            if (allowed(lfs_ids[k], pass == 0) && on_card(lfs_ids[k]) && !usable(lfs_ids[k])) return lfs_ids[k];
    for (int pass = 0; pass < (G->kind == 3 ? 2 : 1); pass++)
        for (int k = 0; k < lfs_n; k++)
            if (allowed(lfs_ids[k], pass == 0) && !usable(lfs_ids[k])) return lfs_ids[k];
    return 0;
}
static u64 pick(void) {
    const int passes = G->kind == 3 || G->kind == 4 ? 2 : 1;
    if (G->mode == MODE_CURRENT || G->mode == MODE_TITLE) {
        const u64 d = G->mode == MODE_CURRENT ? host : G->chosen;
        const char *what = G->mode == MODE_CURRENT ? "The title the homebrew menu was opened over" : "The title chosen in the game's options";
        if (!d || !has(d)) {
            snprintf(why, sizeof why, "%s isn't one this console lists. Choose another in the game's options.", what);
            return 0;
        }
        if (!allowed(d, 0) && lfs_unfiltered) {
            // (nx2-usb: any title the person chose, as asked; what nx2-flow would have said is only logged)
            say("NOTE: nx2-flow wouldn't take %016llx for this game (%s title, %s); taken as chosen\n", (unsigned long long)d,
                kind_of_title(d), never_donor(d) ? "never a donor" : is_self(d) ? "the game itself" : !srs_fits(d) ? "too little system memory" : "another kind");
            return d;
        }
        if (!allowed(d, 0)) {
            if (never_donor(d)) snprintf(why, sizeof why, "%s is never used as a title to run a game in place of. Choose another.", what);
            else if (is_self(d)) snprintf(why, sizeof why, "%s is the game itself, which its options say it may not replace.", what);
            else if (!srs_fits(d))
                snprintf(why, sizeof why, "%s keeps %lld KB of system memory for a game's process, and %s needs %u KB: in its place it "
                         "would close as it starts. Choose a title that keeps as much, or turn Whole RomFS on (a kaiHEN fork).", what,
                         title_srs(d) >> 10, G->name, (unsigned)(lfs_srs >> 10));
            else snprintf(why, sizeof why, "%s is %s title, and %s %s Open the menu over another title, or change the game's options.",
                          what, kind_of_title(d), G->name, kind_rule(G->kind));
            return 0;
        }
        return d;
    }
    for (save_first = 1; save_first >= 0; save_first--) {
        if (G->mode == MODE_RANDOM) {
            static u64 cands[512];
            int n = 0;
            for (int pass = 0; pass < passes && !n; pass++)
                for (int k = 0; k < lfs_n; k++)
                    if (allowed(lfs_ids[k], pass == 0) && usable(lfs_ids[k])) cands[n++] = lfs_ids[k];
            if (n) {
                const u64 d = cands[randomGet64() % (u64)n];
                say("at random, of %d that can start now%s\n", n, save_first ? " with a save large enough" : "");
                save_first = 0;
                return d;
            }
        } else {
            for (int pass = 0; pass < passes; pass++) {
                const int prefer = pass == 0;
                u64 d = 0;
                if (host && has(host) && allowed(host, prefer) && usable(host)) d = host;
                for (int k = 0; k < lfs_n && !d; k++)
                    if (!is_self(lfs_ids[k]) && allowed(lfs_ids[k], prefer) && usable(lfs_ids[k])) d = lfs_ids[k];
                if (!d && has(G->title) && allowed(G->title, prefer) && usable(G->title)) d = G->title;
                if (d) {
                    save_first = 0;
                    return d;
                }
            }
        }
    }
    save_first = 0;
    const u64 card = a_card();
    if (!card)
        snprintf(why, sizeof why, "This console has no title to run it in place of: it runs in place of %s%s. Insert any such game card "
                 "and start it once from HOME (the console then knows it), or install such a game.",
                 G->kind == 1 ? "a compatibility-mode title" : G->kind == 2 ? "a native title"
                 : G->kind == 4 ? "a 32-bit compatibility-mode title with the same address space"
                 : "an enhanced edition, or any 64-bit compatibility-mode title (a game of the earlier console)",
                 G->self ? "" : " other than the game itself");
    return card;
}

static u64 read_host(void) {
    u64 h = 0;
    svcGetInfo(&h, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    if ((h >> 56) == 0x04 && has(base01(h))) h = base01(h);  // (an enhanced edition: its 01 record)
    return h;
}

uint64_t lfs_host_title(void) {
    u64 h = 0;
    svcGetInfo(&h, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    return h;
}

int lfs_hen_reads_usb(void) { return hen_reads_nx2ini() && hen_has("usb image:"); }

int lfs_all_titles(uint64_t *ids, char (*names)[80], int max) {
    if (R_FAILED(nsInitialize())) return -1;
    titles_read();
    int n = 0;
    for (int k = 0; k < lfs_n && n < max; k++) {
        ids[n] = lfs_ids[k];
        name_of(lfs_ids[k], names[n], sizeof names[n]);
        if (!names[n][0]) snprintf(names[n], sizeof names[n], "%016llx", (unsigned long long)lfs_ids[k]);
        n++;
    }
    nsExit();
    return n;
}

int lfs_titles(int kind, int aspace, uint64_t game, int self, uint64_t *ids, char (*names)[80], int max) {
    if (R_FAILED(nsInitialize())) return -1;
    titles_read();
    lfs_aspace = aspace;
    lfs_self = game, lfs_by_hand = 1, lfs_srs = 0;  // (this list is for choosing one by hand)
    lfs_bits_swap = kind == 4 && hen_serves_npdm();
    int n = 0;
    for (int pass = 0; pass < (kind == 3 || kind == 4 ? 2 : 1); pass++)
        for (int k = 0; k < lfs_n && n < max; k++) {
            const u64 d = lfs_ids[k];
            if (!listed(d) || !of_kind(kind, d, pass == 0) || (pass == 1 && of_kind(kind, d, 1))) continue;
            if (!self && folder_of(d) == folder_of(game)) continue;
            ids[n] = d;
            name_of(d, names[n], sizeof names[n]);
            if (!names[n][0]) snprintf(names[n], sizeof names[n], "%016llx", (unsigned long long)d);
            n++;
        }
    nsExit();
    return n;
}

// ---------------------------------------------------------------- the saves (launcher.c's swap_in, with the slot's folder given)
static void back_up_saves(u64 donor) {
    char top[128];
    snprintf(top, sizeof top, SAVES_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    char old[128];
    snprintf(old, sizeof old, OLD_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    if (exists(old) && !exists(top)) {
        say("the donor's saves were copied before, by an earlier version of nx2-layered (%s): not again\n", old);
        return;
    }
    if (exists(top)) {
        say("the donor's saves were copied before (%s): not again\n", top);
        return;
    }
    mkdir(SAVES_ROOT, 0777);
    mkdir(SAVES_ROOT "/.donor-saves", 0777);
    mkdir(top, 0777);
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor, users, 16);
    if (n < 0) {
        say("the system's list of saves can't be read: the donor's saves are NOT copied\n");
        return;
    }
    for (int k = 0; k < n; k++) {
        FsFileSystem fs;
        if (R_FAILED(open_save(&users[k], 0, &fs))) continue;  // (read-only: nothing written)
        char to[192];
        user_dir(to, sizeof to, top, &users[k]);
        copy_dir(&fs, "/", to, 0);
        fsFsClose(&fs);
    }
    say("the donor's saves copied, read-only, to %s: %d\n", top, n);
}

static int swap_in(u64 donor, const char *slot) {
    char off[300];
    snprintf(off, sizeof off, "%s/nosaveswap", G->data);
    if (exists(off)) {
        say("saves: %s is there: the game saves into the donor's, and they stay there\n", off);
        return 0;
    }
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor, users, 16);
    if (n < 0) {
        say("saves: the system's list of saves can't be read: not swapped\n");
        return 0;
    }
    char cur[256], to[256];
    mkdir(SAVES_ROOT, 0777);
    mkdir(SAVES_ROOT "/.donor-saves", 0777);
    snprintf(to, sizeof to, SAVES_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    mkdir(to, 0777);
    snprintf(cur, sizeof cur, "%s/current", to);
    rm_tree(cur);
    mkdir(cur, 0777);
    for (int k = 0; k < n; k++) {
        FsFileSystem fs;
        user_dir(to, sizeof to, cur, &users[k]);
        copy_errors = 0;
        if (R_FAILED(open_save(&users[k], 0, &fs))) copy_errors++;
        else copy_dir(&fs, "/", to, 0), fsFsClose(&fs);
        if (copy_errors) {
            say("saves: the donor's save of a user couldn't be copied whole (%d errors): not swapped, nothing written\n", copy_errors);
            return 0;
        }
    }
    mkdir(slot, 0777);
    say("saves: %s\n", slot);
    int given = 0, done = 0, failed = 0;
    for (int k = 0; k < n && !failed; k++) {
        FsFileSystem fs;
        char from[300];
        user_dir(from, sizeof from, slot, &users[k]);
        if (R_FAILED(open_save(&users[k], 1, &fs))) {
            say("saves: the donor's save of a user can't be opened to write\n");
            failed = 1;
            break;
        }
        copy_errors = 0;
        if (R_FAILED(fsFsCleanDirectoryRecursively(&fs, "/"))) copy_errors++;
        if (exists(from)) copy_in(&fs, from, "/", 0), given++;
        if (R_FAILED(fsFsCommit(&fs))) copy_errors++;
        fsFsClose(&fs);
        done = k + 1;
        if (copy_errors) {
            say("saves: the game's save of a user went into the donor's with %d errors\n", copy_errors);
            failed = 1;
        }
    }
    if (failed) {  // (all or none: the ones done are given back the donor's own, from the copy just made)
        int rolled = 1;
        for (int k = 0; k < done; k++) {
            FsFileSystem fs;
            char was[256];
            user_dir(was, sizeof was, cur, &users[k]);
            copy_errors = 0;
            if (R_FAILED(open_save(&users[k], 1, &fs))) {
                rolled = 0;
                continue;
            }
            fsFsCleanDirectoryRecursively(&fs, "/");
            if (exists(was)) copy_in(&fs, was, "/", 0);
            if (R_FAILED(fsFsCommit(&fs))) copy_errors++;
            fsFsClose(&fs);
            if (copy_errors) rolled = 0;
        }
        if (rolled) {
            say("saves: not swapped; the donor's own put back as they were (the game saves into the donor's this time)\n");
            return 0;
        }
        say("saves: the donor's own couldn't all be put back now: the next start will (their copy is in %s)\n", cur);
        return 1;
    }
    say("saves: %d user(s) of the donor's; their saves copied to %s, and %d given the game's from the card (the rest start anew)\n", n, cur, given);
    return 1;
}

// ---------------------------------------------------------------- the game moved into the donor's place
// With the nx2 fork's HEN (it reads nx2.ini) the game's files needn't be moved in: kaiHEN's folder gets nx2.ini, which names
// them where they are: romfs.bin (as the whole RomFS with Whole RomFS), romfs.layer.bin, the game's romfs/ and its mods (their
// romfs/, or the set itself, as copy_tree would take it). Only the code still moves (renames). 0: not so; moved as before.
// The mods turned on: G->mods is one folder, or several with a newline between them (the game's options: each mod checked), in
// the order they are laid over the game's files, a later one over an earlier. Those that are there, into mod_list.
#define MODS_MOST 8
static char mod_list[MODS_MOST][300];
static int mod_n;
static void mods_listed(void) {
    mod_n = 0;
    for (const char *c = G->mods ? G->mods : ""; *c && mod_n < MODS_MOST;) {
        const size_t n = strcspn(c, "\n");
        if (n && n < sizeof mod_list[0]) {
            memcpy(mod_list[mod_n], c, n), mod_list[mod_n][n] = 0;
            if (is_dir(mod_list[mod_n])) mod_n++;
        }
        c += n + (c[n] == '\n');
    }
}
static int paths_in(const char *at, int image, int loose) {
    if (!hen_reads_nx2ini()) return 0;
    static char dirs[6][400];
    char p[400];
    int n = 0;
    if (loose) snprintf(dirs[n++], sizeof dirs[0], "%s/romfs", G->home);
    mods_listed();
    if (n + mod_n > 5) {  // (kaiHEN's nx2.ini names five folders at most)
        say("nx2.ini: more than five folders of files, so they are copied in instead\n");
        return 0;
    }
    for (int k = 0; k < mod_n; k++) {
        snprintf(p, sizeof p, "%s/romfs", mod_list[k]);
        snprintf(dirs[n++], sizeof dirs[0], "%s", is_dir(p) ? p : mod_list[k]);
    }
    for (int k = 0; k <= n; k++)
        if (strpbrk(k < n ? dirs[k] : G->home, ";#=")) {
            say("nx2.ini: a folder's name has ; # or = in it, so the files are moved in instead\n");
            return 0;
        }
    char path[300];
    snprintf(path, sizeof path, "%s/nx2.ini", at);
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    fprintf(f, "; nx2-flow: the game's files where they are (removed when it is put back)\n[romfs]\n");
    if (image && lfs_usb_image)
        fprintf(f, "image = %s\nreplace = 1\nusb_urb = %u\nusb_urbs = %u\n", lfs_usb_image, lfs_usb_urb, lfs_usb_urbs);
    else if (image) fprintf(f, "image = %s/romfs.bin\nreplace = %d\n", G->home, G->whole ? 1 : 0);
    snprintf(p, sizeof p, "%s/romfs.layer.bin", G->home);
    if (image && !lfs_usb_image && exists(p)) fprintf(f, "layer = %s\n", p);
    for (int k = 0; k < n; k++) fprintf(f, "dir = %s\n", dirs[k]);
    if (fclose(f)) {
        remove(path);
        return 0;
    }
    say("nx2.ini: the game's files named where they are (%s%d folder(s) of files): nothing of them moved or copied\n",
        image ? "romfs.bin, " : "", n);
    return 1;
}

static int saves_on_card;  // (set by move_in: the stand-in module serves the game's saves from the card, so none are swapped)
static int move_in(u64 folder_id, u64 donor, FlowState *s) {
    saves_on_card = 0;
    left_folder = 0, move_why[0] = 0;
    char at[256], from[300], to[300];
    snprintf(at, sizeof at, CONTENTS "/%016llx", (unsigned long long)folder_of(folder_id));
    snprintf(from, sizeof from, "%s/exefs/main", G->home), snprintf(to, sizeof to, "%s/exefs.nsp", G->home);
    const int code = exists(from) || exists(to);
    snprintf(from, sizeof from, "%s/romfs.bin", G->home), snprintf(to, sizeof to, "%s/romfs", G->home);
    const int image = exists(from) || lfs_usb_image, loose = !lfs_usb_image && is_dir(to);
    if (lfs_usb_image && (!hen_reads_nx2ini() || !hen_has("usb image:"))) {
        say("an image on a USB drive needs the USB build of the nx2 fork's HEN: nothing moved\n");
        snprintf(move_why, sizeof move_why, "an image on a USB drive needs the nx2 fork's HEN (USB build)");
        return -1;
    }
    if (!code || (!image && !loose)) {
        say("the game's code or files aren't in %s (exefs/main or exefs.nsp; romfs.bin or romfs/)\n", G->home);
        snprintf(move_why, sizeof move_why, "its code or files aren't in its folder, %s (exefs/main or exefs.nsp; romfs.bin or romfs/)", G->home);
        return -1;
    }
    if (exists("sdmc:/kaihen/layeredfs/disabled")) say("NOTE: sdmc:/kaihen/layeredfs/disabled is there: kaiHEN won't serve the game\n");
    mkdir("sdmc:/kaihen", 0777);
    mkdir(CONTENTS, 0777);
    memset(s, 0, sizeof *s);
    snprintf(s->home, sizeof s->home, "%s", G->home);
    snprintf(s->slot, sizeof s->slot, "%s", G->saves);
    s->folder = folder_of(folder_id);
    s->romfs_dir = loose;
    char name[24], game_ex[300];
    snprintf(name, sizeof name, "%016llx", (unsigned long long)s->folder);
    snprintf(game_ex, sizeof game_ex, "%s/exefs", at);
    // (a game another start put there, nx2-layered's or one whose record is lost: not the donor's own mods. Set aside as them,
    // it would be put back in the title's place, and its saves swapped over the title's, at the next put back)
    // (a whole RomFS image with no code of a game beside it is a mod of the title's own, as kaiHEN 20261201 takes them: set
    // aside as its mods, below)
    const int game_code = listed_in(game_ex, "main") || listed_in(at, "exefs.nsp");
    if ((exists(at) || listed_in(CONTENTS, name)) &&
        (listed_in(game_ex, "sdk.nx2") || listed_in(at, "nx2.ini") ||
         (game_code && (listed_in(at, "romfs.bin") || listed_in(at, "romfs.whole") || listed_in(at, "romfs.layer.bin"))))) {
        say("%s holds a game another start put there (nx2-layered's?): put it back from there first. Nothing moved\n", at);
        left_folder = folder_of(folder_id);
        return -1;
    }
    if (exists(at) || listed_in(CONTENTS, name)) {  // (the donor's own mods, set aside while the game is in its place)
        snprintf(to, sizeof to, "%s.kept", at);
        if (exists(to) || rename(at, to)) {
            say("%s is there (the donor's own mods) and can't be set aside: nothing moved\n", at);
            snprintf(move_why, sizeof move_why, "the title's own mods, %s, couldn't be set aside (is there a %s.kept already?)", at, at);
            return -1;
        }
        s->kept = 1;
        say("the donor's own mods set aside: %s\n", to);
    }
    mkdir(at, 0777);
    if (flow_state_write(s)) {
        say("the state file can't be written: nothing moved\n");
        snprintf(move_why, sizeof move_why, "sdmc:/nx2-flow/.layered couldn't be written (is the card full, or read-only?)");
        rmdir(at);
        if (s->kept) snprintf(to, sizeof to, "%s.kept", at), rename(to, at);
        return -1;
    }
    // the whole-RomFS mark (an empty romfs.whole beside romfs.bin): made or deleted in the game's folder as the game's option
    // says, then moved in with the rest. A kaiHEN fork serves romfs.bin with it as the game's whole RomFS, in place of the
    // title's, instead of laying its files over the title's one by one (which a game of many files doesn't fit); stock kaiHEN
    // ignores it. It needs a romfs.bin: a game whose files are a romfs/ folder doesn't get it.
    snprintf(from, sizeof from, "%s/romfs.whole", G->home);
    if (G->whole && image) {
        FILE *mark = exists(from) ? NULL : fopen(from, "w");
        if (mark) fclose(mark);
        say(exists(from) ? "romfs.whole: romfs.bin is to be served as the whole RomFS (a kaiHEN fork; stock kaiHEN ignores it)\n"
                         : "romfs.whole couldn't be made: romfs.bin is laid over the title's files\n");
    } else {
        if (G->whole) say("romfs.whole not made: the game's files are a romfs/ folder, not a romfs.bin\n");
        if (exists(from) && remove(from)) say("romfs.whole couldn't be deleted from %s\n", G->home);
    }
    const int by_path = paths_in(at, image, loose);
    if (lfs_usb_image && !by_path) {
        say("nx2.ini couldn't be written for the USB image: nothing moved\n");
        snprintf(move_why, sizeof move_why, "nx2.ini couldn't be written in %s", at);
        flow_put_back();
        return -1;
    }
    if (by_path) s->romfs_dir = 0;  // (its romfs/ stays where it is)
    static const char *const parts[] = {"exefs", "exefs.nsp", "romfs.bin", "romfs", "romfs.whole", "romfs.layer.bin"};
    for (int k = 0; k < 6; k++) {
        if (by_path && k >= 2) break;  // (the files: named by nx2.ini)
        snprintf(from, sizeof from, "%s/%s", G->home, parts[k]);
        if (!exists(from)) continue;
        snprintf(to, sizeof to, "%s/%s", at, parts[k]);
        if (rename(from, to)) {
            say("the game's %s not moved to %s\n", parts[k], to);
            snprintf(move_why, sizeof move_why, "its %s couldn't be moved to %s", parts[k], at);
            flow_put_back();
            return -1;
        }
    }
    // (nx2-layered's: with Whole RomFS, the game's own system resource size for main.npdm, which the modified kaiHEN serves with
    // it (the title's otherwise): an empty main.npdm.srs.<8 hex> in the exefs folder, any earlier one taken out first. Put back
    // removes it (stand_in_out))
    char ex[300];
    snprintf(ex, sizeof ex, "%s/exefs", at);
    if (G->whole && game_srs_known && is_dir(ex)) {
        DIR *d = opendir(ex);
        if (d) {
            struct dirent *e;
            char name[400];
            while ((e = readdir(d)))
                if (!strncmp(e->d_name, "main.npdm.srs.", 14)) snprintf(name, sizeof name, "%s/%s", ex, e->d_name), remove(name);
            closedir(d);
        }
        char name[400];
        snprintf(name, sizeof name, "%s/main.npdm.srs.%08x", ex, (unsigned)game_srs);
        FILE *mark = fopen(name, "w");
        if (mark && !fclose(mark)) say("main.npdm's system resource size: the game's own, %u KB (served by the modified kaiHEN)\n", (unsigned)(game_srs >> 10));
        else say("main.npdm's system resource size couldn't be set: the title's own is used\n");
    }
    // (kaiHEN 20261201's name for the whole-RomFS mark, romfs.replace: made anew in the title's place; put back takes it out)
    if (G->whole && image && !by_path) {
        char name[400];
        snprintf(name, sizeof name, "%s/romfs.replace", at);
        FILE *mark = fopen(name, "w");
        if (!mark || fclose(mark)) say("romfs.replace couldn't be made: kaiHEN 20261201 lays romfs.bin over the title's files\n");
    }
    // (kaiHEN 20261201: the title's main.npdm with the game's system resource size and stack, and the service stand-in; for a
    // title other than the game itself. lfs_core.h)
    if (!is_self(donor) && is_dir(ex)) {
        if (!npdm_made(at, donor, folder_of(folder_id), game_srs, game_stack, G->kind == 4 ? game_flags_for(donor) : -1, 0 /* (game_gpu: not until it is tried with a game) */) && !is_32bit(donor)) {
            say("a 32-bit game in a 64-bit title's place needs the title's main.npdm made 32-bit, and it couldn't be: nothing started\n");
            snprintf(move_why, sizeof move_why, "it is a 32-bit game, and the title's main.npdm couldn't be made 32-bit");
            flow_put_back();
            return -1;
        }
        // (the module is 64-bit code: a 32-bit game's process can't load it)
        if (G->standin && standin_fits(G->kind)) {
            // (its saves straight from the card: the module opens the card through kaiHEN 20261201's RO; the game's options)
            const char *sv = G->sdsaves && G->saves && hen_serves_npdm() ? G->saves : NULL;
            if (sv) mkdirs_for(sv), mkdir(sv, 0777);  // (with its parents)
            else if (G->saves)
                say(G->sdsaves ? "saves: straight from the card needs kaiHEN 20261201 or later: swapped with the title's instead\n"
                               : "saves on the card: off (the game's options): swapped with the title's, as before\n");
            saves_on_card = standin_in(at, STANDIN_NSO, title_services(donor), sv, G->title) == 2;
            if (sv && !saves_on_card) say("saves: the module on the card can't serve them (an earlier one?): swapped with the title's instead\n");
        }
        else say(G->kind == 4 ? "the service stand-in isn't put in a 32-bit game (it is 64-bit code): a service the title doesn't allow is refused\n"
                              : "the service stand-in: off (the game's options): a service the title doesn't allow is refused, as the console "
                                "does, and the saves are swapped with the title's\n");
    }
    // (nx2-layered's name filter stand-in: when the game's folder has ngc-sdk.nso (nx2-layered's install makes it: the game's sdk
    // with its ProfanityFilter answering without the ngc:u service) and the game's options allow it, it goes in as the game's sdk,
    // the game's own set aside as sdk.nx2; only renames. Put back moves them back (stand_in_out))
    char ngc_sdk[300], sdk[400], aside[400];
    snprintf(ngc_sdk, sizeof ngc_sdk, "%s/ngc-sdk.nso", G->home);
    snprintf(sdk, sizeof sdk, "%s/sdk", ex), snprintf(aside, sizeof aside, "%s/sdk.nx2", ex);
    if (G->ngc && exists(ngc_sdk) && exists(sdk) && !exists(aside)) {
        if (rename(sdk, aside)) say("the name filter couldn't be put in (the game's sdk wasn't set aside): the console's is used\n");
        else if (rename(ngc_sdk, sdk)) {
            rename(aside, sdk);
            say("the name filter couldn't be put in: the console's is used\n");
        } else say("the name filter: the game's sdk with a filter that needs no service (ngc-sdk.nso)\n");
    }
    // the mods, COPIED where kaiHEN's LayeredFS reads a title's mods: their files as loose files in romfs/ (kaiHEN takes them
    // before romfs.bin's). A set laid out as AtmosphÃƒÂ¨re's (a romfs/ folder in it) gives that folder; else the set itself is the
    // RomFS's files (nx2-flow's mods/ as the game loader reads it), less its Code/ (the game loader's hooks). Its exefs/, if it has
    // one, isn't taken: it would be written over the game's own program. The copy is deleted when everything is put back; the
    // set itself is never touched. Not for a game whose own files are loose: they would be mixed.
    mods_listed();
    if (mod_n && by_path) {
        say("the mods (%d, the first %s): named by nx2.ini where they are, over the game's files\n", mod_n, mod_list[0]);
    } else for (int mk = 0; mk < mod_n; mk++) {
        const char *mod = mod_list[mk];
        if (loose) {
            say("the mods (%s) are not used: the game's own files are a romfs/ folder, which they would be mixed into\n", mod);
        } else {
            char src[300];
            snprintf(src, sizeof src, "%s/romfs", mod);
            const int atmosphere = is_dir(src);
            if (!atmosphere) snprintf(src, sizeof src, "%s", mod);
            snprintf(from, sizeof from, "%s/exefs", mod);
            if (is_dir(from)) say("the mods' exefs/ is not used: it would be written over the game's own program\n");
            snprintf(to, sizeof to, "%s/romfs", at);
            snprintf(s->mods, sizeof s->mods, "%s", mod);
            mods_errors = mods_files = 0;
            if (flow_state_write(s) || (mkdir(to, 0777) && !is_dir(to))) {  // (there already: an earlier mod's copy)
                say("the mods (%s) couldn't be copied in: the game starts without them\n", mod);
                s->mods[0] = 0;
                flow_state_write(s);
            } else {
                copy_tree(src, to, atmosphere ? NULL : "Code", 0);
                say("the mods (%s%s): %d files copied to %s%s\n", src, atmosphere ? ", laid out as AtmosphÃƒÂ¨re's" : "", mods_files, to,
                    mods_errors ? " WITH ERRORS (the card full?): some are missing" : "");
            }
        }
    }
    // the patches of the game's modules, copied where kaiHEN reads them (deleted when everything is put back)
    snprintf(from, sizeof from, "%s/exefs_patches", G->data);
    if (is_dir(from) && !exists(PATCHES)) {
        mkdir("sdmc:/kaihen/exefs_patches", 0777);
        snprintf(s->patches, sizeof s->patches, "%s", from);
        mods_errors = mods_files = 0;
        if (flow_state_write(s) || mkdir(PATCHES, 0777)) {
            say("the patches (%s) couldn't be copied in: the game starts without them\n", from);
            s->patches[0] = 0;
            flow_state_write(s);
        } else {
            copy_tree(from, PATCHES, NULL, 0);
            say("the patches: %d files copied to " PATCHES "%s\n", mods_files, mods_errors ? " WITH ERRORS" : "");
        }
    }
    say("the game's code and files are in %s\n", at);
    return 0;
}

// ---------------------------------------------------------------- a title's save made larger (nx2-layered's enlarge_saves)
// The title's save of each user, copied to the card first (.donor-saves/<title>/before-enlarge/<user>/; a copy that isn't whole
// leaves that user's save as it is), then made as large as the game asks (data and journal; never smaller: fsp-srv
// ExtendSaveDataFileSystem). For the title the last start found too small (lfs_launch's 2).
static u64 small_donor, small_need, small_journal;
static char small_log[300];

int lfs_enlarge(char *msg, size_t size) {
    msg[0] = 0;
    if (!small_donor) {
        snprintf(msg, size, "No title's save was found too small.");
        return -1;
    }
    const u64 donor = small_donor;
    log_file = fopen(small_log, "a");
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor, users, 16);
    const u64 need = (small_need + 0x3fff) & ~0x3fffull, jneed = (small_journal + 0x3fff) & ~0x3fffull;
    char top[160];
    snprintf(top, sizeof top, SAVES_ROOT "/.donor-saves/%016llx", (unsigned long long)folder_of(donor));
    mkdir(SAVES_ROOT, 0777), mkdir(SAVES_ROOT "/.donor-saves", 0777), mkdir(top, 0777);
    strcat(top, "/before-enlarge");
    mkdir(top, 0777);
    appletBeginBlockingHomeButton(0);
    int done = 0, bad = n < 0, already = 0;
    for (int k = 0; k < n; k++) {
        FsSaveDataExtraData x;
        memset(&x, 0, sizeof x);
        if (R_FAILED(fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&x, sizeof x, FsSaveDataSpaceId_User, users[k].save_data_id)) || !x.data_size) {
            say("enlarge: a user's save sizes can't be read: left as it is\n"), bad++;
            continue;
        }
        const u64 d = (u64)x.data_size > need ? (u64)x.data_size : need, j = (u64)x.journal_size > jneed ? (u64)x.journal_size : jneed;
        if (d == (u64)x.data_size && j == (u64)x.journal_size) {
            already++;
            continue;
        }
        char copy[256];
        user_dir(copy, sizeof copy, top, &users[k]);
        rm_tree(copy);
        FsFileSystem fs;
        copy_errors = 0;
        if (R_FAILED(open_save(&users[k], 0, &fs))) copy_errors++;
        else copy_dir(&fs, "/", copy, 0), fsFsClose(&fs);
        if (copy_errors) {
            say("enlarge: a user's save couldn't be copied whole first: left as it is\n"), bad++;
            continue;
        }
        const Result rc = fsExtendSaveDataFileSystem(FsSaveDataSpaceId_User, users[k].save_data_id, (s64)d, (s64)j);
        FsSaveDataExtraData y;
        memset(&y, 0, sizeof y);
        fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&y, sizeof y, FsSaveDataSpaceId_User, users[k].save_data_id);
        say("enlarge %016llx: %lld/%lld KB -> %lld/%lld KB: %x (now %lld/%lld KB)\n", (unsigned long long)donor, (long long)(x.data_size >> 10),
            (long long)(x.journal_size >> 10), (long long)(d >> 10), (long long)(j >> 10), rc, (long long)(y.data_size >> 10),
            (long long)(y.journal_size >> 10));
        if (R_FAILED(rc) || (u64)y.data_size < d || (u64)y.journal_size < j) bad++;
        else done++;
    }
    appletEndBlockingHomeButton();
    fits_forget();
    snprintf(msg, size, "%d user(s)' save enlarged to %llu KB (journal %llu KB)%s%s.%s", done, (unsigned long long)(need >> 10),
             (unsigned long long)(jneed >> 10), already ? ", the others were large enough" : "", bad ? "; SOME COULDN'T BE (the game's layered-log.txt says why)" : "",
             done ? " The copies taken first are in /nx2/.donor-saves/<title>/before-enlarge/." : "");
    if (log_file) fclose(log_file), log_file = NULL;
    small_donor = 0;
    return bad ? -1 : 0;
}

// The game's save size (need_save, need_journal): what it gives, else its installed copy's control data, else its saves on the
// card (nx2-layered's: twice what is there, the journal one and a half times), else not known (save_note 2).
static void need_of(const LfsGame *g) {
    need_save = g->save, need_journal = g->journal, save_note = 0;
    if (!need_save && !need_journal && has(g->title) && save_sizes(g->title, &need_save, &need_journal))
        say("the game's save, as its installed copy's control data asks: %llu KB, journal %llu KB\n", (unsigned long long)(need_save >> 10),
            (unsigned long long)(need_journal >> 10));
    if (need_save || need_journal) return;
    if (g->card_save) {
        const u64 mb = 1ull << 20, total = g->card_save;
        need_save = ((total * 2 + mb - 1) / mb) * mb;
        need_journal = ((total + total / 2 + mb - 1) / mb) * mb;
        save_note = 1;
        say("the game's save isn't told by any control data; from its saves on the card (%llu KB): taken as %llu KB, journal %llu KB\n",
            (unsigned long long)(total >> 10), (unsigned long long)(need_save >> 10), (unsigned long long)(need_journal >> 10));
    } else {
        save_note = 2;
        say("the game's save isn't told by any control data, and it has no saves on the card: its size isn't known\n");
    }
}
// (a size most games fit in, offered when the game's own isn't known: a part of the title's already larger is kept)
static const u64 kGuess = 32ull << 20, kJGuess = 16ull << 20;
// Whether the title's save is to be told of before the game runs in it: 1 smaller than the game's, 2 the game's size not known.
// The title to enlarge (lfs_enlarge) is remembered with the size it would take.
static int save_warning(u64 donor, u64 *sz, u64 *jn) {
    *sz = *jn = 0;
    const int known = save_sizes(donor, sz, jn);
    if (card_saves_planned()) return 0;
    if (save_note == 2) {
        small_donor = donor, small_need = *sz > kGuess ? *sz : kGuess, small_journal = *jn > kJGuess ? *jn : kJGuess;
        return 2;
    }
    if ((need_save || need_journal) && known && (*sz < need_save || *jn < need_journal)) {
        small_donor = donor, small_need = need_save, small_journal = need_journal;
        return 1;
    }
    return 0;
}
// the saves the game plays with in its own place: the console's own, unless the game's options chose a slot for that
static const char *self_slot(void) { return G->self_saves && G->self_saves[0] ? G->self_saves : NULL; }

int lfs_preview(const LfsGame *g, LfsPreview *o) {
    G = g;
    memset(o, 0, sizeof *o);
    log_file = NULL;  // (nothing of this is logged)
    if (R_FAILED(nsInitialize())) {
        snprintf(o->why, sizeof o->why, "The console's list of games can't be read.");
        return -1;
    }
    titles_read();
    need_of(g);
    need_none_on_card();
    host = read_host();
    lfs_host = host;
    lfs_aspace = g->aspace;
    lfs_self = g->title;
    game_npdm();
    lfs_bits_swap = g->kind == 4 && game_flags >= 0 && hen_serves_npdm();  // (lfs_donor.h)
    lfs_srs = g->whole ? 0 : game_srs;  // (Whole RomFS: the modified kaiHEN gives the game its own size)
    lfs_by_hand = g->mode == MODE_CURRENT || g->mode == MODE_TITLE;
    const u64 donor = pick();
    if (!donor) {
        snprintf(o->why, sizeof o->why, "%s", why);
        nsExit();
        return -1;
    }
    o->donor = donor;
    name_of(donor, o->name, sizeof o->name);
    if (!o->name[0]) snprintf(o->name, sizeof o->name, "the title %016llx", (unsigned long long)donor);
    o->self = is_self(donor);
    o->random = g->mode == MODE_RANDOM;
    o->card_out = !usable(donor);
    o->bits_unknown = g->kind == 4 && !o->self && !is_32bit(donor) && !(lfs_bits_swap && !bits_unknown(donor));
    if (!o->self) {
        const int f = npdm_flags(donor);
        o->bits = f < 0 ? 0 : (f & 1) ? 64 : 32;
    }
    game_services_missing(donor, o->services, sizeof o->services);
    o->note = save_note;
    o->standin_old = standin_old(donor);
    small_donor = 0;
    if (!o->self || self_slot()) {
        u64 sz = 0, jn = 0;
        if (o->self) save_sizes(donor, &sz, &jn);
        else o->small = save_warning(donor, &sz, &jn);
        o->save = sz, o->journal = jn;
        o->need = o->small == 2 ? small_need : need_save, o->need_journal = o->small == 2 ? small_journal : need_journal;
        if (o->small) snprintf(small_log, sizeof small_log, "%s/layered-log.txt", g->data);
    }
    nsExit();
    return 0;
}

int lfs_launch(const LfsGame *g, char *msg, size_t size) {
    G = g;
    msg[0] = 0;
    char path[300];
    mkdir(g->data, 0777);
    snprintf(path, sizeof path, "%s/layered-log.txt", g->data);
    log_file = fopen(path, "w");
    say("%s (%016llx), %s, by kaiHEN's LayeredFS (nx2-flow)\nits files: %s\n", g->name, (unsigned long long)g->title, kind_name(g->kind), g->home);
    int result = -1;
    if (lfs_in_place()) {
        say("putting back what an earlier start moved\n");
        if (flow_put_back() < 0 || put_back() < 0) {
            snprintf(msg, size, "What an earlier start moved couldn't all be put back, so nothing more is done. The game's "
                     "layered-log.txt says what is left.");
            goto end;
        }
    }
    if (R_FAILED(nsInitialize())) {
        snprintf(msg, size, "The console's list of games can't be read: nothing was done.");
        goto end;
    }
    titles_read();
    need_of(g);
    need_none_on_card();
    host = read_host();
    lfs_host = host;
    lfs_aspace = g->aspace;
    lfs_self = g->title;
    game_npdm();
    lfs_bits_swap = g->kind == 4 && game_flags >= 0 && hen_serves_npdm();
    lfs_srs = g->whole ? 0 : game_srs;
    lfs_by_hand = g->mode == MODE_CURRENT || g->mode == MODE_TITLE;  // (kind 4: a title of unknown kind only when chosen so)
    asked_n = 0;
    say("titles on the console (with any game card it knows): %d; the menu runs over %016llx\n", lfs_n, (unsigned long long)host);
    const u64 donor = pick();
    if (!donor) {
        say("no donor: %s\n", why);
        snprintf(msg, size, "%s", why);
        nsExit();
        goto end;
    }
    char dname[256] = {0};
    name_of(donor, dname, sizeof dname);
    if (!dname[0]) snprintf(dname, sizeof dname, "the title %016llx", (unsigned long long)donor);
    if (standin_old(donor) == 2) {
        say("the service stand-in on the card (" STANDIN_NSO ") is an earlier one, which closes a native game as it starts: not started\n");
        snprintf(msg, size, "The service stand-in on the card (/nx2-flow/standin.nso) is an earlier one, which closes a Switch 2 game as it "
                 "starts. Copy the standin.nso of this version's zip over it (it isn't part of nx2-flow.nro), or set Service stand-in to "
                 "Off for this game. Nothing was moved.");
        nsExit();
        goto end;
    }
    // a 32-bit game in place of a title whose kind can't be read (chosen by hand): asked twice before (nx2-layered's), since in
    // place of a 64-bit title the console closes the game with an error as it starts
    if (g->kind == 4 && !is_self(donor) && !is_32bit(donor) && !(lfs_bits_swap && !bits_unknown(donor)) && !g->bits_ok) {
        say("the donor's kind can't be read: it may be 64-bit\n");
        snprintf(msg, size, "Careful: whether %s is a 32-bit game can't be read on this console. This game is 32-bit, and runs only in "
                 "place of a 32-bit title: in place of a 64-bit one it won't start (the console closes it with an error; nothing is "
                 "damaged, and opening nx2-flow again puts everything back).", dname);
        nsExit();
        result = 3;
        goto end;
    }
    // (nx2-layered's: the services the game uses that the title doesn't allow: it runs with that title's permissions, and may close
    // with an error when it uses one. Said once; with `svc_ok` it starts all the same)
    char missing_svc[400];
    if (!g->svc_ok && game_services_missing(donor, missing_svc, sizeof missing_svc)) {
        say("services the game uses that %016llx doesn't allow: %s\n", (unsigned long long)donor, missing_svc);
        snprintf(msg, size, "%s doesn't allow services this game uses: %s. The game runs with that title's permissions, so it is refused "
                 "them, and it may close with an error when it uses one (ngc:u, for one, is the check of a name as it is entered).",
                 dname, missing_svc);
        nsExit();
        result = 4;
        goto end;
    }
    u64 sz = 0, jn = 0;
    const int warn = is_self(donor) || g->warned ? 0 : save_warning(donor, &sz, &jn);
    if (warn) {
        char has_[96] = "";
        if (sz || jn) snprintf(has_, sizeof has_, " (%llu KB, journal %llu KB)", (unsigned long long)(sz >> 10), (unsigned long long)(jn >> 10));
        if (warn == 1) {
            say("the donor's save is smaller than the game's: %llu/%llu KB, journal %llu/%llu KB\n", (unsigned long long)(sz >> 10),
                (unsigned long long)(need_save >> 10), (unsigned long long)(jn >> 10), (unsigned long long)(need_journal >> 10));
            snprintf(msg, size, "%s's save%s is smaller than this game's asks for (%llu KB, journal %llu KB%s). The game saves into it and "
                     "can't make it larger: saving may fail, or the game may close when it saves.", dname, has_,
                     (unsigned long long)(need_save >> 10), (unsigned long long)(need_journal >> 10),
                     save_note == 1 ? ", as taken from its saves on the card" : "");
        } else {
            say("the game's save size isn't known: said before it starts (enlarging offered: %llu KB, journal %llu KB)\n",
                (unsigned long long)(small_need >> 10), (unsigned long long)(small_journal >> 10));
            snprintf(msg, size, "How large a save this game needs isn't known (its files have no control data, and it has no saves on the "
                     "card yet). It saves into %s's%s: if that is too small, the game closes with an error when it saves. Enlarging "
                     "makes it %llu MB, journal %llu MB, which most games fit in.", dname, has_, (unsigned long long)(small_need >> 20),
                     (unsigned long long)(small_journal >> 20));
        }
        nsExit();
        snprintf(small_log, sizeof small_log, "%s/layered-log.txt", g->data);
        result = 2;
        goto end;
    }
    const u64 run = run_id(donor);
    const int card_out = !usable(donor);
    nsExit();
    say("the donor: %016llx, %s (runs as %016llx)%s%s\n", (unsigned long long)donor, dname, (unsigned long long)run,
        is_self(donor) ? " (the game itself)" : "", card_out ? "; its game card isn't in" : "");
    // the slot the game plays with, swapped into the title's saves. In its own place the console's saves are its own, used as they
    // are unless its options chose a slot for that (nx2-layered's selfsave): then swapped as any title's, its own copied aside first
    const char *slot = is_self(donor) ? self_slot() : g->saves;
    if (slot) back_up_saves(donor);
    FlowState s;
    if (move_in(run, donor, &s) < 0) {
        if (left_folder) {
            snprintf(msg, size, "%s already has another game in its place (kaiHEN's folder of %016llx), left by an earlier start with no "
                     "record of it, so nothing was moved over it.", dname, (unsigned long long)left_folder);
            result = 5;
            goto end;
        }
        snprintf(msg, size, "The game couldn't be put in place: %s. Nothing was started. (%s/layered-log.txt has the whole log.)",
                 move_why[0] ? move_why : "its code or files couldn't be moved", g->data);
        goto end;
    }
    if (slot && saves_on_card) {
        // (served from the card by the module: nothing swapped, so nothing to swap back)
        s.donor = folder_of(donor);
        snprintf(s.slot, sizeof s.slot, "%s", slot);
        s.saves = 0;
        flow_state_write(&s);
        say("saves: %s, read and written there by the game itself; the title's own saves are left as they are\n", slot);
    } else if (slot) {
        s.donor = folder_of(donor);
        snprintf(s.slot, sizeof s.slot, "%s", slot);
        s.saves = swap_in(donor, slot);
        if (flow_state_write(&s) && s.saves)
            say("saves: the state file can't be written: the swapped saves would not be put back\n");
    } else {
        say("saves: the console's own (the game runs in place of itself; no slot chosen for that): nothing swapped\n");
    }
    if (card_out) {
        snprintf(msg, size, "%s is set up in place of %s, which isn't here now. In this order:\n1. Close this title: HOME, then X. Don't take "
                 "any game card out before it is closed.\n2. Insert the game card of %s (or download it).\n3. Start %s from HOME: it "
                 "starts %s.\nTo undo it instead, open nx2-flow again: it puts everything back.", g->name, dname, dname, dname, g->name);
        result = 1;
        goto end;
    }
    Result rc;
    if (folder_of(donor) == folder_of(host)) {
        rc = appletRestartProgram(NULL, 0);
        say("the program restarted (the same title): %x\n", rc);
        if (R_FAILED(rc)) rc = appletRequestLaunchApplication(donor, NULL), say("  asked to start it instead: %x\n", rc);
    } else {
        rc = appletRequestLaunchApplication(donor, NULL);
        say("asked the system to start %016llx: %x\n", (unsigned long long)donor, rc);
    }
    if (R_FAILED(rc)) {
        say("not started: the game stays in the donor's place\n");
        snprintf(msg, size, "%s is set up in place of %s, which couldn't be started from here. Close this title (HOME, then X), then start "
                 "%s from HOME: it starts %s. To undo it instead, open nx2-flow again.", g->name, dname, dname, g->name);
        result = 1;
        goto end;
    }
    say("done: the menu ends, the system starts the donor\n");
    result = 0;
end:
    if (log_file) fclose(log_file), log_file = NULL;
    return result;
}
