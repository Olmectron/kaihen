// From nx2-layered (MIT; layered/lfs_donor.h of its development, e4708f5), shared with it unchanged: changes made here go there
// too, and back. (cfg_read and cfg_write are nx2-layered's own: nx2-flow keeps a game's choice in its game.cfg.)
//
// Which titles a direct program's game can run in place of (its "donor"), and what Donor options chose for it. Shared by the
// direct programs (launcher.c) and Donor options (options.c). After lfs_core.h; ns is opened around all of this by the program.
//
// A game's kind, given at its build (tools/layered.py), and the rule of the donors it takes:
//   1 a game for the earlier console, run in the compatibility mode: only a title of the same kind (a 01 id with no 04 beside it);
//   2 a native game (a 04 id): only a native title;
//   3 an enhanced edition, or a game for the earlier console whose program is made for the newer one too (a 01 id; its update
//     brings the newer console's improvements): an enhanced edition first, else a 64-bit title of the earlier console. A game
//     of the earlier console never needs one of the newer (2026-12-01: such games run in place of any title of the earlier
//     console in another loader; one closed at its start once, 2026-11-29, before the system resource size was given);
//   4 a 32-bit game for the earlier console (its main.npdm's 64-bit flag clear): only a 32-bit title of the same kind, with the
//     same address space. The process is made from the title's main.npdm, which can't be replaced: a 64-bit title makes a 64-bit
//     process, where a 32-bit game's code can't run. A 64-bit game (kind 1) is never run in place of a 32-bit title, either.
//
// Each game's choice is /nx2/<game>/donor.cfg, lines of key=value (a missing file or key: the default):
//   mode=auto     the title the homebrew menu was started over when it fits, else another that fits, the game itself last
//   mode=current  only the title the homebrew menu was started over
//   mode=random   any title that fits and can start now
//   mode=title    the one title in title=<16 hex digits>
//   self=1        the game may run in place of its own installed copy (0: never)
//   slot=1        which of nine saves on the card the game uses (1 to 9: save-lfs, save-lfs-2 ... save-lfs-9; lfs_core.h)
//   ask=1         the direct program shows its settings before it starts the game (0: it starts it at once; B held shows them)
// /nx2/<game>/direct.txt says which game the folder's direct program is: "<title id> <kind> <name>" (written by
// tools/layered.py install and by the program each time it starts), for Donor options to list it.
#pragma once
#pragma GCC diagnostic ignored "-Wunused-function"  // (each program uses some of these)

enum { MODE_AUTO, MODE_CURRENT, MODE_RANDOM, MODE_TITLE };
// (selfsave: the saves the game plays with when it runs in place of itself, its installed copy: 0 the console's own (the default,
// and what a plain start of it uses), 1 to 9 a save slot of the card, swapped in as with any other donor. slot is for other donors)
// (whole: the game's files (romfs.bin) served as its whole RomFS, in place of the title's own (romfs.whole put beside them in
// kaiHEN's folder): what a game of many files needs. It takes a modified kaiHEN; stock kaiHEN ignores the mark. Yes by default)
// (standin: a service the title doesn't allow the game answered by the stand-in module (/switch/nx2-layered/standin.nso, the
// kaiHEN fork's standin/) with "done, nothing" instead of the refusal that closes the game. Yes by default; an advanced option)
typedef struct {
    int mode, self, slot, ask, selfsave, whole, ngc;  // (ngc: the name filter's stand-in, an advanced option of Donor options)
    int standin;
    int paths;  // (with the nx2 fork's HEN, the files named by nx2.ini instead of moved in; donor.cfg's paths=0 moves them)
    u64 title;
} DonorCfg;

