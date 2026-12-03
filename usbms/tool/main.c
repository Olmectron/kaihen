/* SPDX-License-Identifier: GPL-2.0-only
 * (nx2 fork, experimental) nx2-usb.nro: points a title's LayeredFS RomFS
 * image at a copy on a USB drive, for the nx2 fork's HEN (usb: images).
 *
 * A title folder that nx2-flow (or a person) set up has
 * sdmc:/kaihen/contents/<id>/nx2.ini with "image = <path on the SD card>".
 * This tool lists those folders and the romfs.bin files on the drive, and
 * rewrites the chosen folder's image line to "usb:/<path on the drive>",
 * keeping the original as nx2.ini.sd (X puts it back). Nothing is moved or
 * deleted on the SD card, and nothing is ever written to the drive.
 *
 * It also measures how fast the drive reads (Y), and with the experimental
 * start (hold ZR while it starts) tries larger USB reads, stopping at the
 * first that fails; the fastest that worked goes into nx2.ini.
 */
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#include "../usbms.h"

#define CONTENTS "sdmc:/kaihen/contents"
#define LOG_PATH "sdmc:/switch/nx2-usb/log.txt"
#define MAX_TITLES 32
#define MAX_IMAGES 64

typedef struct {
    char id[17];
    char image[300];    /* the image line's value, as it is now */
    bool on_usb, backup;
    int replace;        /* -1 not said */
} Title;

typedef struct {
    char path[300];     /* on the drive, from its root */
    u64 size;
    bool parts;         /* a folder of parts 00, 01, ... */
} Image;

static Title g_titles[MAX_TITLES];
static int g_title_count, g_title_pick;
static Image g_images[MAX_IMAGES];
static int g_image_count, g_image_pick;
static bool g_drive_ok;
static u32 g_best_urb = 0x1000, g_best_urbs = 4;
static char g_message[512];
static FILE* g_log;

static void logLine(const char* line) {
    if (g_log) fprintf(g_log, "%s\n", line), fflush(g_log);
}

static void note(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(g_message, sizeof(g_message), format, args);
    va_end(args);
    logLine(g_message);
}

static Result openService(Service* out) { return smGetService(out, "usb:hs"); }

/* ---- the title folders ---- */

static void read_title(Title* t) {
    char path[400];
    snprintf(path, sizeof(path), CONTENTS "/%s/nx2.ini", t->id);
    t->image[0] = 0, t->replace = -1;
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[512];
    bool romfs = false;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '[') {
            romfs = strncmp(p, "[romfs]", 7) == 0;
            continue;
        }
        if (!romfs) continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        char* v = eq + 1;
        while (*v == ' ') v++;
        if (!strncmp(p, "image", 5)) snprintf(t->image, sizeof(t->image), "%s", v);
        if (!strncmp(p, "replace", 7)) t->replace = atoi(v);
    }
    fclose(f);
    t->on_usb = !strncmp(t->image, "usb:", 4);
    snprintf(path, sizeof(path), CONTENTS "/%s/nx2.ini.sd", t->id);
    struct stat st;
    t->backup = stat(path, &st) == 0;
}

static void scan_titles(void) {
    g_title_count = 0;
    DIR* d = opendir(CONTENTS);
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) && g_title_count < MAX_TITLES) {
        if (strlen(e->d_name) != 16) continue;
        char path[400];
        struct stat st;
        snprintf(path, sizeof(path), CONTENTS "/%s/nx2.ini", e->d_name);
        if (stat(path, &st)) continue;
        Title* t = &g_titles[g_title_count++];
        memset(t, 0, sizeof(*t));
        snprintf(t->id, sizeof(t->id), "%s", e->d_name);
        read_title(t);
    }
    closedir(d);
    if (g_title_pick >= g_title_count) g_title_pick = 0;
}

/* ---- the images on the drive: romfs.bin at the root and up to three
 * folders down ---- */

typedef struct { char base[300]; int depth; } Walk;

static void found(const char* name, int is_dir, u64 size, void* context);

static void walk(const char* dir, int depth) {
    Walk w;
    snprintf(w.base, sizeof(w.base), "%s", dir);
    w.depth = depth;
    usbms_list(dir[0] ? dir : "/", found, &w);
}

static char g_subdirs[64][300];
static int g_subdir_count;

static void found(const char* name, int is_dir, u64 size, void* context) {
    Walk* w = context;
    char path[300];
    snprintf(path, sizeof(path), "%s/%s", w->base, name);
    if (is_dir && !strcmp(name, "romfs.bin") && g_image_count < MAX_IMAGES) {
        /* measured after the listing: usbms_list holds the drive's lock */
        Image* i = &g_images[g_image_count++];
        snprintf(i->path, sizeof(i->path), "%s", path);
        i->parts = true;
        i->size = 0;
    } else if (is_dir) {
        if (w->depth < 3 && g_subdir_count < 64 && name[0] != '.' &&
            strcmp(name, "System Volume Information"))
            snprintf(g_subdirs[g_subdir_count++], sizeof(g_subdirs[0]), "%s", path);
    } else if (!strcmp(name, "romfs.bin") && g_image_count < MAX_IMAGES) {
        Image* i = &g_images[g_image_count++];
        snprintf(i->path, sizeof(i->path), "%s", path);
        i->size = size;
        i->parts = false;
    }
}

