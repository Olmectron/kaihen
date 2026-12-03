// From nx2-layered (MIT; layered/lfs_core.h of its development, b8d0584), shared with it: changes made here go there too, and
// back. nx2-flow's one change: swap_out_dir, swap_out with the slot's folder given whole (nx2-flow keeps a game's saves in its
// own folder).
//
// What a game's direct program (launcher.c) and the program that puts everything back (restore.c) share: the state of a game in a
// donor's place (/nx2/.layered) and how it is undone, the copies of saves between the console and the card, and a title's
// name from its control data. Included once by each (static functions: one program each).
//
// Two hooks, both NULL in launcher.c: lfs_said gets each line written to the log, lfs_copied each file a copy is at (restore.c
// shows them on screen).
#pragma once
#pragma GCC diagnostic ignored "-Wunused-function"  // (each program uses some of these)
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <switch.h>

#define ROOT "sdmc:/nx2"                    // (the games' folders, their saves, the donors' saves, the state)
#define STATE ROOT "/.layered"
#define OLD_ROOT "sdmc:/nx2-relink"            // (where these were before nx2-layered was its own tool: a state left there is put
#define OLD_STATE OLD_ROOT "/.layered"         // back too)
#define CONTENTS "sdmc:/kaihen/contents"

static void (*lfs_said)(const char *line);
static void (*lfs_copied)(const char *path);

static FILE *log_file;