static void cfg_read(const char *game, DonorCfg *c) {
    c->mode = MODE_AUTO, c->self = 1, c->title = 0, c->slot = 1, c->ask = 1, c->selfsave = 0, c->whole = 1, c->ngc = 1;
    c->standin = 1, c->paths = 1;
    char p[256], line[128];
    snprintf(p, sizeof p, "sdmc:/nx2/%s/donor.cfg", game);
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        v[strcspn(v, "\r\n ")] = 0;
        if (!strcmp(line, "mode"))
            c->mode = !strcmp(v, "current") ? MODE_CURRENT : !strcmp(v, "random") ? MODE_RANDOM : !strcmp(v, "title") ? MODE_TITLE : MODE_AUTO;
        else if (!strcmp(line, "self")) c->self = atoi(v) != 0;
        else if (!strcmp(line, "title")) c->title = strtoull(v, NULL, 16);
        else if (!strcmp(line, "slot")) c->slot = atoi(v);
        else if (!strcmp(line, "ask")) c->ask = atoi(v) != 0;
        else if (!strcmp(line, "selfsave")) c->selfsave = atoi(v);
        else if (!strcmp(line, "whole")) c->whole = atoi(v) != 0;
        else if (!strcmp(line, "ngc")) c->ngc = atoi(v) != 0;
        else if (!strcmp(line, "standin")) c->standin = atoi(v) != 0;
        else if (!strcmp(line, "paths")) c->paths = atoi(v) != 0;
    }
    fclose(f);
    if (c->mode == MODE_TITLE && !c->title) c->mode = MODE_AUTO;
    if (c->slot < 1 || c->slot > 9) c->slot = 1;
    if (c->selfsave < 0 || c->selfsave > 9) c->selfsave = 0;
}
static int cfg_write(const char *game, const DonorCfg *c) {
    static const char *const modes[] = {"auto", "current", "random", "title"};
    char p[256];
    snprintf(p, sizeof p, "sdmc:/nx2/%s/donor.cfg", game);
    FILE *f = fopen(p, "w");
    if (!f) return -1;
    fprintf(f, "mode=%s\nself=%d\nslot=%d\nask=%d\nselfsave=%d\nwhole=%d\nngc=%d\nstandin=%d\npaths=%d\n", modes[c->mode], c->self, c->slot,
            c->ask, c->selfsave, c->whole, c->ngc, c->standin, c->paths);
    if (c->title) fprintf(f, "title=%016llx\n", (unsigned long long)c->title);
    return fclose(f) ? -1 : 0;
}

// the console's titles (with any game card's it knows)
static u64 lfs_ids[512];
static int lfs_n;
static int titles_read(void) {
    lfs_n = 0;
    NsApplicationRecord rec[64];
    for (s32 offset = 0; lfs_n < 512;) {
        s32 got = 0;
        if (R_FAILED(nsListApplicationRecord(rec, 64, offset, &got)) || got <= 0) break;
        for (s32 k = 0; k < got && lfs_n < 512; k++) lfs_ids[lfs_n++] = rec[k].application_id;
        offset += got;
    }
    return lfs_n;
}

// Where a title's game is: on the console (built-in memory or the SD card), on a game card, or neither (a game card's title stays
// in the console's list after its card is taken out, and an archived title stays there too). Each is a content meta status.
// (Asked first only "is it a game card's?": with its card out, a card's title answered no, was taken as installed, and the
// system was asked to start a game that wasn't there, which closed the title under the homebrew menu; 2026-11-28.)
static int lfs_where(u64 id, int *storages) {  // (1 installed, 2 on a game card, 0 neither; storages: what the status said)
    NsApplicationContentMetaStatus st[16];
    s32 n = 0;
    int got = 0;
    *storages = 0;
    if (R_FAILED(nsListApplicationContentMetaStatus(id, 0, st, 16, &n))) return 0;
    for (s32 k = 0; k < n; k++) {
        if (st[k].meta_type != NcmContentMetaType_Application) continue;
        *storages = *storages * 16 + (st[k].storageID & 15);
        if (st[k].storageID == NcmStorageId_BuiltInUser || st[k].storageID == NcmStorageId_SdCard) got = 1;
        else if (st[k].storageID == NcmStorageId_GameCard && !got) got = 2;
    }
    return got;
}
static int on_card(u64 id) {
    int s;
    return lfs_where(id, &s) == 2;
}
// can start now: installed on the console, or on a game card whose card is in: its control data read from the content itself
// (StorageOnly), which can't be done without the card. Asked once per title.
static u64 asked_ids[64];
static int asked_ok[64], asked_n;
static u64 lfs_host;  // (the title the program runs over, set by the direct program: it is running, so it is there)
static int usable(u64 id) {
    for (int k = 0; k < asked_n; k++)
        if (asked_ids[k] == id) return asked_ok[k];
    int storages = 0, ok;
    const char *said;
    const int where = lfs_where(id, &storages);
    if (lfs_host && ((lfs_host ^ id) & 0x00FFFFFFFFFFF000ull) == 0) {
        ok = 1, said = "the title this was opened over: running now, so it is here";
    } else if (where == 1) {
        ok = 1, said = "installed";
    } else {
        // on a game card, or a title the status says nothing of (a Switch 2 game card's said nothing: storage 0, while it was in and
        // running; 2026-11-28): its content read, which can be done only while it is there
        ok = control_of(id, NsApplicationControlSource_StorageOnly);
        said = where == 2 ? (ok ? "on its game card, which is in" : "on its game card, which isn't in")
                          : (ok ? "its content can be read: it is here" : "can't start now: its game card isn't in, or it isn't downloaded");
    }
    if (asked_n < 64) asked_ids[asked_n] = id, asked_ok[asked_n++] = ok;
    say("  %016llx: %s (storage %x)\n", (unsigned long long)id, said, storages);
    return ok;
}