static void scan_images(void) {
    g_image_count = 0;
    /* breadth first, by levels */
    char level[64][300];
    int level_count = 1;
    level[0][0] = 0;
    for (int depth = 0; depth <= 3 && level_count; depth++) {
        g_subdir_count = 0;
        for (int k = 0; k < level_count; k++) walk(level[k], depth);
        level_count = g_subdir_count;
        for (int k = 0; k < level_count; k++) memcpy(level[k], g_subdirs[k], sizeof(level[0]));
    }
    /* the images in parts: their size, or dropped when they have no 00 */
    int kept = 0;
    for (int k = 0; k < g_image_count; k++) {
        Image* i = &g_images[k];
        if (i->parts) {
            UsbmsImage* image = usbms_image_open(i->path, &i->size);
            usbms_image_close(image);
            if (!image) continue;
        }
        g_images[kept++] = *i;
    }
    g_image_count = kept;
    if (g_image_pick >= g_image_count) g_image_pick = 0;
}

/* ---- checks ---- */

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

static u64 sd_size(const char* image) {
    char path[320];
    snprintf(path, sizeof(path), "sdmc:%s", image);
    struct stat st;
    if (stat(path, &st)) return 0;
    if (S_ISDIR(st.st_mode)) {   /* parts: 00, 01, ... */
        u64 total = 0;
        for (int k = 0; k < 64; k++) {
            char part[340];
            snprintf(part, sizeof(part), "%s/%02d", path, k);
            if (stat(part, &st)) break;
            total += st.st_size;
        }
        return total;
    }
    return st.st_size;
}

/* ---- nx2.ini ---- */

static int write_ini(const Title* t, const char* image, bool usb) {
    char path[400], backup[400], temp[400];
    snprintf(path, sizeof(path), CONTENTS "/%s/nx2.ini", t->id);
    snprintf(backup, sizeof(backup), CONTENTS "/%s/nx2.ini.sd", t->id);
    snprintf(temp, sizeof(temp), CONTENTS "/%s/nx2.ini.new", t->id);
    FILE* in = fopen(path, "r");
    if (!in) return -1;
    FILE* out = fopen(temp, "w");
    if (!out) {
        fclose(in);
        return -1;
    }
    char line[512];
    bool romfs = false, wrote = false;
    while (fgets(line, sizeof(line), in)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '[') romfs = strncmp(p, "[romfs]", 7) == 0;
        if (romfs && (!strncmp(p, "image", 5) || !strncmp(p, "usb_urb", 7))) {
            if (!strncmp(p, "image", 5) && !wrote) {
                fprintf(out, "image = %s\n", image);
                if (usb) fprintf(out, "usb_urb = %u\nusb_urbs = %u\n", g_best_urb, g_best_urbs);
                wrote = true;
            }
            continue;
        }
        fputs(line, out);
    }
    fclose(in);
    if (fclose(out) || !wrote) {
        remove(temp);
        return -1;
    }
    struct stat st;
    if (usb && stat(backup, &st) && rename(path, backup)) {
        remove(temp);
        return -1;
    }
    remove(path);
    return rename(temp, path);
}

static void link_selected(void) {
    if (!g_drive_ok || !g_title_count || !g_image_count) {
        note("Nothing to link: a title folder with nx2.ini and a romfs.bin on the drive are both needed.");
        return;
    }
    Title* t = &g_titles[g_title_pick];
    Image* i = &g_images[g_image_pick];
    u64 size = 0;
    UsbmsImage* f = usbms_image_open(i->path, &size);
    u8 header[0x50];
    const bool ok = f && size >= sizeof(header) && !usbms_image_read(f, 0, header, sizeof(header)) &&
                    romfs_header_fits(header, size);
    usbms_image_close(f);
    if (!ok) {
        note("%s is not a whole RomFS image (its header does not fit its size): not linked.", i->path);
        return;
    }
    if (!t->on_usb && t->image[0]) {
        const u64 sd = sd_size(t->image);
        if (sd && sd != size) {
            note("Sizes differ: the SD image is %llu bytes, the USB one %llu. Not linked (is it the same game?).",
                 (unsigned long long)sd, (unsigned long long)size);
            return;
        }
    }
    char value[310];
    snprintf(value, sizeof(value), "usb:%s", i->path);
    if (write_ini(t, value, true)) {
        note("Could not rewrite %s's nx2.ini.", t->id);
        return;
    }
    read_title(t);
    note("Linked: %s now reads %s from the USB drive (reads of %u x %u). Start it from HOME. "
         "X puts the SD image back.%s", t->id, i->path, g_best_urbs, g_best_urb,
         t->replace == 1 ? "" : " Note: replace is not 1, so HEN lists the image's files at each start (slower).");
}

