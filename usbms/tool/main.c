/* SPDX-License-Identifier: GPL-2.0-only
 * (nx2 fork, experimental) nx2-usb.nro: starts a game whose RomFS image is on
 * a USB drive, in place of a title installed on the console, through the nx2
 * fork's HEN (usb: images in nx2.ini).
 *
 * 1. Choose the title to run it in place of: every title the console lists,
 *    unfiltered.
 * 2. Choose the game: a romfs.bin (one file, or a folder of parts 00, 01, ...)
 *    on the drive. Its code (exefs/) is taken from
 *    sdmc:/switch/nx2-usb/games/<the image's folder name>/exefs, or copied
 *    there from an exefs/ folder beside the image on the drive.
 * 3. The game is set up as nx2-flow sets one up (its lfs/ code, the same
 *    donor work: main.npdm, stand-in, saves), with nx2.ini naming the image
 *    as usb:/<path>, and the title is started.
 * Opening nx2-flow (or X here) puts everything back, as after any start.
 * Nothing is ever written to the drive.
 *
 * Y measures how fast the drive reads; with the experimental start (hold ZR
 * while it starts) larger USB reads are tried, stopping at the first that
 * fails; the fastest that worked goes into nx2.ini.
 */
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#include "../usbms.h"
#include "lfs/lfs_run.h"

#define HOME_ROOT "sdmc:/switch/nx2-usb/games"
#define LOG_PATH "sdmc:/switch/nx2-usb/log.txt"
#define MAX_TITLES 512
#define MAX_IMAGES 64
#define ROWS 18

typedef struct {
    char path[300];     /* on the drive, from its root */
    char name[64];      /* the folder it is in: the game's name here */
    u64 size;
    bool parts;         /* a folder of parts 00, 01, ... */
} Image;

static u64 g_ids[MAX_TITLES];
static char g_names[MAX_TITLES][80];
static int g_title_count, g_title_pick;
static Image g_images[MAX_IMAGES];
static int g_image_count, g_image_pick;
static int g_stage;   /* 0 choosing the title, 1 choosing the game */
static bool g_drive_ok, g_experimental;
static u32 g_best_urb = 0x1000, g_best_urbs = 4;
static char g_message[1200];
static FILE* g_log;
/* the answers already given for this title and game (lfs_launch's 2, 3, 4) */
static bool g_warned, g_bits_ok, g_svc_ok;

static void logLine(const char* line) {
    if (g_log) fprintf(g_log, "%s\n", line), fflush(g_log);
}

static void lfsSaid(const char* line) {
    if (g_log) fputs(line, g_log), fflush(g_log);
}

static void note(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(g_message, sizeof(g_message), format, args);
    va_end(args);
    logLine(g_message);
}

static Result openService(Service* out) { return smGetService(out, "usb:hs"); }

static bool drive_start(void) {
    /* The bound buffer is the largest form this run may use: 4 x 4 KiB is
     * the form known to work; the experimental start binds 4 x 64 KiB. */
    g_drive_ok = !usbms_open(openService, logLine, 3000) &&
                 !usbms_attach(g_experimental ? 0x10000 : 0x1000, 4) &&
                 !usbms_set_transfer(g_best_urb, g_best_urbs) && !usbms_mount();
    return g_drive_ok;
}

/* ---- the images on the drive: romfs.bin at the root and up to three
 * folders down ---- */

typedef struct { char base[300]; int depth; } Walk;

static char g_subdirs[64][300];
static int g_subdir_count;

static void found(const char* name, int is_dir, u64 size, void* context) {
    Walk* w = context;
    char path[300];
    snprintf(path, sizeof(path), "%s/%s", w->base, name);
    if (!strcmp(name, "romfs.bin") && g_image_count < MAX_IMAGES) {
        /* parts measured after the listing: usbms_list holds the drive's lock */
        Image* i = &g_images[g_image_count++];
        snprintf(i->path, sizeof(i->path), "%s", path);
        i->parts = is_dir;
        i->size = is_dir ? 0 : size;
    } else if (is_dir) {
        if (w->depth < 3 && g_subdir_count < 64 && name[0] != '.' &&
            strcmp(name, "System Volume Information"))
            snprintf(g_subdirs[g_subdir_count++], sizeof(g_subdirs[0]), "%s", path);
    }
}