// What the console said of a title that was taken as not here, written to a file for a report (a game that is there taken as not
// here: a false positive, to be told apart from the rest by what is in this file).
static void card_check(u64 id, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    const u32 v = hosversionGet();
    fprintf(f, "Why a title was taken as not here (nx2-layered)\n\nthe title: %016llx\nthe title the program ran over: %016llx\n"
            "system version: %u.%u.%u\n\n", (unsigned long long)id, (unsigned long long)lfs_host, HOSVER_MAJOR(v), HOSVER_MINOR(v),
            HOSVER_MICRO(v));
    NsApplicationContentMetaStatus st[16];
    s32 n = 0;
    const Result rc = nsListApplicationContentMetaStatus(id, 0, st, 16, &n);
    fprintf(f, "content meta status: result %x, %d entr%s (storage: 1 host, 2 game card, 3 built-in system, 4 built-in user, "
            "5 SD card, 6 any)\n", rc, (int)n, n == 1 ? "y" : "ies");
    for (s32 k = 0; k < n && k < 16; k++)
        fprintf(f, "  %d: type %u, storage %u, version %u\n", (int)k, st[k].meta_type, st[k].storageID, st[k].version);
    for (int src = 0; src < 3; src++) {
        static const NsApplicationControlSource srcs[3] = {NsApplicationControlSource_CacheOnly, NsApplicationControlSource_Storage,
                                                            NsApplicationControlSource_StorageOnly};
        static const char *const names[3] = {"cached", "storage", "storage only (needs the game there)"};
        fprintf(f, "control data, %s: %s\n", names[src], control_of(id, srcs[src]) ? "read" : "NOT read");
    }
    NsApplicationRecord rec[64];
    s32 got = 0;
    if (R_SUCCEEDED(nsListApplicationRecord(rec, 64, 0, &got)))
        for (s32 k = 0; k < got; k++)
            if (rec[k].application_id == id) fprintf(f, "its record: last event %u, attributes %u\n", rec[k].last_event, rec[k].attributes);
    fclose(f);
}