static void say(const char *fmt, ...) {
    char line[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    if (log_file) fputs(line, log_file), fflush(log_file);
    if (lfs_said) lfs_said(line);
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static u64 folder_of(u64 id) { return id & ~0xFFFull; }
// Whether a folder lists an entry of that name. Not stat: a file that kaiHEN 20261130.1 (civ-autoloader 1.4) holds open, in the
// folder of the title the homebrew menu runs over, can't be stat'ed, and was taken as gone (2026-11-30: a Put back said "moved
// back" and removed its state while the game's code and files stayed in the title's place)
static int listed_in(const char *dir, const char *name) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d))) found = !strcmp(e->d_name, name);
    closedir(d);
    return found;
}
// The state of a game in a title's place: its name, the title's folder in kaiHEN's, whether saves were swapped, and the slot;
// 0 when there is none
// (whether the state says the game's saves are served from the card by the stand-in module: its 7th field, written by a start
// that didn't swap them. A state without it, or one of a start that swapped them, is 0)
static int state_card(const char *state) {
    FILE *f = fopen(state, "r");
    if (!f) return 0;
    char g[64] = {0};
    unsigned long long fo = 0, donor = 0;
    int kept = 0, sv = 0, sl = 1, card = 0;
    const int got = fscanf(f, "%63s %llx %d %llx %d %d %d", g, &fo, &kept, &donor, &sv, &sl, &card);
    fclose(f);
    return got == 7 && card == 1;
}
static int state_read(const char *state, char *game, size_t game_size, u64 *folder, int *saves, int *slot) {
    FILE *f = fopen(state, "r");
    if (!f) return 0;
    char g[64] = {0};
    unsigned long long fo = 0, donor = 0;
    int kept = 0, sv = 0, sl = 1;
    const int got = fscanf(f, "%63s %llx %d %llx %d %d", g, &fo, &kept, &donor, &sv, &sl);
    fclose(f);
    if (got < 3) return 0;
    snprintf(game, game_size, "%s", g);
    *folder = fo, *saves = got >= 5 ? sv : 0, *slot = got >= 6 ? sl : 1;
    return 1;
}
// (a path's last part, looked for in its folder's list: see listed_in)
static int listed_in_path(const char *path) {
    char dir[600];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash) return 0;
    *slash = 0;
    return listed_in(dir, slash + 1);
}
// Each file of a folder, by its path under base: called as fn(rel, ctx). Folders gone into to depth 12.
typedef void (*FileFn)(const char *rel, void *ctx);
static void walk_files(const char *base, const char *rel, int depth, FileFn fn, void *ctx) {
    char dir[700];
    snprintf(dir, sizeof dir, rel[0] ? "%s/%s" : "%s%s", base, rel);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    char sub[700];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(sub, sizeof sub, rel[0] ? "%s/%s" : "%s%s", rel, e->d_name);
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", base, sub);
        if (is_dir(full)) {
            if (depth < 12) walk_files(base, sub, depth + 1, fn, ctx);
        } else
            fn(sub, ctx);
    }
    closedir(d);
}
// The mods turned on, in order: their names (folders of <home>/mods) from <home>/mods.cfg, as listed in the folder (by name)
static int mods_on_list(const char *home, char names[][64], int most) {
    char cfg_path[300];
    snprintf(cfg_path, sizeof cfg_path, "%s/mods.cfg", home);
    static char on[64][64];
    int n_on = 0;
    FILE *f = fopen(cfg_path, "r");
    if (f) {
        char line[128];
        while (n_on < 64 && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0]) snprintf(on[n_on++], sizeof on[0], "%s", line);
        }
        fclose(f);
    }
    int n = 0;
    for (int k = 0; k < n_on && n < most; k++) {
        char dir[400];
        snprintf(dir, sizeof dir, "%s/mods/%s", home, on[k]);
        if (is_dir(dir)) snprintf(names[n++], 64, "%s", on[k]);
    }
    // (in the folder's order, by name: the one later in it wins a file two have)
    for (int a = 0; a < n; a++)
        for (int b = a + 1; b < n; b++)
            if (strcasecmp(names[a], names[b]) > 0) {
                char t[64];
                memcpy(t, names[a], 64), memcpy(names[a], names[b], 64), memcpy(names[b], t, 64);
            }
    return n;
}
// ---- Mods (a game's own folder of them: /nx2/<game>/mods/<mod>/, each with romfs/ and, if it has code, exefs/) ----
// At a start, the files of the mods turned on (/nx2/<game>/mods.cfg, one name a line) are MOVED into the title's place in
// kaiHEN's folder (renamed on the card: instant, nothing copied): romfs/<path> over the game's files, exefs/<file> in place of the
// game's code file of that name. Two mods with the same file: the one later in the list (by name) is used, the other's file
// stays in its mod. A file of the game's own that a mod takes the place of is set aside as <file>.nx2game. Each move is written
// to /nx2/<game>/mods-in.txt as it is done, so that Put back (mods_out) moves every file back to its mod, whatever happened.
// Lines: "M\t<in kaiHEN's folder>\t<in the mod>" a mod's file moved in; "U\t<in kaiHEN's folder>" the last such move there undone
// (another mod's file took its place); "A\t<in kaiHEN's folder>" the game's own file there set aside as <...>.nx2game.
#define MODS_IN_LOG "mods-in.txt"
static void mkdirs_for(const char *file) {  // (the folders a file is to be in)
    char p[512];
    snprintf(p, sizeof p, "%s", file);
    for (char *s = p + 6; *s; s++)  // (past "sdmc:/")
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0777);
            *s = '/';
        }
}
// (folders left empty under dir, taken out; dir too if it ends empty)
static void prune_empty(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    char names[64][256];
    int n = 0;
    struct dirent *e;
    char full[600];
    while ((e = readdir(d)) && n < 64) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (is_dir(full)) snprintf(names[n++], sizeof names[0], "%s", e->d_name);
    }
    closedir(d);
    char sub[600];
    for (int k = 0; k < n; k++) {
        snprintf(sub, sizeof sub, "%s/%s", dir, names[k]);
        prune_empty(sub);
    }
    rmdir(dir);  // (fails, as it should, while anything is in it)
}
typedef struct {
    char kind;
    char *dst, *src;
    int live;
} ModMove;
// Every mod's file back in its mod, and the game's own set-aside files back in their places. 0 when all of it went, or there
// was nothing; -1 else (the record stays, for the next try). home: the game's folder; at: the title's place in kaiHEN's folder.
static int mods_out(const char *home, const char *at) {
    char log_path[300];
    snprintf(log_path, sizeof log_path, "%s/" MODS_IN_LOG, home);
    FILE *f = fopen(log_path, "r");
    if (!f) return 0;
    ModMove *mv = NULL;
    int n = 0, cap = 0, bad = 0;
    static char line[1200];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[1] != '\t') continue;
        char *dst = line + 2, *src = strchr(dst, '\t');
        if (src) *src++ = 0;
        if (line[0] == 'U') {  // (the last live move to that place: undone already)
            for (int k = n - 1; k >= 0; k--)
                if (mv[k].kind == 'M' && mv[k].live && !strcmp(mv[k].dst, dst)) {
                    mv[k].live = 0;
                    break;
                }
            continue;
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 256;
            ModMove *grown = realloc(mv, sizeof *mv * cap);
            if (!grown) break;
            mv = grown;
        }
        mv[n].kind = line[0], mv[n].live = 1;
        mv[n].dst = strdup(dst), mv[n].src = src ? strdup(src) : NULL;
        n++;
    }
    fclose(f);
    int back = 0;
    for (int k = n - 1; k >= 0; k--) {  // (the mods' files, last moved first)
        if (mv[k].kind != 'M' || !mv[k].live || !mv[k].src) continue;
        if (!listed_in_path(mv[k].dst)) continue;  // (not there: gone back already)
        mkdirs_for(mv[k].src);
        if (rename(mv[k].dst, mv[k].src)) say("  a mod's file, %s, not moved back to %s\n", mv[k].dst, mv[k].src), bad = 1;
        else {
            back++;
            if (lfs_copied) lfs_copied(mv[k].src);  // (for the progress on screen)
        }
    }
    for (int k = n - 1; k >= 0; k--) {  // (the game's own files that were set aside)
        if (mv[k].kind != 'A') continue;
        char aside[700];
        snprintf(aside, sizeof aside, "%s.nx2game", mv[k].dst);
        if (listed_in_path(aside) && rename(aside, mv[k].dst)) say("  %s not put back as %s\n", aside, mv[k].dst), bad = 1;
    }
    for (int k = 0; k < n; k++) free(mv[k].dst), free(mv[k].src);
    free(mv);
    if (!bad) {
        char romfs[300];
        snprintf(romfs, sizeof romfs, "%s/romfs", at);
        prune_empty(romfs);  // (the folders made for the mods' files; the game's own loose files, if any, stay)
        remove(log_path);
        if (back) say("mods: %d file(s) moved back to their mods\n", back);
    }
    return bad ? -1 : 0;
}
// Whether kaiHEN's HEN on the card is the nx2 fork's that reads nx2.ini (sdmc:/kaihen/contents/<id>/nx2.ini: where the title's
// RomFS image and mod folders are, so that they needn't be moved in): its file has that name in it. Read once.
// One block of LZ4 (an NSO's segment), into out; how many bytes it made, 0 when it isn't one that fits.
static size_t lz4_block(const unsigned char *in, size_t in_size, unsigned char *out, size_t out_size) {
    size_t i = 0, o = 0;
    while (i < in_size) {
        const unsigned token = in[i++];
        size_t n = token >> 4;
        if (n == 15) {
            unsigned char more;
            do {
                if (i >= in_size) return 0;
                more = in[i++], n += more;
            } while (more == 255);
        }
        if (n > in_size - i || n > out_size - o) return 0;
        memcpy(out + o, in + i, n), i += n, o += n;
        if (i >= in_size) break;  // (the last literals: no match follows them)
        if (in_size - i < 2) return 0;
        const size_t back = (size_t)in[i] | (size_t)in[i + 1] << 8;
        i += 2;
        size_t m = token & 15;
        if (m == 15) {
            unsigned char more;
            do {
                if (i >= in_size) return 0;
                more = in[i++], m += more;
            } while (more == 255);
        }
        m += 4;
        if (!back || back > o || m > out_size - o) return 0;
        for (size_t k = 0; k < m; k++, o++) out[o] = out[o - back];  // (byte by byte: a match may run into itself)
    }
    return o;
}
// Whether kaiHEN's HEN on the card has a text in it. Its file is an NSO: a header of 0x100 bytes, then its code, read-only data
// and data, each compressed (LZ4) when its flag says so; a text is looked for in each, decompressed.
static int hen_has(const char *text) {
    FILE *f = fopen("sdmc:/kaihen/bin/hen/main", "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = size > 0x100 && size < (8 << 20) ? malloc((size_t)size) : NULL;
    const int whole = d && fread(d, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    int known = 0;
    const size_t want = strlen(text);
    if (whole && !memcmp(d, "NSO0", 4)) {
        u32 flags;
        memcpy(&flags, d + 0x0C, 4);
        for (int k = 0; k < 3 && !known; k++) {
            u32 at, plain, kept;
            memcpy(&at, d + 0x10 + 0x10 * k, 4), memcpy(&plain, d + 0x18 + 0x10 * k, 4), memcpy(&kept, d + 0x60 + 4 * k, 4);
            if (at > (u32)size || kept > (u32)size - at || !plain || plain > (16u << 20)) continue;
            const unsigned char *seg = d + at;
            size_t n = kept;
            unsigned char *out = NULL;
            if (flags >> k & 1) {
                out = malloc(plain);
                n = out ? lz4_block(d + at, kept, out, plain) : 0;
                seg = out;
            }
            for (size_t j = 0; seg && j + want <= n && !known; j++)
                if (seg[j] == (unsigned char)text[0] && !memcmp(seg + j, text, want)) known = 1;
            free(out);
        }
    }
    free(d);
    return known;
}
static int hen_reads_nx2ini(void) {
    static int known = -1;
    if (known < 0) known = hen_has("nx2.ini");
    return known;
}
// Whether kaiHEN on the card is 20261201 or later, which serves a main.npdm put in a game's code when its signed part and
// permissions are the title's (and came with romfs.replace, whose name its HEN has in it). Read once.
static int hen_serves_npdm(void) {
    static int known = -1;
    if (known < 0) known = hen_has(".replace") || hen_has("romfs.replace");
    return known;
}
typedef struct {
    FILE *log;
    const char *at, *mod_dir;
    char **dst, **src;  // (the moves done so far, live: to give an earlier mod's file back when a later one has it too)
    int n, cap, moved, failed, set_aside;
    int by_path;  // (the mods' romfs/ named by nx2.ini instead: only exefs/ moved)
} ModsIn;
static void mod_file_in(const char *rel, void *ctx) {
    ModsIn *m = ctx;
    if (strncmp(rel, "romfs/", 6) && strncmp(rel, "exefs/", 6)) return;  // (only those: Code/, about.txt and the like stay)
    if (m->by_path && !strncmp(rel, "romfs/", 6)) return;
    if (!strncmp(rel, "exefs/", 6) && strchr(rel + 6, '/')) return;  // (exefs/ is one level)
    char dst[900], src[900];
    snprintf(dst, sizeof dst, "%s/%s", m->at, rel), snprintf(src, sizeof src, "%s/%s", m->mod_dir, rel);
    mkdirs_for(dst);
    int earlier = -1;
    for (int k = m->n - 1; k >= 0 && earlier < 0; k--)
        if (m->dst[k] && !strcmp(m->dst[k], dst)) earlier = k;
    if (earlier >= 0) {  // (an earlier mod's file there: back to its mod, this one goes in)
        if (rename(dst, m->src[earlier])) {
            m->failed++;
            return;
        }
        fprintf(m->log, "U\t%s\n", dst), fflush(m->log);
        free(m->dst[earlier]), free(m->src[earlier]);
        m->dst[earlier] = m->src[earlier] = NULL;
    } else if (exists(dst)) {  // (the game's own file there: set aside)
        char aside[920];
        snprintf(aside, sizeof aside, "%s.nx2game", dst);
        if (exists(aside) || rename(dst, aside)) {
            m->failed++;
            return;
        }
        fprintf(m->log, "A\t%s\n", dst), fflush(m->log);
        m->set_aside++;
    }
    if (rename(src, dst)) {
        m->failed++;
        return;
    }
    fprintf(m->log, "M\t%s\t%s\n", dst, src), fflush(m->log);
    if (lfs_copied) lfs_copied(dst);  // (for the progress on screen)
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 256;
        m->dst = realloc(m->dst, sizeof *m->dst * m->cap), m->src = realloc(m->src, sizeof *m->src * m->cap);
    }
    m->dst[m->n] = strdup(dst), m->src[m->n] = strdup(src), m->n++;
    m->moved++;
}
// The mods turned on moved into the title's place (at), as said above. 0, or -1 when the record can't be written (nothing moved).
static int mods_in(const char *home, const char *at, int by_path) {
    static char names[64][64];
    const int n = mods_on_list(home, names, 64);
    if (!n) {
        say("mods: none turned on\n");
        return 0;
    }
    char log_path[300];
    snprintf(log_path, sizeof log_path, "%s/" MODS_IN_LOG, home);
    ModsIn m = {0};
    m.at = at, m.by_path = by_path;
    if (!(m.log = fopen(log_path, "a"))) {
        say("mods: the record of their moves (%s) can't be written: none put in\n", log_path);
        return -1;
    }
    for (int k = 0; k < n; k++) {
        char dir[400];
        snprintf(dir, sizeof dir, "%s/mods/%s", home, names[k]);
        m.mod_dir = dir;
        const int moved = m.moved, failed = m.failed, aside = m.set_aside;
        walk_files(dir, "", 0, mod_file_in, &m);
        say("mods: %s: %d file(s) put in%s%s\n", names[k], m.moved - moved,
            m.set_aside > aside ? " (some in place of the game's own, set aside)" : "", m.failed > failed ? "; SOME couldn't be" : "");
    }
    fclose(m.log);
    for (int k = 0; k < m.n; k++) free(m.dst[k]), free(m.src[k]);
    free(m.dst), free(m.src);
    return 0;
}


// ---------------------------------------------------------------- kaiHEN 20261201: the title's main.npdm, the service stand-in
// kaiHEN 20261201 serves a main.npdm put in the game's exefs/ in place of the title's when its ACID and ACI0 (the signed part,
// and the permissions) are the title's own: only the header before them changes. So the title's own (its copy,
// sdmc:/nx2/.npdm/<title>.npdm, kept when the title was looked at) is put there with the game's system resource size (the memory
// the kernel keeps for the process's objects) and its main thread's stack, where they are larger. Earlier kaiHEN without that
// check serves it too (it is the title's, signed as it is); with a check that refuses it, the title's own is used. Its mark,
// main.npdm.nx2, tells Put back that it is the launcher's (stand_in_out, lfs_core.h).
// (game_flags: a 32-bit game's flags byte, 0x0C (bit 0 clear: 32-bit; bits 1-3 its address space), put in when the title is
// 64-bit, so that its process is made 32-bit; -1 for a 64-bit game)
// (the copy is the program that runs: run, an enhanced edition's 04; donor, its record, only when it is the same program. Returns
// 0 when a 32-bit game's process would be made 64-bit (its flags not put in); 1 otherwise)
// game_gpu: the game's graphics memory (the header's word 0x10, a native Switch 2 title's: its limit of memory for the GPU).
// It is raised to the game's only when the title has one of its own: a title with none (a Switch game's) gets the console's
// own amount, which a number written here could make smaller.
static int npdm_made(const char *at, u64 donor, u64 run, u32 game_srs, u32 game_stack, int game_flags, u32 game_gpu) {
    static u8 d[0x10000];
    char p[128], to[300];
    size_t size = 0;
    const u64 ids[2] = {run, donor};
    const int tries = (donor & ~0xFFFull) == (run & ~0xFFFull) ? 2 : 1;
    for (int k = 0; k < tries && !size; k++) {
        snprintf(p, sizeof p, "sdmc:/nx2/.npdm/%016llx.npdm", (unsigned long long)ids[k]);
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        size = fread(d, 1, sizeof d, f);
        fclose(f);
        if (size < 0x80 || size == sizeof d || memcmp(d, "META", 4)) size = 0;
    }
    const int want32 = game_flags >= 0 && !(game_flags & 1);
    if (!size) {
        say("main.npdm: the title's own wasn't read, so it is used as it is (the game's system resource size and stack aren't set)\n");
        return !want32;
    }
    u32 srs, stack, gpu;
    memcpy(&srs, d + 0x14, 4), memcpy(&stack, d + 0x1C, 4), memcpy(&gpu, d + 0x10, 4);
    const u32 want_gpu = gpu && game_gpu > gpu ? game_gpu : gpu;
    const u32 want_srs = game_srs > srs ? game_srs : srs, want_stack = game_stack > stack ? game_stack : stack;
    const int bits = game_flags >= 0 && !(game_flags & 1) && (d[0x0C] & 1);
    if (bits) {
        say("main.npdm: the title is 64-bit and the game 32-bit: its flags byte made the game's (%02x, was %02x)\n",
            (unsigned)game_flags & 0xFF, (unsigned)d[0x0C]);
        d[0x0C] = (u8)game_flags;
    }
    if (want_srs == srs && want_stack == stack && want_gpu == gpu && !bits) {
        say("main.npdm: the title's own fits the game (system resources %u KB, stack %u KB)\n", srs >> 10, stack >> 10);
        return !want32 || !(d[0x0C] & 1);
    }
    memcpy(d + 0x14, &want_srs, 4), memcpy(d + 0x1C, &want_stack, 4), memcpy(d + 0x10, &want_gpu, 4);
    if (want_gpu != gpu) say("main.npdm: graphics memory made the game's, %u MB (the title's %u)\n", want_gpu >> 20, gpu >> 20);
    // (a main.npdm of the game's own in its code (nx2-flow's games have one; kaiHEN serves it only when it is the title's) set
    // aside as main.npdm.game.nx2, and given back at Put back)
    char own[300], aside_own[300];
    snprintf(own, sizeof own, "%s/exefs/main.npdm", at), snprintf(aside_own, sizeof aside_own, "%s/exefs/main.npdm.game.nx2", at);
    if (exists(own) && (exists(aside_own) || rename(own, aside_own))) {
        say("main.npdm: the game's own couldn't be set aside, so the title's isn't put in\n");
        return !bits;
    }
    snprintf(to, sizeof to, "%s/exefs/main.npdm.nx2", at);
    FILE *mark = fopen(to, "w");
    if (!mark || fclose(mark)) {
        say("main.npdm: its mark couldn't be written, so none is put in\n");
        if (exists(aside_own)) rename(aside_own, own);
        return !bits;
    }
    snprintf(to, sizeof to, "%s/exefs/main.npdm", at);
    FILE *f = fopen(to, "wb");
    const int ok = f && fwrite(d, 1, size, f) == size;
    if (f && fclose(f)) f = NULL;
    if (ok && f) say("main.npdm: the title's own, with the game's system resources %u KB (the title's %u) and stack %u KB (%u); "
                     "kaiHEN 20261201 serves it\n", want_srs >> 10, srs >> 10, want_stack >> 10, stack >> 10);
    else {
        remove(to);
        snprintf(to, sizeof to, "%s/exefs/main.npdm.nx2", at), remove(to);
        if (exists(aside_own)) rename(aside_own, own);
        say("main.npdm couldn't be written: the title's own is used\n");
        return !bits;
    }
    return 1;
}

// Whether the stand-in module answers a refused service of this name (as the kaiHEN fork's standin.c decides: never the core
// ones, and not the forms an SDK asks for first and gets past). Those may be taken as allowed in the services warning.
static int standin_covers(const char *n) {
    static const char *const core[] = {"nv", "vi:", "dispdrv", "gsv", "hid", "fsp", "applet", "aud", "ldr", "sm:", "lm", "apm",
                                       "set", "time", "pl:", "ro:", "pm:"};
    for (size_t k = 0; k < sizeof core / sizeof *core; k++)
        if (!strncmp(n, core[k], strlen(core[k]))) return 0;
    const char *colon = strchr(n, ':');
    static const char *const first[] = {":a", ":s", ":sys", ":m", ":r"};
    for (size_t k = 0; colon && k < sizeof first / sizeof *first; k++)
        if (!strcmp(colon, first[k])) return 0;
    return 1;
}
// The title's services, and those of the game's ("name " each) that the stand-in answers: what the services warning takes as
// allowed when the stand-in goes in. out is the list.
static const char *standin_allowed(const char *allowed, const char *game, char *out, size_t size) {
    snprintf(out, size, "%s", allowed ? allowed : "");
    for (const char *c = game; *c;) {
        while (*c == ' ') c++;
        const size_t n = strcspn(c, " ");
        char name[16];
        if (n && n < sizeof name) {
            memcpy(name, c, n), name[n] = 0;
            const size_t used = strlen(out);
            if (standin_covers(name) && used + n + 2 < size) snprintf(out + used, size - used, " %s", name);
        }
        c += n;
    }
    return out;
}

// What a stand-in module is, told from its file: STANDIN_KNOWN, one this can put in (a plain NSO with the services' mark);
// STANDIN_NATIVE, it loads in a native game too (its code's first word is the older modules' branch: a newer game's rtld takes
// any other for the newer form, and a module with it closed such a game as it loaded, until nx2-flow 0.6.3 and nx2-layered
// 0.3.2); STANDIN_SAVES, it can serve the saves from the card. 0: not one this knows. crc: the file's CRC-32, to tell it by.
enum { STANDIN_KNOWN = 1, STANDIN_NATIVE = 2, STANDIN_SAVES = 4 };
static int standin_look(const u8 *m, size_t size, u32 *crc) {
    u32 c = 0xFFFFFFFFu;
    for (size_t k = 0; k < size; k++) {
        c ^= m[k];
        for (int b = 0; b < 8; b++) c = c >> 1 ^ ((c & 1) ? 0xEDB88320u : 0);
    }
    *crc = ~c;
    if (size < 0x100 || memcmp(m, "NSO0", 4)) return 0;
    int is = 0;
    for (size_t k = 0; k + 16 + 8 + 192 * 8 <= size && !(is & STANDIN_KNOWN); k++)
        if (!memcmp(m + k, "NX2STANDIN-SAC1", 16)) is |= STANDIN_KNOWN;
    for (size_t k = 0; k + 16 + 0x200 + 8 <= size && !(is & STANDIN_SAVES); k++)
        if (!memcmp(m + k, "NX2STANDIN-SAV1", 16)) is |= STANDIN_SAVES;
    if (!(is & STANDIN_KNOWN)) return 0;
    u32 flags, text, word;
    memcpy(&flags, m + 0xC, 4), memcpy(&text, m + 0x10, 4);
    if (!(flags & 1) && text >= 0x100 && text <= size - 4) {
        memcpy(&word, m + text, 4);
        if (word == 0x14000002u) is |= STANDIN_NATIVE;
    }
    return is;
}
// The same for the module on the card; -1 when there is none.
static int standin_file(const char *nso) {
    static u8 m[0x10000];
    u32 crc;
    FILE *f = fopen(nso, "rb");
    if (!f) return -1;
    const size_t size = fread(m, 1, sizeof m, f);
    fclose(f);
    return size == sizeof m ? 0 : standin_look(m, size, &crc);
}

// The stand-in module (the kaiHEN fork's standin/; nso: its file on the card): when the console refuses the game a service
// the title doesn't allow, it gives the game a session that answers with nothing instead of the refusal that closes it. Put in
// the highest subsdk slot the game has a stub for (kaiHEN gives it the next free slot), that stub set aside as <slot>.stub.nx2,
// as Put back expects (stand_in_out, lfs_core.h). The title's services are written into it, so that a refusal the game's SDK
// gets past by asking for another form of the service is left alone.
// saves: the folder of the game's saves on the card (its slot, one folder per user in it), or NULL. Written into the module
// too, it serves the game's own saves from there, through kaiHEN, so that the title's saves needn't be swapped with the
// game's; a module that hasn't the place for it (an earlier one) leaves them to be swapped.
// title: the game's own id, told to the module with the folder: a save asked by another program's id isn't served from it.
// Returns 0 when the module wasn't put in, 1 when it was, 2 when it was and it serves the saves from the card.
static int standin_in(const char *at, const char *nso, const char *allowed, const char *saves, u64 title) {
    static u8 m[0x10000];
    FILE *f = fopen(nso, "rb");
    if (!f) {
        say("the service stand-in isn't on the card (%s): a service the title doesn't allow is refused as before\n", nso);
        return 0;
    }
    const size_t size = fread(m, 1, sizeof m, f);
    fclose(f);
    static const char magic[16] = "NX2STANDIN-SAC1";
    u8 *list = NULL;
    // (byte by byte: the plain NSO's segments follow one another unaligned)
    for (size_t k = 0; size >= 0x100 && k + 16 + 8 + 192 * 8 <= size && !list; k++)
        if (!memcmp(m + k, magic, 16)) list = m + k + 16;
    if (size < 0x100 || size == sizeof m || memcmp(m, "NSO0", 4) || !list) {
        say("the service stand-in on the card isn't one this knows (an older or compressed file): not put in\n");
        return 0;
    }
    u32 crc;  // (of the file as it is on the card, before anything is written into it)
    const int is = standin_look(m, size, &crc);
    say("the service stand-in on the card: %u bytes, crc32 %08x, %s%s\n", (unsigned)size, (unsigned)crc,
        is & STANDIN_NATIVE ? "one that loads in native games too" : "AN EARLIER ONE, which closes a native game as it starts",
        is & STANDIN_SAVES ? "" : "; it can't serve the saves from the card");
    // (the saves' folder, after its own mark: 0x200 bytes, the path as kaiHEN takes it, without "sdmc:")
    int serves = 0;
    static const char saves_magic[16] = "NX2STANDIN-SAV1";
    for (size_t k = 0; k + 16 + 0x200 + 8 <= size; k++) {
        if (memcmp(m + k, saves_magic, 16)) continue;
        memset(m + k + 16, 0, 0x200 + 8);
        if (saves && !strncmp(saves, "sdmc:", 5)) saves += 5;
        if (saves && saves[0] == '/' && strlen(saves) < 0x1C0) {
            memcpy(m + k + 16, saves, strlen(saves)), serves = 1;
            memcpy(m + k + 16 + 0x200, &title, 8);  // (after the folder's 0x200 bytes)
        }
        break;
    }
    u32 count = 0;
    memset(list + 8, 0, 192 * 8);
    for (const char *c = allowed ? allowed : ""; *c && count < 192;) {
        while (*c == ' ') c++;
        size_t n = strcspn(c, " ");
        if (n && n <= 8) memcpy(list + 8 + 8 * count++, c, n);
        c += n;
    }
    memcpy(list, &count, 4);
    char stub[300], aside[300], slot[300];
    int k = 9;
    for (; k >= 0; k--) {
        snprintf(stub, sizeof stub, "%s/exefs/subsdk%d.stub", at, k), snprintf(slot, sizeof slot, "%s/exefs/subsdk%d", at, k);
        if (exists(stub) && !exists(slot)) break;
    }
    if (k < 0) {
        say("the service stand-in: the game has every subsdk slot, none is free for it: not put in\n");
        return 0;
    }
    snprintf(aside, sizeof aside, "%s.nx2", stub);
    if (exists(aside) || rename(stub, aside)) {
        say("the service stand-in: %s couldn't be set aside: not put in\n", stub);
        return 0;
    }
    f = fopen(slot, "wb");
    const int ok = f && fwrite(m, 1, size, f) == size;
    if (f && fclose(f)) f = NULL;
    if (ok && f) {
        say("the service stand-in put in as subsdk%d, with the title's %u services: a service it doesn't allow is answered with "
            "nothing instead of closing the game\n", k, (unsigned)count);
        if (serves) say("saves: the game's own are served straight from the card (%s) by that module: the title's saves aren't touched\n", saves);
        return serves ? 2 : 1;
    }
    remove(slot);
    rename(aside, stub);
    say("the service stand-in couldn't be written: not put in\n");
    return 0;
}

// ---------------------------------------------------------------- what an earlier start moved, put back
static int swap_out(u64 donor_folder, const char *game, int slot, const char *root);  // (the saves: below)
// A game's saves on the card, one of nine slots (Donor options): slot 1 is /nx2/<game>/save-lfs, slot N save-lfs-N.
static void slot_dir_at(char *out, size_t size, const char *root, const char *game, int slot) {
    if (slot <= 1 || slot > 9) snprintf(out, size, "%s/%s/save-lfs", root, game);
    else snprintf(out, size, "%s/%s/save-lfs-%d", root, game, slot);
}
static void slot_dir(char *out, size_t size, const char *game, int slot) { slot_dir_at(out, size, ROOT, game, slot); }
// The launcher's additions taken out of a game's code in kaiHEN's folder, before the code goes back to the game's folder (home):
// the sdk with the name filter needing no service (the launcher moved it in from home/ngc-sdk.nso and set the game's own aside as
// sdk.nx2): it goes back to home, and the game's own back in place. The main.npdm.srs.<hex> mark (the system resource size, for
// the modified kaiHEN), which the launcher makes anew at each start, is removed. And from the first try at the filter (a module
// in a subsdk slot whose stub was set aside as <slot>.stub.nx2), the module removed and the stub given back. Nothing else.
static void stand_in_out(const char *exefs, const char *home) {
    char sdk[400], aside[400], kept[400];
    snprintf(sdk, sizeof sdk, "%s/sdk", exefs), snprintf(aside, sizeof aside, "%s/sdk.nx2", exefs);
    snprintf(kept, sizeof kept, "%s/ngc-sdk.nso", home);
    if (exists(aside)) {
        if (exists(sdk) && (exists(kept) ? remove(sdk) : rename(sdk, kept))) say("  %s not moved back to %s\n", sdk, kept);
        if (rename(aside, sdk)) say("  %s not put back as %s\n", aside, sdk);
    }
    DIR *d = opendir(exefs);
    if (!d) return;
    char names[10][64];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 10) {
        const size_t len = strlen(e->d_name);
        if ((len > 9 && !strcmp(e->d_name + len - 9, ".stub.nx2")) || !strncmp(e->d_name, "main.npdm.srs.", 14))
            snprintf(names[n++], sizeof names[0], "%s", e->d_name);
    }
    closedir(d);
    // (the main.npdm the launcher made for kaiHEN 20261201 (the title's own with the game's header fields), told by its mark
    // main.npdm.nx2: both removed. A main.npdm without the mark isn't the launcher's, and stays)
    char made[400], mark[400];
    snprintf(made, sizeof made, "%s/main.npdm", exefs), snprintf(mark, sizeof mark, "%s/main.npdm.nx2", exefs);
    if (exists(mark)) {  // (the mark stays while the made one does, so that a later Put back knows it again)
        if (exists(made) && remove(made)) say("  %s not removed\n", made);
        else remove(mark);
    }
    snprintf(mark, sizeof mark, "%s/main.npdm.game.nx2", exefs);  // (the game's own, set aside by npdm_made: given back)
    if (exists(mark) && !exists(made) && rename(mark, made)) say("  %s not put back as %s\n", mark, made);
    for (int k = 0; k < n; k++) {
        char from[400], to[400];
        snprintf(from, sizeof from, "%s/%s", exefs, names[k]);
        if (!strncmp(names[k], "main.npdm.srs.", 14)) {
            remove(from);
            continue;
        }
        const size_t len = strlen(names[k]);
        snprintf(to, sizeof to, "%s/%.*s", exefs, (int)(len - 9), names[k]);  // (the module: "subsdk9")
        if (exists(to) && remove(to)) {  // (its stub stays set aside while the module is there)
            say("  %s not removed\n", to);
            continue;
        }
        snprintf(to, sizeof to, "%s/%.*s", exefs, (int)(len - 4), names[k]);  // (its stub: "subsdk9.stub")
        if (rename(from, to)) say("  %s not put back as %s\n", from, to);
    }
}
static int put_back_at(const char *state, const char *root) {
    FILE *f = fopen(state, "r");
    if (!f) return 0;
    char game[64] = {0};
    unsigned long long folder = 0, donor = 0;
    int kept = 0, saves = 0, slot = 1;
    // (game, its folder in kaiHEN's, the donor's mods set aside, the donor, saves swapped, the save slot; the last three and the
    // last one were added later: a state without them is read as no saves, and slot 1)
    const int got = fscanf(f, "%63s %llx %d %llx %d %d", game, &folder, &kept, &donor, &saves, &slot);
    fclose(f);
    if (got != 3 && got != 5 && got != 6) {
        say("the state file %s can't be read: left as it is\n", state);
        return -1;
    }
    if (got == 3) donor = folder, saves = 0;  // (a state written before saves were swapped)
    char at[256], home[256], from[256], to[256];
    snprintf(at, sizeof at, CONTENTS "/%016llx", folder);
    snprintf(home, sizeof home, "%s/%s", root, game);
    int bad = 0;
    // (the mods' files, back in their mods first: with any of them still in the title's place, nothing else is moved, or the rest
    // of them would go into the game's folder with its own files)
    if (mods_out(home, at) < 0) {
        say("  the mods' files couldn't all be moved back to their mods: nothing more is put back now (the state stays)\n");
        return -1;
    }
    snprintf(from, sizeof from, "%s/exefs", at), snprintf(to, sizeof to, "%s/exefs", home);
    stand_in_out(from, home);  // (the launcher's additions to the game's code, out first)
    if (exists(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs.bin", at), snprintf(to, sizeof to, "%s/romfs.bin", home);
    if (exists(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs.whole", at), snprintf(to, sizeof to, "%s/romfs.whole", home);  // (its mark, when it has one)
    // (an empty mark: when the game's folder has one already, the one in kaiHEN's folder is only taken out. Moved over it, the
    // rename failed and the mark stayed in the title's place, to be set aside as that title's own mods at the next start)
    if (exists(from) && (exists(to) ? remove(from) : rename(from, to))) say("  %s not moved back to %s\n", from, to), bad = 1;
    // (romfs.replace, kaiHEN 20261201's name for the same mark: the launcher makes it anew at each start, so it is only taken out;
    // and nx2.ini, the nx2 fork's paths file, the same)
    snprintf(from, sizeof from, "%s/romfs.replace", at);
    if (exists(from) && remove(from)) say("  %s not removed\n", from), bad = 1;
    snprintf(from, sizeof from, "%s/nx2.ini", at);
    if (exists(from) && remove(from)) say("  %s not removed\n", from), bad = 1;
    snprintf(from, sizeof from, "%s/romfs.layer.bin", at), snprintf(to, sizeof to, "%s/romfs.layer.bin", home);  // (its layer)
    if (exists(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs", at), snprintf(to, sizeof to, "%s/romfs", home);  // (its loose files)
    if (is_dir(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    // (still listed there: in use. kaiHEN 20261130.1 and later holds the folder of the title the homebrew menu was opened over
    // while that title runs; nothing in it can be moved then)
    if (listed_in(at, "exefs") || listed_in(at, "romfs.bin")) {
        say("  the game's code or files are still in %s: in use while that title runs (the homebrew menu opened over it). Close "
            "it (HOME, X), open the homebrew menu over another title, and put it back from there\n", at);
        bad = 1;
    }
    if (!bad) {
        rmdir(at);
        if (kept) {
            snprintf(from, sizeof from, "%s.kept", at);
            // (gone: nothing of the donor's to give back, and nothing to wait for. Tried for ever, it kept a state that every start
            // tried to put back again; 2026-11-30)
            if (!exists(from)) say("  the donor's own mods, %s, aren't there: nothing of theirs to put back\n", from);
            else if (rename(from, at)) say("  the donor's own mods, %s, not put back as %s\n", from, at), bad = 1;
        }
    }
    say("%s's code and files %s from the place of %016llx\n", game, bad ? "NOT all moved back" : "moved back", folder);
    // (the game's saves, played in the donor's: copied to the card, and the donor's own put back. If that fails the state stays,
    // and the next start tries again: the donor's own saves are never left lost)
    // (only once the game is out of the title's place: while it is still there, its saves stay with it, swapped in, and the state
    // stays for the next try. Swapped out with the game still in place, the next try would take the title's own saves for the
    // game's)
    if (bad) say("  saves: left as they are (the game is still in the title's place)\n");
    else if (saves && swap_out(donor, game, slot, root) < 0) bad = 1;
    if (!bad) remove(state);
    return bad ? -1 : 0;
}
// what an earlier start moved, put back: its state, and one left in the old place by an earlier version
static int put_back(void) {
    const int a = put_back_at(STATE, ROOT);
    const int b = put_back_at(OLD_STATE, OLD_ROOT);
    return a < 0 || b < 0 ? -1 : 0;
}
static int state_left(void) { return exists(STATE) || exists(OLD_STATE); }
// nx2-flow (another program) starts games the same way and keeps its own state: while it has a game in a title's place, that
// title's saves are the game's, swapped in by nx2-flow. Nothing here moves or copies anything then (a copy of them would be taken
// as the title's own); nx2-flow puts its state back when it starts.
#define FLOW_STATE "sdmc:/nx2-flow/.layered"
static int flow_busy(void) { return exists(FLOW_STATE); }

static NsApplicationControlData *ctl;
static const size_t ctl_size = 0x4000 + (4u << 20);  // (a Switch 2 title's is larger than a Switch's: runtime/control.c)
static int control_of(u64 id, NsApplicationControlSource src) {
    if (!ctl && !(ctl = malloc(ctl_size))) return 0;
    u64 size = 0;
    u32 unknown = 0;
    Result rc = nsGetApplicationControlData2(src, id, ctl, ctl_size, 0, 1, &size, &unknown);  // (the Switch 2 Edition's first)
    if (R_FAILED(rc) || size < sizeof ctl->nacp) size = 0, rc = nsGetApplicationControlData2(src, id, ctl, ctl_size, 0, 0, &size, &unknown);
    if (R_FAILED(rc) || size < sizeof ctl->nacp) size = 0, rc = nsGetApplicationControlData(src, id, ctl, ctl_size, &size);
    return R_SUCCEEDED(rc) && size >= sizeof ctl->nacp;
}

// Raw DEFLATE (RFC 1951), only to read a game's name: a newer game keeps its names in its control data compressed so
// (TitlesDataFormat 1). After Mark Adler's puff.
typedef struct {
    const u8 *in;
    size_t inlen, inpos;
    u32 bitbuf, bitcnt;
    u8 *out;
    size_t outlen, outpos;
    int err;
} Inf;
typedef struct {
    short count[16], symbol[288];
} Huff;
static int inf_bits(Inf *s, u32 need) {
    u32 val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->inpos >= s->inlen) return s->err = 1, 0;
        val |= (u32)s->in[s->inpos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = val >> need, s->bitcnt -= need;
    return (int)(val & ((1u << need) - 1));
}
static int inf_construct(Huff *h, const short *length, int n) {
    short offs[16];
    for (int len = 0; len < 16; len++) h->count[len] = 0;
    for (int sym = 0; sym < n; sym++) h->count[length[sym]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len < 16; len++) {
        left <<= 1, left -= h->count[len];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->count[len];
    for (int sym = 0; sym < n; sym++)
        if (length[sym]) h->symbol[offs[length[sym]]++] = (short)sym;
    return left;
}
static int inf_decode(Inf *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= inf_bits(s, 1);
        const int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count, first += count, first <<= 1, code <<= 1;
    }
    return s->err = 1, -1;
}
static int inf_codes(Inf *s, const Huff *lencode, const Huff *distcode) {
    static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                    6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int sym = inf_decode(s, lencode);
        if (s->err || sym < 0) return -1;
        if (sym < 256) {
            if (s->outpos >= s->outlen) return -1;
            s->out[s->outpos++] = (u8)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            const int len = lbase[sym] + inf_bits(s, lext[sym]);
            const int dsym = inf_decode(s, distcode);
            if (s->err || dsym < 0 || dsym >= 30) return -1;
            const size_t dist = (size_t)(dbase[dsym] + inf_bits(s, dext[dsym]));
            if (s->err || dist > s->outpos || s->outpos + (size_t)len > s->outlen) return -1;
            for (int k = 0; k < len; k++, s->outpos++) s->out[s->outpos] = s->out[s->outpos - dist];
        }
    }
}
static int inflate_raw(const u8 *in, size_t inlen, u8 *out, size_t outlen) {
    Inf s = {in, inlen, 0, 0, 0, out, outlen, 0, 0};
    static Huff lencode, distcode;
    static short lengths[320];
    int last;
    do {
        last = inf_bits(&s, 1);
        const int type = inf_bits(&s, 2);
        if (s.err) return -1;
        if (type == 0) {  // stored
            s.bitbuf = 0, s.bitcnt = 0;
            if (s.inpos + 4 > s.inlen) return -1;
            const u32 len = s.in[s.inpos] | (u32)s.in[s.inpos + 1] << 8;
            s.inpos += 4;
            if (s.inpos + len > s.inlen || s.outpos + len > s.outlen) return -1;
            memcpy(s.out + s.outpos, s.in + s.inpos, len);
            s.inpos += len, s.outpos += len;
        } else if (type == 1) {  // fixed codes
            int k = 0;
            for (; k < 144; k++) lengths[k] = 8;
            for (; k < 256; k++) lengths[k] = 9;
            for (; k < 280; k++) lengths[k] = 7;
            for (; k < 288; k++) lengths[k] = 8;
            inf_construct(&lencode, lengths, 288);
            for (k = 0; k < 30; k++) lengths[k] = 5;
            inf_construct(&distcode, lengths, 30);
            if (inf_codes(&s, &lencode, &distcode)) return -1;
        } else if (type == 2) {  // dynamic codes
            static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = inf_bits(&s, 5) + 257, ndist = inf_bits(&s, 5) + 1, ncode = inf_bits(&s, 4) + 4;
            if (s.err || nlen > 286 || ndist > 30) return -1;
            int k = 0;
            for (; k < ncode; k++) lengths[order[k]] = (short)inf_bits(&s, 3);
            for (; k < 19; k++) lengths[order[k]] = 0;
            if (inf_construct(&lencode, lengths, 19) != 0) return -1;
            for (k = 0; k < nlen + ndist;) {
                int sym = inf_decode(&s, &lencode);
                if (s.err || sym < 0) return -1;
                if (sym < 16) {
                    lengths[k++] = (short)sym;
                } else {
                    int len = 0;
                    if (sym == 16) {
                        if (!k) return -1;
                        len = lengths[k - 1], sym = 3 + inf_bits(&s, 2);
                    } else if (sym == 17) {
                        sym = 3 + inf_bits(&s, 3);
                    } else {
                        sym = 11 + inf_bits(&s, 7);
                    }
                    if (k + sym > nlen + ndist) return -1;
                    while (sym--) lengths[k++] = (short)len;
                }
            }
            if (lengths[256] == 0) return -1;
            if (inf_construct(&lencode, lengths, nlen) < 0 || inf_construct(&distcode, lengths + nlen, ndist) < 0) return -1;
            if (inf_codes(&s, &lencode, &distcode)) return -1;
        } else {
            return -1;
        }
    } while (!last);
    return (int)s.outpos;
}

// a title's name as the console keeps it (its cached control data), or empty
static void name_of(u64 id, char *out, size_t size) {
    out[0] = 0;
    if (!control_of(id, NsApplicationControlSource_CacheOnly) && !control_of(id, NsApplicationControlSource_Storage)) return;
    static NacpLanguageEntry names[32];
    const NacpLanguageEntry *list = ctl->nacp.lang_data.lang;
    int count = 16;
    if (ctl->nacp.titles_data_format == 1) {
        const u32 packed = ctl->nacp.lang_data.compressed_data.buffer_size;
        if (packed > sizeof ctl->nacp.lang_data.compressed_data.buffer) return;
        const int got = inflate_raw(ctl->nacp.lang_data.compressed_data.buffer, packed, (u8 *)names, sizeof names);
        if (got < (int)sizeof(NacpLanguageEntry)) return;
        list = names, count = got / (int)sizeof(NacpLanguageEntry);
    }
    for (int k = 0; k < count; k++)
        if (list[k].name[0]) {
            snprintf(out, size, "%.*s", (int)sizeof list[k].name, list[k].name);
            return;
        }
}

// ---------------------------------------------------------------- the donor's saves, copied read-only
static u8 buf[1 << 20];
static int copy_errors;  // (counted by the copies below: a copy with any is not trusted)
static void copy_dir(FsFileSystem *fs, const char *from, const char *to, int depth) {
    if (depth > 16) return;
    mkdir(to, 0777);
    FsDir d;
    if (R_FAILED(fsFsOpenDirectory(fs, from, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d))) {
        copy_errors++;
        return;
    }
    static FsDirectoryEntry list[128];
    s64 total = 0, n = 0;
    FsDirectoryEntry e[32];
    while (R_SUCCEEDED(fsDirRead(&d, &n, 32, e)) && n > 0)
        for (s64 k = 0; k < n; k++)
            if (total < 128) list[total++] = e[k];
            else copy_errors++;  // (more than this copies: not trusted)
    fsDirClose(&d);
    FsDirectoryEntry mine[128];
    memcpy(mine, list, sizeof(FsDirectoryEntry) * total);
    for (s64 k = 0; k < total; k++) {
        char src[FS_MAX_PATH], dst[FS_MAX_PATH];
        snprintf(src, sizeof src, "%s%s%s", from, from[strlen(from) - 1] == '/' ? "" : "/", mine[k].name);
        snprintf(dst, sizeof dst, "%s/%s", to, mine[k].name);
        if (mine[k].type == FsDirEntryType_Dir) {
            copy_dir(fs, src, dst, depth + 1);
            continue;
        }
        if (lfs_copied) lfs_copied(src);
        FsFile f;
        if (R_FAILED(fsFsOpenFile(fs, src, FsOpenMode_Read, &f))) {
            copy_errors++;
            continue;
        }
        FILE *out = fopen(dst, "wb");
        s64 size = 0, at = 0;
        fsFileGetSize(&f, &size);
        while (out && at < size) {
            u64 got = 0;
            const u64 take = (u64)(size - at) < sizeof buf ? (u64)(size - at) : sizeof buf;
            if (R_FAILED(fsFileRead(&f, at, buf, take, FsReadOption_None, &got)) || !got) break;
            if (fwrite(buf, 1, got, out) != got) break;
            at += (s64)got;
        }
        if (!out || at != size) copy_errors++;
        if (out) fclose(out);
        fsFileClose(&f);
    }
}

// ---------------------------------------------------------------- the game's saves, kept on the card (EXPERIMENTAL)
// LayeredFS serves a game's code and files, not its saves: the console knows the game as the donor, and the game saves into the
// donor's saves. So, around each run in a donor's place (never when the game runs in its own: its saves are its own):
//   before: the donor's saves, user by user, copied to the card (.donor-saves/<donor>/current/), and only if every copy is whole,
//           each one emptied and given the game's saves from /nx2/<game>/save-lfs/<user>/ (empty: the game starts anew);
//   after (the next start of any of these programs, put_back): each donor save copied to the game's folder on the card (to a new
//           folder, which then takes the old one's place), and the donor's own put back from .donor-saves/<donor>/current/.
// A user with no save of the donor's yet gets one when the game makes it; it is copied out the same way. Files are committed one
// by one (a save's journal holds only so much). <folder>/nosaveswap in the game's folder turns this off.
static void rm_tree(const char *path) {
    struct stat st;
    if (stat(path, &st)) return;
    if (!S_ISDIR(st.st_mode)) {
        remove(path);
        return;
    }
    for (int guard = 0; guard < 4096; guard++) {  // (one entry at a time: a folder isn't changed while it is being read)
        DIR *d = opendir(path);
        if (!d) break;
        char next[FS_MAX_PATH] = {0};
        struct dirent *e;
        while ((e = readdir(d)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
                snprintf(next, sizeof next, "%s/%s", path, e->d_name);
                break;
            }
        closedir(d);
        if (!next[0]) break;
        rm_tree(next);
    }
    rmdir(path);
}
static void copy_in(FsFileSystem *fs, const char *from, const char *to, int depth) {
    if (depth > 16) return;
    DIR *d = opendir(from);
    if (!d) {
        copy_errors++;
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char src[FS_MAX_PATH], dst[FS_MAX_PATH];
        snprintf(src, sizeof src, "%s/%s", from, e->d_name);
        snprintf(dst, sizeof dst, "%s%s%s", to, to[strlen(to) - 1] == '/' ? "" : "/", e->d_name);
        struct stat st;
        if (stat(src, &st)) {
            copy_errors++;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            fsFsCreateDirectory(fs, dst);
            copy_in(fs, src, dst, depth + 1);
            continue;
        }
        if (lfs_copied) lfs_copied(src);
        FILE *in = fopen(src, "rb");
        FsFile f;
        if (!in || (fsFsDeleteFile(fs, dst), R_FAILED(fsFsCreateFile(fs, dst, st.st_size, 0))) ||
            R_FAILED(fsFsOpenFile(fs, dst, FsOpenMode_Write, &f))) {
            copy_errors++;
            if (in) fclose(in);
            continue;
        }
        s64 at = 0;
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
            if (R_FAILED(fsFileWrite(&f, at, buf, n, FsWriteOption_None))) {
                copy_errors++;
                break;
            }
            at += (s64)n;
        }
        if (at != st.st_size) copy_errors++;
        fsFileClose(&f);
        fclose(in);
        if (R_FAILED(fsFsCommit(fs))) copy_errors++;
    }
    closedir(d);
}
// the donor's account saves (one per user), or how many there are
static int donor_saves(u64 donor_folder, FsSaveDataInfo *out, int max) {
    FsSaveDataInfoReader reader;
    if (R_FAILED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User))) return -1;
    FsSaveDataInfo info[32];
    int found = 0;
    for (;;) {
        s64 n = 0;
        if (R_FAILED(fsSaveDataInfoReaderRead(&reader, info, 32, &n)) || n <= 0) break;
        for (s64 k = 0; k < n; k++)
            if (folder_of(info[k].application_id) == folder_of(donor_folder) && info[k].save_data_type == FsSaveDataType_Account && found < max)
                out[found++] = info[k];
    }
    fsSaveDataInfoReaderClose(&reader);
    return found;
}
static Result open_save(const FsSaveDataInfo *i, int writable, FsFileSystem *fs) {
    FsSaveDataAttribute attr = {0};
    attr.application_id = i->application_id, attr.uid = i->uid, attr.save_data_type = FsSaveDataType_Account;
    attr.save_data_rank = FsSaveDataRank_Primary, attr.save_data_index = i->save_data_index;
    return writable ? fsOpenSaveDataFileSystem(fs, FsSaveDataSpaceId_User, &attr) : fsOpenReadOnlySaveDataFileSystem(fs, FsSaveDataSpaceId_User, &attr);
}
static void user_dir(char *out, size_t size, const char *base, const FsSaveDataInfo *i) {
    snprintf(out, size, "%s/%016llx%016llx", base, (unsigned long long)i->uid.uid[1], (unsigned long long)i->uid.uid[0]);
}

// after the run (from put_back): the game's saves to the card, the donor's own back
static int swap_out_dir(u64 donor_folder, const char *home, const char *root);
static int swap_out(u64 donor_folder, const char *game, int slot, const char *root) {
    char home[256];
    slot_dir_at(home, sizeof home, root, game, slot);
    return swap_out_dir(donor_folder, home, root);
}
// (nx2-flow: the same, with the slot's folder given whole. root holds .donor-saves/)
static int swap_out_dir(u64 donor_folder, const char *home, const char *root) {
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor_folder, users, 16);
    if (n < 0) {
        say("saves: the system's list of saves can't be read: the swap stays, to be undone on the next start\n");
        return -1;
    }
    char cur[256];
    snprintf(cur, sizeof cur, "%s/.donor-saves/%016llx/current", root, (unsigned long long)folder_of(donor_folder));
    mkdir(home, 0777);
    int bad = 0;
    for (int k = 0; k < n; k++) {
        char to[256], fresh[272], was[256];
        user_dir(to, sizeof to, home, &users[k]);
        snprintf(fresh, sizeof fresh, "%s.new", to);
        user_dir(was, sizeof was, cur, &users[k]);
        FsFileSystem fs;
        rm_tree(fresh);
        copy_errors = 0;
        if (R_FAILED(open_save(&users[k], 0, &fs))) copy_errors++;
        else copy_dir(&fs, "/", fresh, 0), fsFsClose(&fs);
        if (copy_errors) {
            say("saves: the game's save of a user couldn't be copied out whole: kept in the donor's for now\n");
            rm_tree(fresh);
            bad = 1;
            continue;
        }
        // (the save the card had before is kept one more time, <user>.prev: a run that went wrong doesn't take the last good one)
        char prev[280];
        snprintf(prev, sizeof prev, "%s.prev", to);
        rm_tree(prev);
        if (exists(to) && rename(to, prev)) {
            say("saves: %s couldn't be set aside as %s\n", to, prev);
            rm_tree(fresh);
            bad = 1;
            continue;
        }
        if (rename(fresh, to)) {
            say("saves: %s couldn't take the place of %s\n", fresh, to);
            if (exists(prev)) rename(prev, to);
            bad = 1;
            continue;
        }
        // the donor's own back (empty if the user had none before: the game made it)
        if (R_FAILED(open_save(&users[k], 1, &fs))) {
            say("saves: the donor's save of a user can't be opened to write: its own isn't put back yet\n");
            bad = 1;
            continue;
        }
        copy_errors = 0;
        fsFsCleanDirectoryRecursively(&fs, "/");
        if (exists(was)) copy_in(&fs, was, "/", 0);
        fsFsCommit(&fs);
        fsFsClose(&fs);
        if (copy_errors) say("saves: the donor's own save of a user went back with %d errors (its copy is in %s)\n", copy_errors, was), bad = 1;
    }
    say("saves: %s for %d user(s): the game's copied to %s, the donor's own put back\n", bad ? "NOT all done" : "done", n, home);
    return bad ? -1 : 0;
}