static void image_name(Image* i) {
    /* /games/<name>/romfs.bin -> <name>; at the root: "drive" */
    char dir[300];
    snprintf(dir, sizeof(dir), "%s", i->path);
    char* slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    slash = strrchr(dir, '/');
    snprintf(i->name, sizeof(i->name), "%s", slash && slash[1] ? slash + 1 : "drive");
    for (char* c = i->name; *c; c++)
        if (strchr(";#=\\:*?\"<>|", *c)) *c = '_';
}

static void scan_images(void) {
    g_image_count = 0;
    char (*level)[300] = malloc(64 * 300);
    if (!level) return;
    int level_count = 1;
    level[0][0] = 0;
    for (int depth = 0; depth <= 3 && level_count; depth++) {   /* breadth first */
        g_subdir_count = 0;
        for (int k = 0; k < level_count; k++) {
            Walk w;
            snprintf(w.base, sizeof(w.base), "%s", level[k]);
            w.depth = depth;
            usbms_list(level[k][0] ? level[k] : "/", found, &w);
        }
        level_count = g_subdir_count;
        for (int k = 0; k < level_count; k++) memcpy(level[k], g_subdirs[k], sizeof(level[0]));
    }
    free(level);
    int kept = 0;
    for (int k = 0; k < g_image_count; k++) {
        Image* i = &g_images[k];
        if (i->parts) {   /* their size, or dropped when they have no 00 */
            UsbmsImage* image = usbms_image_open(i->path, &i->size);
            usbms_image_close(image);
            if (!image) continue;
        }
        image_name(i);
        g_images[kept++] = *i;
    }
    g_image_count = kept;
    if (g_image_pick >= g_image_count) g_image_pick = 0;
}

static bool romfs_header_fits(const u8* h, u64 size) {
    u64 header = 0;
    memcpy(&header, h, 8);
    if (header != 0x50) return false;
    for (int k = 0; k < 4; k++) {   /* the four tables */
        u64 at, len;
        memcpy(&at, h + 8 + 16 * k, 8);
        memcpy(&len, h + 16 + 16 * k, 8);
        if (at > size || len > size - at) return false;
    }
    u64 data;
    memcpy(&data, h + 0x48, 8);
    return data <= size;
}

/* ---- the game's code: on the SD card, or copied there from the drive ---- */

static bool exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static char g_files[32][64];
static u64 g_file_sizes[32];
static int g_file_count;

static void exefs_found(const char* name, int is_dir, u64 size, void* context) {
    (void)context;
    if (is_dir || g_file_count >= 32 || strlen(name) >= sizeof(g_files[0])) return;
    snprintf(g_files[g_file_count], sizeof(g_files[0]), "%s", name);
    g_file_sizes[g_file_count++] = size;
}