static u64 base01(u64 id) { return (id & 0x00FFFFFFFFFFFFFFull) | 0x0100000000000000ull; }
static u64 base04(u64 id) { return (id & 0x00FFFFFFFFFFFFFFull) | 0x0400000000000000ull; }
static int has(u64 id) {
    for (int k = 0; k < lfs_n; k++)
        if (folder_of(lfs_ids[k]) == folder_of(id)) return 1;
    return 0;
}
// The program id a title runs with, which names its kaiHEN folder: an enhanced edition (a 01 id with its 04 beside it) runs as 04.
static u64 run_id(u64 id) { return (id >> 56) == 0x01 && has(base04(id)) ? base04(id) : id; }
static int is_compat(u64 d) { return (d >> 56) == 0x01 && !has(base04(d)); }
static int is_edition(u64 d) { return ((d >> 56) == 0x01 && has(base04(d))) || ((d >> 56) == 0x04 && has(base01(d))); }
// An installed title's main program's main.npdm flags (its byte 0x0C: bit 0 64-bit, bits 1-3 the address space), -1 if they
// can't be read. ns doesn't say whether a title is 32-bit: its program's ExeFS is opened (ncm: where its program content is;
// fs: that content's code, type 0), as a homebrew may under kaiHEN (full access to fs). Read once per title.
static u64 npdm_ids[128];
static int npdm_val[128], npdm_n;
static u32 npdm_srs[128];
// (and the system resource size of the last one read, main.npdm's word at 0x14: the memory the kernel keeps for the process's
// objects. A game runs with its donor's, so one that needs more may close as it starts: logged, to compare. 0 when not read)
static u32 npdm_srs_last;
// (and, logged with it, its main thread's priority (0x0E), core (0x0F) and stack size (0x1C), the rest of the header a game runs
// with from its donor's main.npdm)
static u32 npdm_stack_last;
static u8 npdm_prio_last, npdm_core_last;
// (the title whose main.npdm is being read, for its copy: sdmc:/nx2/.npdm/<title>.npdm. A title's permissions (the services and
// file system access its ACI allows) are a game's too in its place: the copy lets them be compared with the game's own)
static u64 npdm_id_now;
// (and the services the last one read allows a process to use: its ACI's service access control, client names only, each
// followed by a space. A game uses its donor's: one whose donor doesn't allow a service it uses is refused it, and may close (a
// game checking a name with ngc:u closed right after the name was entered, 2026-11-29). Empty when not read)
static char npdm_sac_last[1024];
static char npdm_sac[128][1024];
static void npdm_services(const u8 *d, u64 size) {
    npdm_sac_last[0] = 0;
    if (size < 0x80) return;
    u32 aci_off, aci_size;
    memcpy(&aci_off, d + 0x70, 4), memcpy(&aci_size, d + 0x74, 4);
    if (aci_off > size || aci_size > size - aci_off || aci_size < 0x40 || memcmp(d + aci_off, "ACI0", 4)) return;
    const u8 *aci = d + aci_off;
    u32 sac_off, sac_size;
    memcpy(&sac_off, aci + 0x28, 4), memcpy(&sac_size, aci + 0x2C, 4);
    if (sac_off > aci_size || sac_size > aci_size - sac_off) return;
    size_t used = 0;
    for (u32 at = 0; at < sac_size;) {
        const u8 ctrl = aci[sac_off + at];
        const u32 n = (ctrl & 7) + 1;
        if (at + 1 + n > sac_size) break;
        if (!(ctrl & 0x80) && used + n + 2 < sizeof npdm_sac_last) {  // (a client name: one it may use)
            memcpy(npdm_sac_last + used, aci + sac_off + at + 1, n);
            used += n;
            npdm_sac_last[used++] = ' ';
            npdm_sac_last[used] = 0;
        }
        at += 1 + n;
    }
}
// The flags byte of main.npdm in a code file system, or -1.
static int npdm_in(FsFileSystem *fs) {
    int out = -1;
    FsFile f;
    if (R_SUCCEEDED(fsFsOpenFile(fs, "/main.npdm", FsOpenMode_Read, &f))) {
        u8 h[0x20] = {0};
        u64 got = 0;
        if (R_SUCCEEDED(fsFileRead(&f, 0, h, sizeof h, FsReadOption_None, &got)) && got == sizeof h && !memcmp(h, "META", 4)) {
            out = h[0x0C];
            memcpy(&npdm_srs_last, h + 0x14, 4);
            memcpy(&npdm_stack_last, h + 0x1C, 4);
            npdm_prio_last = h[0x0E], npdm_core_last = h[0x0F];
            s64 size = 0;
            static u8 whole[0x10000];
            if (R_SUCCEEDED(fsFileGetSize(&f, &size)) && size > 0 && size <= (s64)sizeof whole &&
                R_SUCCEEDED(fsFileRead(&f, 0, whole, (u64)size, FsReadOption_None, &got)) && got == (u64)size)
                npdm_services(whole, (u64)size);
            if (npdm_id_now && size > 0 && size <= (s64)sizeof whole && got == (u64)size) {
                char p[96];
                mkdir("sdmc:/nx2/.npdm", 0777);
                snprintf(p, sizeof p, "sdmc:/nx2/.npdm/%016llx.npdm", (unsigned long long)npdm_id_now);
                FILE *copy = fopen(p, "wb");
                if (copy) fwrite(whole, 1, (size_t)size, copy), fclose(copy);
            }
        }
        fsFileClose(&f);
    }
    return out;
}
// Through Loader's file system service, as kaiHEN's HEN reads a game's policy (readSignedPolicy, common/policy_package.cpp): kaiHEN
// gives each Switch 2 homebrew program a clone of the fsp-ldr root (hen/README.md), and its OpenCodeFileSystem (command 0) takes
// the content attributes, the storage and the program id, and gives the program's code (its ExeFS) read-only. The request is built
// here, so it doesn't hang on the libounce version's own fsldr call. The storages a game may be on, in the order HEN tries them.
static int npdm_by_loader(u64 id) {
    const Result init = fsldrInitialize();
    if (R_FAILED(init)) {
        say("  %016llx: fsp-ldr not given (result %x)\n", (unsigned long long)id, init);
        return -1;
    }
    Service *ldr = fsldrGetServiceSession();
    // (each storage with the content attributes HEN gives (1), then with none (0): a game card answered fs 2002-2998 with 1 and
    // opened with 0 (2026-11-29). Built-in and SD answer "not found" (lr 2008-0002) for a title that isn't there)
    static const u8 storages[6] = {NcmStorageId_BuiltInUser, NcmStorageId_BuiltInUser, NcmStorageId_SdCard, NcmStorageId_SdCard,
                                   NcmStorageId_GameCard, NcmStorageId_GameCard};
    static const u8 attrs[6] = {1, 0, 1, 0, 0, 1};
    int out = -1;
    Result last = 0;
    for (int k = 0; k < 6 && out < 0; k++) {
        const struct {
            u8 attributes;
            u8 storage_id;
            u8 pad[6];
            u64 program_id;
        } in = {attrs[k], storages[k], {0}, id};
        static u8 code_info[0x1a4];
        FsFileSystem fs;
        const Result rc = serviceDispatchIn(ldr, 0, in, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                                            .buffers = {{code_info, sizeof code_info}}, .out_num_objects = 1, .out_objects = &fs.s);
        if (R_SUCCEEDED(rc)) {
            out = npdm_in(&fs);
            fsFsClose(&fs);
        }
        last = rc;
    }
    if (out < 0) say("  %016llx: its code couldn't be opened through fsp-ldr (the last result %x)\n", (unsigned long long)id, last);
    fsldrExit();
    return out;
}
static int npdm_flags(u64 id) {
    for (int k = 0; k < npdm_n; k++)
        if (npdm_ids[k] == id) return npdm_val[k];
    npdm_id_now = id, npdm_sac_last[0] = 0;
    int out = npdm_by_loader(id);
    npdm_id_now = 0;
    static const NcmStorageId storages[3] = {NcmStorageId_SdCard, NcmStorageId_BuiltInUser, NcmStorageId_GameCard};
    if (out < 0 && R_SUCCEEDED(ncmInitialize())) {  // (the earlier way, kept as a fallback: fs refuses it under kaiHEN)
        for (int k = 0; k < 3 && out < 0; k++) {
            NcmContentMetaDatabase db;
            if (R_FAILED(ncmOpenContentMetaDatabase(&db, storages[k]))) continue;
            NcmContentMetaKey key;
            NcmContentId cid;
            if (R_SUCCEEDED(ncmContentMetaDatabaseGetLatestContentMetaKey(&db, &key, id)) &&
                R_SUCCEEDED(ncmContentMetaDatabaseGetContentIdByType(&db, &cid, &key, NcmContentType_Program))) {
                NcmContentStorage cs;
                if (R_SUCCEEDED(ncmOpenContentStorage(&cs, storages[k]))) {
                    char path[FS_MAX_PATH] = {0};
                    FsFileSystem fs;
                    if (R_SUCCEEDED(ncmContentStorageGetPath(&cs, path, sizeof path, &cid)) &&
                        R_SUCCEEDED(fsOpenFileSystemWithId(&fs, id, (FsFileSystemType)0, path, FsContentAttributes_All))) {  // (0: Code)
                        FsFile f;
                        if (R_SUCCEEDED(fsFsOpenFile(&fs, "/main.npdm", FsOpenMode_Read, &f))) {
                            u8 h[0x10] = {0};
                            u64 got = 0;
                            if (R_SUCCEEDED(fsFileRead(&f, 0, h, sizeof h, FsReadOption_None, &got)) && got == sizeof h && !memcmp(h, "META", 4))
                                out = h[0x0C];
                            fsFileClose(&f);
                        }
                        fsFsClose(&fs);
                    }
                    ncmContentStorageClose(&cs);
                }
            }
            ncmContentMetaDatabaseClose(&db);
        }
        ncmExit();
    }
    // (it can't be read now, its game card out: its copy kept when it could be, sdmc:/nx2/.npdm/<title>.npdm. A title's
    // main.npdm doesn't change but with an update of it)
    int kept = 0;
    if (out < 0) {
        static u8 d[0x10000];
        char p[96];
        snprintf(p, sizeof p, "sdmc:/nx2/.npdm/%016llx.npdm", (unsigned long long)id);
        FILE *f = fopen(p, "rb");
        const size_t size = f ? fread(d, 1, sizeof d, f) : 0;
        if (f) fclose(f);
        if (size >= 0x80 && size < sizeof d && !memcmp(d, "META", 4)) {
            out = d[0x0C], kept = 1;
            memcpy(&npdm_srs_last, d + 0x14, 4), memcpy(&npdm_stack_last, d + 0x1C, 4);
            npdm_prio_last = d[0x0E], npdm_core_last = d[0x0F];
            npdm_services(d, size);
        }
    }
    if (npdm_n < 128) {
        snprintf(npdm_sac[npdm_n], sizeof npdm_sac[0], "%s", out < 0 ? "" : npdm_sac_last);
        npdm_ids[npdm_n] = id, npdm_srs[npdm_n] = out < 0 ? 0 : npdm_srs_last, npdm_val[npdm_n++] = out;
    }
    npdm_sac_last[0] = 0;
    say("  %016llx: main.npdm %s%s", (unsigned long long)id, out < 0 ? "can't be read" : (out & 1) ? "64-bit" : "32-bit",
        kept ? " (its kept copy: it can't be read now)" : "");
    if (out >= 0)
        say(", system resource size %u KB; main thread: stack %u KB, priority %u, core %u", (unsigned)(npdm_srs_last >> 10),
            (unsigned)(npdm_stack_last >> 10), npdm_prio_last, npdm_core_last);
    say("\n");
    npdm_srs_last = 0;
    return out;
}
// The services a title allows a process to use, as its main.npdm says ("name " each); NULL if it can't be read.
// (a title whose main.npdm can't be read now, its game card out: its services from the copy kept when it could be,
// sdmc:/nx2/.npdm/<title>.npdm)
static const char *title_services_kept(u64 id) {
    static u8 d[0x10000];
    static char kept[1024];
    char p[96];
    snprintf(p, sizeof p, "sdmc:/nx2/.npdm/%016llx.npdm", (unsigned long long)id);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    const size_t size = fread(d, 1, sizeof d, f);
    fclose(f);
    if (size < 0x80 || size == sizeof d || memcmp(d, "META", 4)) return NULL;
    npdm_services(d, size);
    snprintf(kept, sizeof kept, "%s", npdm_sac_last);
    npdm_sac_last[0] = 0;
    return kept[0] ? kept : NULL;
}
static const char *title_services(u64 id) {
    if (npdm_flags(id) < 0) return title_services_kept(id);
    for (int k = 0; k < npdm_n; k++)
        if (npdm_ids[k] == id) return npdm_sac[k][0] ? npdm_sac[k] : title_services_kept(id);
    return NULL;
}
// The services in `game` ("name " each, the game's own main.npdm's) that `allowed` (a donor's) doesn't have, into out as
// "a, b"; how many. A name in `allowed` ending in '*' allows every name it begins.
static int services_missing(const char *game, const char *allowed, char *out, size_t size) {
    int n = 0;
    out[0] = 0;
    for (const char *s = game; *s;) {
        const char *e = strchr(s, ' ');
        const size_t len = e ? (size_t)(e - s) : strlen(s);
        int found = 0;
        for (const char *a = allowed; *a && !found;) {
            const char *ae = strchr(a, ' ');
            const size_t alen = ae ? (size_t)(ae - a) : strlen(a);
            found = (alen == len && !strncmp(a, s, len)) || (alen && a[alen - 1] == '*' && alen - 1 <= len && !strncmp(a, s, alen - 1));
            a = ae ? ae + 1 : a + alen;
        }
        if (!found && len) {
            if (strlen(out) + len + 3 < size) snprintf(out + strlen(out), size - strlen(out), "%s%.*s", n ? ", " : "", (int)len, s);
            n++;
        }
        s = e ? e + 1 : s + len;
    }
    return n;
}
// A title's system resource size, as its main.npdm says; -1 if it can't be read.
static long long title_srs(u64 id) {
    if (npdm_flags(id) < 0) return -1;
    for (int k = 0; k < npdm_n; k++)
        if (npdm_ids[k] == id) return npdm_srs[k];
    return -1;
}
// The game's own system resource size (its main.npdm's, given at the build or by its direct.txt): the memory the kernel keeps for
// its process's objects. A game runs with its donor's main.npdm, and so with the donor's size: one that needs more than the donor
// keeps closes as it starts. A game asking for 16 MB closed at once in place of a title that keeps none, whatever its save
// (2026-11-29); games asking for none run in place of it. So a title known to keep less than the game needs is never a donor
// (of_kind); one whose main.npdm can't be read is let through.
static u32 lfs_srs;
static int srs_fits(u64 d) {
    if (!lfs_srs) return 1;  // (none asked. The game itself keeps what it asks for, so it fits as any other)
    const long long s = title_srs(d);
    return s < 0 || s >= lfs_srs;
}
static int is_32bit(u64 d) {  // (known to be: a title whose main.npdm can't be read is taken as 64-bit, as most are)
    const int f = npdm_flags(d);
    return f >= 0 && !(f & 1);
}
static int lfs_aspace = -1;  // (a 32-bit game's address space, bits 1-3 of its main.npdm's flags: set by the program; -1 not known)
// Under kaiHEN, a homebrew can't open an installed title's code (fs refuses type 0 and 7, and fsp-ldr isn't given; 2026-11-28),
// so whether a title is 32-bit can't be read on the console. A 32-bit game (kind 4) then runs in place of: itself (lfs_self, its
// own title: it is 32-bit); a title known to be 32-bit; or, chosen by hand (lfs_by_hand: Donor options' "one title", or the
// title it is opened over), a title of the earlier console whose kind can't be read, after a warning.
static u64 lfs_self;
static int lfs_by_hand;
static int bits_unknown(u64 d) { return npdm_flags(d) < 0; }
// (kaiHEN 20261201 or later on the card: a main.npdm in the game's code is served when its signed part and permissions are the
// title's, so the title's own can be put in with the game's flags byte: 32-bit, and its address space (npdm_made, lfs_core.h).
// A 32-bit game then runs in place of a title known to be 64-bit too, after the 32-bit ones (`prefer`, the callers' first pass).
// Set by the program: hen_serves_npdm, lfs_core.h)
static int lfs_bits_swap;