static void undo_selected(void) {
    if (!g_title_count) return;
    Title* t = &g_titles[g_title_pick];
    char path[400], backup[400];
    snprintf(path, sizeof(path), CONTENTS "/%s/nx2.ini", t->id);
    snprintf(backup, sizeof(backup), CONTENTS "/%s/nx2.ini.sd", t->id);
    struct stat st;
    if (stat(backup, &st)) {
        note("%s has no nx2.ini.sd to put back.", t->id);
        return;
    }
    remove(path);
    if (rename(backup, path)) note("Could not put %s's nx2.ini back.", t->id);
    else note("%s reads its image from the SD card again.", t->id);
    read_title(t);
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

static void speed_test(bool experimental, PrintConsole* con) {
    if (!g_drive_ok) return;
    static const u32 forms[][2] = {{0x1000, 4}, {0x2000, 4}, {0x4000, 4}, {0x8000, 4}, {0x10000, 4}};
    char text[512];
    int len = snprintf(text, sizeof(text), "Speed (64 MiB read straight from the drive):");
    double best = 0;
    const int count = experimental ? 5 : 1;
    for (int k = 0; k < count; k++) {
        if (usbms_set_transfer(forms[k][0], forms[k][1])) break;
        printf("\x1b[30;1HMeasuring reads of %u x %u KiB...            ", forms[k][1], forms[k][0] >> 10);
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

static void draw(PrintConsole* con, bool experimental) {
    consoleClear();
    printf("nx2-usb (experimental): a title's RomFS image from a USB drive\n\n");
    if (g_drive_ok) {
        const UsbmsInfo* i = usbms_info();
        printf("Drive: %.8s %.16s  %04x:%04x  %llu MB  %s  speed field %u, bulk %u bytes%s\n",
               i->vendor, i->product, i->vid, i->pid,
               (unsigned long long)((u64)i->block_count * i->block_size >> 20),
               i->fs_type == 4 ? "exFAT" : i->fs_type == 3 ? "FAT32" : "FAT", i->speed, i->in_max_packet,
               experimental ? "  [experimental reads]" : "");
    } else {
        printf("Drive: none (%s)\n", usbms_error());
    }
    printf("\nTitle folders with nx2.ini (Up/Down):\n");
    if (!g_title_count) printf("   none: start the game once from nx2-flow so its folder is set up\n");
    for (int k = 0; k < g_title_count; k++) {
        const Title* t = &g_titles[k];
        printf(" %s %s  %s%s\n", k == g_title_pick ? ">" : " ", t->id, t->image[0] ? t->image : "(no image line)",
               t->backup ? "  [SD copy kept]" : "");
    }
    printf("\nromfs.bin on the drive (Left/Right):\n");
    if (!g_image_count) printf("   none found (root and three folders down)\n");
    for (int k = 0; k < g_image_count; k++)
        printf(" %s %s  %llu MB%s\n", k == g_image_pick ? ">" : " ", g_images[k].path,
               (unsigned long long)(g_images[k].size >> 20), g_images[k].parts ? " (in parts)" : "");
    printf("\nA link the title to the image   X put the SD image back   Y speed test   + exit\n\n");
    printf("%s\n", g_message);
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

    padUpdate(&pad);
    const bool experimental = (padGetButtons(&pad) & HidNpadButton_ZR) != 0;
    printf("Looking for a USB drive...\n");
    consoleUpdate(con);
    /* The bound buffer is the largest form this run may use: 4 x 4 KiB is
     * the form known to work; the experimental start binds 4 x 64 KiB. */
    g_drive_ok = !usbms_open(openService, logLine, 3000) &&
                 !usbms_attach(experimental ? 0x10000 : 0x1000, 4) &&
                 !usbms_set_transfer(0x1000, 4) && !usbms_mount();
    scan_titles();
    if (g_drive_ok) scan_images();
    note(g_drive_ok ? "Ready." : "No drive could be read. Plug one in (FAT32 or exFAT) and start this again.");

    while (appletMainLoop()) {
        padUpdate(&pad);
        const u64 down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_Plus) break;
        if (down & HidNpadButton_Up && g_title_pick > 0) g_title_pick--;
        if (down & HidNpadButton_Down && g_title_pick + 1 < g_title_count) g_title_pick++;
        if (down & HidNpadButton_Left && g_image_pick > 0) g_image_pick--;
        if (down & HidNpadButton_Right && g_image_pick + 1 < g_image_count) g_image_pick++;
        if (down & HidNpadButton_A) link_selected();
        if (down & HidNpadButton_X) undo_selected();
        if (down & HidNpadButton_Y) speed_test(experimental, con);
        draw(con, experimental);
        svcSleepThread(16000000);
    }
    usbms_close();
    if (g_log) fclose(g_log);
    consoleExit(con);
    return 0;
}