/* 0: the code is in <home>/exefs; -1: not (g_message says why) */
static int code_ready(const Image* i, const char* home, PrintConsole* con) {
    char path[400];
    snprintf(path, sizeof(path), "%s/exefs/main", home);
    if (exists(path)) return 0;
    char dir[300];
    snprintf(dir, sizeof(dir), "%s", i->path);
    char* slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    char ex[320];
    snprintf(ex, sizeof(ex), "%s/exefs", dir[0] ? dir : "");
    g_file_count = 0;
    if (usbms_list(ex, exefs_found, NULL) || !g_file_count) {
        note("The game's code isn't here: put its exefs/ in %s/ (main, main.npdm, rtld, sdk, subsdk...) or beside its romfs.bin on the drive.",
             home);
        return -1;
    }
    mkdir("sdmc:/switch/nx2-usb", 0777);
    mkdir(HOME_ROOT, 0777);
    mkdir(home, 0777);
    char to_dir[400];
    snprintf(to_dir, sizeof(to_dir), "%s/exefs.part", home);
    mkdir(to_dir, 0777);
    u8* buf = malloc(0x40000);
    if (!buf) return -1;
    for (int k = 0; k < g_file_count; k++) {
        printf("\x1b[44;1HCopying the game's code from the drive: %s            ", g_files[k]);
        consoleUpdate(con);
        char from[400], to[500];
        snprintf(from, sizeof(from), "%s/%s", ex, g_files[k]);
        snprintf(to, sizeof(to), "%s/%s", to_dir, g_files[k]);
        u64 size = 0;
        UsbmsFile* f = usbms_file_open(from, &size);
        FILE* out = f ? fopen(to, "wb") : NULL;
        bool ok = f && out;
        for (u64 at = 0; ok && at < size;) {
            const size_t n = size - at < 0x40000 ? (size_t)(size - at) : 0x40000;
            ok = !usbms_file_read(f, at, buf, n) && fwrite(buf, 1, n, out) == n;
            at += n;
        }
        if (out && fclose(out)) ok = false;
        usbms_file_close(f);
        if (!ok) {
            free(buf);
            note("The game's code couldn't be copied from the drive (%s: %s).", from, usbms_error());
            return -1;
        }
    }
    free(buf);
    snprintf(path, sizeof(path), "%s/exefs", home);
    if (rename(to_dir, path)) {
        note("The game's code was copied, but %s couldn't be renamed to exefs.", to_dir);
        return -1;
    }
    logLine("the game's code copied from the drive");
    return 0;
}

/* what the game's main.npdm says: its id, 64-bit or not, address space */
static int read_npdm(const char* home, u64* title, int* is64, int* aspace) {
    char path[400];
    snprintf(path, sizeof(path), "%s/exefs/main.npdm", home);
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    static u8 d[0x10000];
    const size_t n = fread(d, 1, sizeof(d), f);
    fclose(f);
    if (n < 0x80 || memcmp(d, "META", 4)) return -1;
    const u8 flags = d[0x0c];
    u32 aci = 0;
    memcpy(&aci, d + 0x70, 4);
    if (aci + 0x18 > n || memcmp(d + aci, "ACI0", 4)) return -1;
    memcpy(title, d + aci + 0x10, 8);
    *is64 = flags & 1;
    *aspace = (flags >> 1) & 7;
    return 0;
}

/* ---- starting it ---- */

static void put_back(void) {
    char msg[600];
    if (!lfs_in_place()) {
        note("Nothing of an earlier start is in place.");
        return;
    }
    note(lfs_put_back(msg, sizeof(msg)) ? "Not all could be put back: %s" : "An earlier start was put back.%s", msg);
}

static void start_selected(PrintConsole* con) {
    if (!g_drive_ok || !g_image_count || !g_title_count) {
        note("A drive with a romfs.bin, and a title on the console, are both needed.");
        return;
    }
    const Image* i = &g_images[g_image_pick];
    const u64 donor = g_ids[g_title_pick];
    u64 size = 0;
    UsbmsImage* f = usbms_image_open(i->path, &size);
    u8 header[0x50];
    const bool ok = f && size >= sizeof(header) && !usbms_image_read(f, 0, header, sizeof(header)) &&
                    romfs_header_fits(header, size);
    usbms_image_close(f);
    if (!ok) {
        note("%s is not a whole RomFS image (its header doesn't fit its size).", i->path);
        return;
    }
    static char home[300], saves[340], usb[320];
    snprintf(home, sizeof(home), HOME_ROOT "/%s", i->name);
    if (code_ready(i, home, con)) return;
    u64 title = 0;
    int is64 = 1, aspace = -1;
    if (read_npdm(home, &title, &is64, &aspace)) {
        note("%s/exefs/main.npdm can't be read: the game's code is incomplete.", home);
        return;
    }
    snprintf(saves, sizeof(saves), "%s/saves/default", home);
    snprintf(usb, sizeof(usb), "usb:%s", i->path);

    LfsGame g;
    memset(&g, 0, sizeof(g));
    g.home = home;
    g.data = home;
    g.saves = saves;
    g.name = i->name;
    g.title = title;
    g.kind = !is64 ? 4 : (title >> 56) == 0x04 ? 2 : 1;
    g.aspace = is64 ? -1 : aspace;
    g.mode = 3;
    g.chosen = donor;
    g.self = 1;
    g.whole = 1;
    g.standin = g.kind == 1 && exists("sdmc:/nx2-flow/standin.nso");
    g.sdsaves = g.standin;
    g.warned = g_warned, g.bits_ok = g_bits_ok, g.svc_ok = g_svc_ok;
    lfs_usb_image = usb;
    lfs_usb_urb = g_best_urb, lfs_usb_urbs = g_best_urbs;
    lfs_unfiltered = 1;
    logLine("---- start");
    printf("\x1b[44;1HSetting it up...                                                    ");
    consoleUpdate(con);
    /* HEN opens the drive for the game: this program lets go of it first */
    usbms_close();
    g_drive_ok = false;
    char msg[1000];
    const int r = lfs_launch(&g, msg, sizeof(msg));
    if (r == 0) {
        if (g_log) fclose(g_log), g_log = NULL;
        consoleExit(con);
        svcExitProcess();   /* (as nx2-flow: the system is starting the title) */
    }
    drive_start();
    if (g_drive_ok) scan_images();
    if (r == 2) g_warned = true;
    if (r == 3) g_bits_ok = true;
    if (r == 4) g_svc_ok = true;
    note("%s%s", msg, r >= 2 && r <= 4 ? "\n\nPress A again to start it all the same." : "");
}