static int is_native(u64 d) { return (d >> 56) == 0x04 && !has(base01(d)); }  // (a native game: not an enhanced edition's 04)
// The kind of title a donor of a game of this kind is. An enhanced edition's game takes an enhanced edition only. Not a native
// title: one went black at once, before any logo (its graphics go through nvdrv, which a native title's process is refused).
// Not a compatibility-mode title either: in place of one (64-bit), its update for the newer console closed with an error as it
// started (2026-11-29). (`prefer` is kept for the two passes the callers make for this kind.)
// An experiment, off unless the empty file LFS_CROSS_FILE is on the card (delete it to go back): a 64-bit game of the earlier
// console, or an enhanced edition, may run in place of a native title too. Such a title is offered after the others, so it is
// taken only when chosen by hand ("In place of") or when nothing else fits. Not expected to work as it is: such a game's
// graphics and sound go through services a native title's process is refused, which the stand-in never answers.
#define LFS_CROSS_FILE "sdmc:/nx2-flow/experiment-edition-over-native"
static int lfs_cross(void) { return exists(LFS_CROSS_FILE); }
static int of_kind(int kind, u64 d, int prefer) {
    if (!srs_fits(d)) return 0;  // (a title known to keep less system memory for the process than the game needs: above)
    if ((kind == 1 || (kind == 3 && !prefer)) && is_native(d) && lfs_cross()) return 1;
    if (kind == 1) return is_compat(d) && !is_32bit(d);
    if (kind == 4)
        return is_compat(d) && ((lfs_self && ((lfs_self ^ d) & ~0xFFFull) == 0) || (is_32bit(d) && (lfs_aspace < 0 || ((npdm_flags(d) >> 1) & 7) == lfs_aspace)) ||
                                (lfs_by_hand && bits_unknown(d)) || (lfs_bits_swap && !prefer && !bits_unknown(d) && !is_32bit(d)));
    if (kind == 2) return is_native(d);
    if (kind == 3) return is_edition(d) || (!prefer && is_compat(d) && !is_32bit(d));
    return 0;
}
// a title's own kind, as the options show it
static const char *kind_of_title(u64 d) {
    if (is_edition(d)) return "enhanced edition";
    if (is_native(d)) return "native";
    if (!is_compat(d)) return "?";
    const int flags = npdm_flags(d);  // (its main.npdm, through kaiHEN's fsp-ldr: read once per title)
    return flags < 0 ? "compatibility mode, 32/64-bit not read" : (flags & 1) ? "compatibility mode, 64-bit" : "compatibility mode, 32-bit";
}
static const char *kind_name(int kind) {
    return kind == 1 ? "a compatibility-mode game" : kind == 2 ? "a native game" : kind == 3 ? "an enhanced edition"
           : kind == 4 ? "a 32-bit compatibility-mode game" : "a game";
}
static const char *kind_rule(int kind) {
    return kind == 1   ? "Runs in place of a 64-bit compatibility-mode title only."
           : kind == 2 ? "Runs in place of a native title only."
           : kind == 4 ? (lfs_bits_swap ? "Runs in place of a 32-bit compatibility-mode title first, else of a 64-bit one (made 32-bit by its main.npdm; kaiHEN 20261201)."
                                        : "Runs in place of a 32-bit compatibility-mode title only (the same address space).")
                       : "Runs in place of an enhanced edition, or of a 64-bit compatibility-mode title.";
}
// Titles never used as a donor, whatever is chosen (automatic, at random, or by hand): kept out at the user's request. Its 01
// and 04 ids alike.
static const u64 never_donors[] = {0x0100c3601518c000ull};
static int never_donor(u64 d) {
    for (size_t k = 0; k < sizeof never_donors / sizeof *never_donors; k++)
        if ((never_donors[k] & 0x00FFFFFFFFFFF000ull) == (d & 0x00FFFFFFFFFFF000ull)) return 1;
    return 0;
}
// One title per game in the list: an enhanced edition is listed by its 01 record, not by its 04 beside it as well. Never one of
// never_donors.
static int listed(u64 d) { return !((d >> 56) == 0x04 && has(base01(d))) && !never_donor(d); }