/* ---- speed ---- */

static double measure(u64 bytes) {
    const u32 bs = usbms_info()->block_size;
    const u32 chunk = 0x40000;
    u8* buf = aligned_alloc(0x1000, chunk);
    if (!buf) return -1;
    const u32 blocks = usbms_info()->block_count;
    u32 lba = usbms_info()->partition_lba + 2048;
    const u64 start = armGetSystemTick();
    u64 done = 0;
    while (done < bytes) {
        const u32 n = chunk / bs;
        if (lba + n > blocks) lba = usbms_info()->partition_lba;
        if (usbms_read_blocks(lba, n, buf)) {
            free(buf);
            return -1;
        }
        lba += n, done += chunk;
    }
    const u64 ns = armTicksToNs(armGetSystemTick() - start);
    free(buf);
    return ns ? (double)done / (1024.0 * 1024.0) / ((double)ns / 1e9) : 0;
}

static void speed_test(PrintConsole* con) {
    if (!g_drive_ok) return;
    static const u32 forms[][2] = {{0x1000, 4}, {0x2000, 4}, {0x4000, 4}, {0x8000, 4}, {0x10000, 4}};
    char text[512];
    int len = snprintf(text, sizeof(text), "Speed (64 MiB read straight from the drive):");
    double best = 0;
    const int count = g_experimental ? 5 : 1;
    for (int k = 0; k < count; k++) {
        if (usbms_set_transfer(forms[k][0], forms[k][1])) break;
        printf("\x1b[44;1HMeasuring reads of %u x %u KiB...            ", forms[k][1], forms[k][0] >> 10);
        consoleUpdate(con);
        const double mbs = measure(64ull << 20);
        if (mbs < 0) {
            len += snprintf(text + len, sizeof(text) - len, " %ux%uK failed (%s), stopped.", forms[k][1],
                            forms[k][0] >> 10, usbms_error());
            break;
        }
        len += snprintf(text + len, sizeof(text) - len, " %ux%uK %.1f MB/s;", forms[k][1], forms[k][0] >> 10, mbs);
        if (mbs > best) best = mbs, g_best_urb = forms[k][0], g_best_urbs = forms[k][1];
    }
    usbms_set_transfer(g_best_urb, g_best_urbs);
    snprintf(text + len, sizeof(text) - len, " Using %ux%uK.", g_best_urbs, g_best_urb >> 10);
    note("%s", text);
}

/* ---- screen ---- */