// The size of a user's save, and of its journal, that a title's control data asks for (the system makes the save so): 0 if it
// can't be read. A game run in a title's place saves into that title's save, and can't make it larger.
static int nacp_save_sizes(u64 id, u64 *size, u64 *journal) {
    *size = *journal = 0;
    if (!control_of(id, NsApplicationControlSource_CacheOnly) && !control_of(id, NsApplicationControlSource_Storage)) return 0;
    *size = ctl->nacp.user_account_save_data_size, *journal = ctl->nacp.user_account_save_data_journal_size;
    return 1;
}
// A title's save as it is now: the smallest of its users' (read from each save's own data: one may have been enlarged); a title
// with no save yet, as its control data asks (the system makes a new one so).
static int save_sizes(u64 id, u64 *size, u64 *journal) {
    static FsSaveDataInfo users[16];
    const int n = donor_saves(id, users, 16);
    u64 s = ~0ull, j = ~0ull;
    int got = 0;
    for (int k = 0; k < n; k++) {
        FsSaveDataExtraData x;
        memset(&x, 0, sizeof x);
        if (R_FAILED(fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&x, sizeof x, FsSaveDataSpaceId_User, users[k].save_data_id)) || !x.data_size)
            continue;
        if ((u64)x.data_size < s) s = (u64)x.data_size;
        if ((u64)x.journal_size < j) j = (u64)x.journal_size;
        got = 1;
    }
    if (got) {
        *size = s, *journal = j;
        return 1;
    }
    return nacp_save_sizes(id, size, journal);
}
// whether a title's save is as large as a game asks (need, jneed: 0 0 when the game's isn't known: then it is taken as large
// enough). Asked once per title (fits_forget after a save is enlarged).
static u64 fit_ids[64];
static int fit_ok[64], fit_n;
static void fits_forget(void) { fit_n = 0; }
static int save_fits(u64 id, u64 need, u64 jneed) {
    if (!need && !jneed) return 1;
    for (int k = 0; k < fit_n; k++)
        if (fit_ids[k] == id) return fit_ok[k];
    u64 s, j;
    const int ok = !save_sizes(id, &s, &j) || (s >= need && j >= jneed);
    if (fit_n < 64) fit_ids[fit_n] = id, fit_ok[fit_n++] = ok;
    return ok;
}