static void draw(PrintConsole* con) {
    consoleClear();
    printf("nx2-usb (experimental): a game's RomFS from a USB drive\n");
    if (g_drive_ok) {
        const UsbmsInfo* i = usbms_info();
        printf("Drive: %.8s %.16s  %04x:%04x  %llu MB  %s  reads %ux%uK%s\n", i->vendor, i->product, i->vid, i->pid,
               (unsigned long long)((u64)i->block_count * i->block_size >> 20),
               i->fs_type == 4 ? "exFAT" : i->fs_type == 3 ? "FAT32" : "FAT", g_best_urbs, g_best_urb >> 10,
               g_experimental ? "  [experimental reads]" : "");
    } else {
        printf("Drive: none (%s)\n", usbms_error());
    }
    if (g_stage == 0) {
        printf("\n1. The title to run the game in place of (%d on the console, unfiltered):\n", g_title_count);
        if (g_title_count < 0) printf("   the console's list of games can't be read\n");
        const int first = g_title_pick < ROWS / 2 ? 0 : g_title_pick - ROWS / 2;
        for (int k = first; k < g_title_count && k < first + ROWS; k++)
            printf(" %s %016llx  %.56s\n", k == g_title_pick ? ">" : " ", (unsigned long long)g_ids[k], g_names[k]);
        printf("\nUp/Down choose (L/R a page)   A next   X put back an earlier start   Y speed test   + exit\n");
    } else {
        printf("\nTitle: %016llx  %s\n", (unsigned long long)g_ids[g_title_pick], g_names[g_title_pick]);
        printf("\n2. The game (a romfs.bin on the drive):\n");
        if (!g_image_count) printf("   none found (root and three folders down)\n");
        for (int k = 0; k < g_image_count; k++) {
            char home[400];
            snprintf(home, sizeof(home), HOME_ROOT "/%s/exefs/main", g_images[k].name);
            printf(" %s %-20.20s %s  %llu MB%s%s\n", k == g_image_pick ? ">" : " ", g_images[k].name, g_images[k].path,
                   (unsigned long long)(g_images[k].size >> 20), g_images[k].parts ? " (in parts)" : "",
                   exists(home) ? "" : "  [code: from the drive]");
        }
        printf("\nUp/Down choose   A start it   B back   Y speed test   + exit\n");
    }
    printf("\n%s\n", g_message);
    consoleUpdate(con);
}

int main(void) {
    PrintConsole* con = consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    mkdir("sdmc:/switch/nx2-usb", 0777);
    g_log = fopen(LOG_PATH, "a");
    logLine("---- nx2-usb");
    lfs_hooks(lfsSaid, NULL);

    padUpdate(&pad);
    g_experimental = (padGetButtons(&pad) & HidNpadButton_ZR) != 0;
    printf("Looking for a USB drive, and the console's titles...\n");
    consoleUpdate(con);
    drive_start();
    if (g_drive_ok) scan_images();
    g_title_count = lfs_all_titles(g_ids, g_names, MAX_TITLES);
    note(g_drive_ok ? "Ready." : "No drive could be read. Plug one in (FAT32 or exFAT) and start this again.");

    while (appletMainLoop()) {
        padUpdate(&pad);
        const u64 down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_Plus) break;
        int* pick = g_stage == 0 ? &g_title_pick : &g_image_pick;
        const int count = g_stage == 0 ? g_title_count : g_image_count;
        const int before = *pick;
        if (down & HidNpadButton_AnyUp && *pick > 0) (*pick)--;
        if (down & HidNpadButton_AnyDown && *pick + 1 < count) (*pick)++;
        if (g_stage == 0 && down & HidNpadButton_L) *pick = *pick > ROWS ? *pick - ROWS : 0;
        if (g_stage == 0 && down & HidNpadButton_R && count > 0) *pick = *pick + ROWS < count ? *pick + ROWS : count - 1;
        if (*pick != before) g_warned = g_bits_ok = g_svc_ok = false, g_message[0] = 0;
        if (down & HidNpadButton_A) {
            if (g_stage == 0 && g_title_count > 0) g_stage = 1, g_message[0] = 0;
            else if (g_stage == 1) start_selected(con);
        }
        if (down & HidNpadButton_B && g_stage == 1) g_stage = 0, g_warned = g_bits_ok = g_svc_ok = false, g_message[0] = 0;
        if (down & HidNpadButton_X && g_stage == 0) put_back();
        if (down & HidNpadButton_Y) speed_test(con);
        draw(con);
        svcSleepThread(16000000);
    }
    usbms_close();
    if (g_log) fclose(g_log);
    consoleExit(con);
    return 0;
}
