/* SPDX-License-Identifier: GPL-2.0-only
 * (nx2 fork, experimental) usbms: SCSI over Bulk-Only Transport, the
 * partition, FatFs (read-only) and the file API. See usbms.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "usbms.h"
#include "usbms_hs.h"
#include "fatfs/ff.h"
#include "fatfs/diskio.h"

#define CBW_SIGNATURE 0x43425355u
#define CSW_SIGNATURE 0x53425355u

/* A run of a file on the drive: bytes of it from start on, at block lba. */
typedef struct {
    u64 start, bytes;
    u64 lba;
} Extent;

struct UsbmsFile {
    FIL fil;
    u64 size;
    DWORD* link_map;
    Extent* extent;     /* its runs, when known: read straight from the drive */
    u32 extents, at;    /* (at: the run the last read was in) */
};

/* The lock is an atomic word rather than libounce's Mutex, which needs the
 * thread's libounce state: threads libounce didn't make (a game's) read too. */
static u32 g_lock;
static UsbmsInfo g_info;
static char g_error[160];
static u32 g_bound_data;    /* the IN data bytes bound at attach */
static u32 g_tag = 1;
static bool g_ready, g_mounted;
static bool g_read16;       /* READ(16): a drive of more than 2^32 blocks */
static FATFS g_fs;

static void lock(void) {
    while (__atomic_exchange_n(&g_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(20000);
}
static void unlock(void) { __atomic_store_n(&g_lock, 0, __ATOMIC_RELEASE); }

/* (no formatting: newlib's needs the thread's libounce state too. hs_logf
 * formats only when a log was given.) */
static void fail(const char* text) {
    size_t n = 0;
    for (; text[n] && n + 1 < sizeof(g_error); n++) g_error[n] = text[n];
    g_error[n] = 0;
    hs_logf("usbms: %s", text);
}

static void wr32be(u8* p, u32 v) { p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = v; }
static u32 rd32be(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u32 rd32le(const u8* p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u64 rd64le(const u8* p) { return rd32le(p) | (u64)rd32le(p + 4) << 32; }

/* One command: CBW, data in (urbs x urb_size, or a single URB of len for
 * small replies), CSW. out gets take bytes of the len read, from skip on
 * (what a command reads beyond them stays in the endpoint's buffer).
 * Returns the CSW status (0 good, 1 failed), or -1 for a transport
 * failure. */
static int command_part(const u8* cdb, u8 cdb_len, u32 len, u32 skip, u32 take, void* out) {
    u8 cbw[HS_CBW_LEN] = {0};
    const u32 tag = g_tag++;
    cbw[0] = 0x55, cbw[1] = 0x53, cbw[2] = 0x42, cbw[3] = 0x43;
    memcpy(cbw + 4, &tag, 4);
    memcpy(cbw + 8, &len, 4);
    cbw[12] = len ? 0x80 : 0;   /* data in, or none: this library never sends data */
    cbw[13] = 0;
    cbw[14] = cdb_len;
    memcpy(cbw + 15, cdb, cdb_len);
    if (hs_send(cbw, sizeof(cbw))) return -1;
    if (len) {
        u32 got = 0;
        const u32 urb = g_info.urb_size;
        int rc;
        if (len <= HS_PAGE) rc = hs_receive(len, 1, &got);
        else if (len % urb == 0 && len / urb <= g_info.urbs) rc = hs_receive(urb, len / urb, &got);
        else return -1;
        if (rc || got != len || skip > len || take > len - skip) return -1;
        memcpy(out, hs_in_data() + skip, take);
    }
    u8 csw[HS_CSW_LEN];
    if (hs_receive_csw(csw)) return -1;
    if (rd32le(csw) != CSW_SIGNATURE || rd32le(csw + 4) != tag || csw[12] > 1) {
        fail("bad CSW (phase error)");
        return -1;
    }
    g_info.commands++;
    return csw[12];
}

static int command(const u8* cdb, u8 cdb_len, u32 len, void* out) {
    return command_part(cdb, cdb_len, len, 0, len, out);
}

static int request_sense(void) {
    const u8 cdb[6] = {0x03, 0, 0, 0, 18, 0};
    u8 sense[18];
    const int rc = command(cdb, 6, 18, sense);
    if (rc == 0) hs_logf("usbms: sense key=%x asc=%02x ascq=%02x", sense[2] & 15, sense[12], sense[13]);
    return rc;
}

/* take bytes into out, from skip bytes after block lba's start: blocks that
 * follow one another on the drive, in commands of at most urbs x urb_size.
 * A data phase is whole URBs (or one of a page at most), so a command reads
 * on to the next whole URB when the bytes wanted end before it: one command
 * with some bytes unused costs far less than several small ones. Only at
 * the drive's very end, where there is nothing to read on into, the tail
 * goes a page at a time. */
static int read_bytes(u64 lba, u32 skip, u32 take, u8* out) {
    const u32 bs = g_info.block_size, urb = g_info.urb_size;
    const u32 most = urb * g_info.urbs;
    if (!bs || !most) return -1;
    lba += skip / bs, skip %= bs;
    while (take) {
        const u64 want = (u64)skip + take;   /* from lba's start */
        u32 bytes;                           /* this command's data phase */
        if (want >= most) {
            bytes = most;
        } else {
            bytes = (u32)((want + bs - 1) / bs * bs);
            if (bytes > HS_PAGE && bytes % urb) {
                const u32 up = (bytes + urb - 1) / urb * urb;
                if (lba + up / bs <= g_info.block_count) {
                    bytes = up;
                } else {
                    bytes = bytes / urb * urb;
                    if (!bytes) bytes = HS_PAGE;
                }
            }
        }
        if (lba + bytes / bs > g_info.block_count) {
            fail("a read past the drive's end");
            return -1;
        }
        const u32 n = bytes / bs;
        const u32 part = take < bytes - skip ? take : bytes - skip;
        u8 cdb[16] = {0};
        u8 cdb_len = 10;
        if (g_read16) {
            cdb[0] = 0x88, cdb_len = 16;
            wr32be(cdb + 2, (u32)(lba >> 32)), wr32be(cdb + 6, (u32)lba);
            wr32be(cdb + 10, n);
        } else {
            cdb[0] = 0x28;
            wr32be(cdb + 2, (u32)lba);
            cdb[7] = (u8)(n >> 8), cdb[8] = (u8)n;
        }
        int rc = command_part(cdb, cdb_len, bytes, skip, part, out);
        if (rc == 1) {   /* once more after the drive said why */
            request_sense();
            rc = command_part(cdb, cdb_len, bytes, skip, part, out);
        }
        if (rc) {
            fail(rc < 0 ? "USB transfer failed" : "the drive refused a read");
            return -1;
        }
        g_info.bytes_read += bytes;
        lba += n, out += part, take -= part, skip = 0;
    }
    return 0;
}

/* count blocks at lba into out. */
static int read_blocks(u64 lba, u32 count, u8* out) {
    const u32 bs = g_info.block_size;
    while (count) {
        const u32 n = count < 0x100000 ? count : 0x100000;   /* (bytes in a u32) */
        if (read_bytes(lba, 0, n * bs, out)) return -1;
        lba += n, count -= n, out += (size_t)n * bs;
    }
    return 0;
}

/* ---- FatFs's disk ---- */

DSTATUS disk_initialize(BYTE pdrv) { return pdrv == 0 && g_ready ? 0 : STA_NOINIT; }
DSTATUS disk_status(BYTE pdrv) { return pdrv == 0 && g_ready ? STA_PROTECT : STA_NOINIT; }

DRESULT disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count) {
    if (pdrv || !g_ready) return RES_NOTRDY;
    const u64 lba = (u64)sector + g_info.partition_lba;
    if (lba + count > g_info.block_count) return RES_PARERR;
    return read_blocks(lba, count, buff) ? RES_ERROR : RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
    (void)pdrv, (void)buff, (void)sector, (void)count;
    return RES_WRPRT;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void* buff) {
    if (pdrv || !g_ready) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC: return RES_OK;
    case GET_SECTOR_SIZE: *(WORD*)buff = (WORD)g_info.block_size; return RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t*)buff = g_info.block_count - g_info.partition_lba; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD*)buff = 1; return RES_OK;
    default: return RES_PARERR;
    }
}

/* ---- API ---- */

int usbms_open(UsbmsOpenService open_service, UsbmsLog log, u32 wait_ms) {
    lock();
    hs_set_log(log);
    const int rc = hs_open(open_service, wait_ms);
    if (rc) fail("usb:hs could not be opened");
    unlock();
    return rc;
}

void usbms_set_log(UsbmsLog log) {
    lock();
    hs_set_log(log);
    unlock();
}

static bool form_ok(u32 urb_size, u32 urbs) {
    return (urb_size == 0x1000 || urb_size == 0x2000 || urb_size == 0x4000 ||
            urb_size == 0x8000 || urb_size == 0x10000) &&
           urbs >= 1 && urbs <= HS_MAX_URB;
}

int usbms_attach(u32 urb_size, u32 urbs) {
    if (!form_ok(urb_size, urbs)) return -1;
    lock();
    int result = -1;
    HsDrive d;
    memset(&g_info, 0, sizeof(g_info));
    g_read16 = false;
    g_bound_data = urb_size * urbs;
    if (hs_attach(g_bound_data, &d)) {
        fail("no USB drive (or it could not be taken)");
        goto out;
    }
    g_info.vid = d.vid, g_info.pid = d.pid, g_info.speed = d.speed;
    g_info.in_max_packet = d.in_mps;
    g_info.urb_size = urb_size, g_info.urbs = urbs;

    u8 inquiry[36];
    const u8 cdb_inquiry[6] = {0x12, 0, 0, 0, 36, 0};
    if (command(cdb_inquiry, 6, 36, inquiry) != 0) {
        fail("INQUIRY failed");
        goto out;
    }
    memcpy(g_info.vendor, inquiry + 8, 8);
    memcpy(g_info.product, inquiry + 16, 16);
    /* A drive may need a moment after power-up. */
    const u8 cdb_ready[6] = {0x00, 0, 0, 0, 0, 0};
    int ready = -1;
    for (int i = 0; i < 20 && ready != 0; i++) {
        ready = command(cdb_ready, 6, 0, NULL);
        if (ready < 0) break;
        if (ready) request_sense(), svcSleepThread(250000000ull);
    }
    if (ready != 0) {
        fail("the drive did not become ready");
        goto out;
    }
    u8 capacity[8];
    const u8 cdb_capacity[10] = {0x25, 0};
    if (command(cdb_capacity, 10, 8, capacity) != 0) {
        fail("READ CAPACITY failed");
        goto out;
    }
    const u32 last = rd32be(capacity);
    g_info.block_size = rd32be(capacity + 4);
    g_info.block_count = (u64)last + 1;
    if (last == 0xffffffffu) {
        /* 2^32 blocks or more: READ CAPACITY(16) says how many, and READ(16) reaches them */
        u8 big[32];
        const u8 cdb_big[16] = {0x9e, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, sizeof(big), 0, 0};
        const int rc = command(cdb_big, 16, sizeof(big), big);
        if (rc == 0) {
            g_info.block_count = ((u64)rd32be(big) << 32 | rd32be(big + 4)) + 1;
            g_info.block_size = rd32be(big + 8);
            g_info.read16 = 1;
            g_read16 = true;
        } else {
            if (rc == 1) request_sense();
            g_info.block_count = 0xffffffffu;
            hs_logf("usbms: READ CAPACITY(16) failed: only the first 2^32 blocks can be read");
        }
    }
    if (g_info.block_size != 512 && g_info.block_size != 4096) {
        fail("unsupported block size");
        goto out;
    }
    hs_logf("usbms: %.8s %.16s, %llu blocks of %u, reads of %ux%u%s",
            g_info.vendor, g_info.product, (unsigned long long)g_info.block_count, g_info.block_size,
            urbs, urb_size, g_read16 ? ", READ(16)" : "");
    g_ready = true;
    result = 0;
out:
    if (result) hs_detach();
    unlock();
    return result;
}

int usbms_set_transfer(u32 urb_size, u32 urbs) {
    if (!form_ok(urb_size, urbs) || urb_size * urbs > g_bound_data) return -1;
    lock();
    g_info.urb_size = urb_size, g_info.urbs = urbs;
    unlock();
    return 0;
}

static bool is_boot_sector(const u8* b) {
    if (b[510] != 0x55 || b[511] != 0xaa) return memcmp(b + 3, "EXFAT   ", 8) == 0;
    return memcmp(b + 3, "EXFAT   ", 8) == 0 || memcmp(b + 0x36, "FAT", 3) == 0 ||
           memcmp(b + 0x52, "FAT32", 5) == 0;
}

/* The volume's first block: the disk itself, the first FAT/exFAT partition
 * of an MBR, or the first partition of a GPT. */
static int find_partition(u64* lba) {
    const u32 bs = g_info.block_size;
    u8* b = malloc(bs * 2 > 0x2000 ? bs * 2 : 0x2000);
    if (!b) return -1;
    int rc = -1;
    if (read_blocks(0, 1, b)) goto out;
    if (is_boot_sector(b)) {
        *lba = 0, rc = 0;
        goto out;
    }
    if (b[510] != 0x55 || b[511] != 0xaa) goto out;
    for (int i = 0; i < 4; i++) {
        const u8* e = b + 446 + 16 * i;
        const u8 type = e[4];
        const u32 start = rd32le(e + 8);
        if (type == 0xee) {   /* GPT */
            if (read_blocks(1, 1, b)) goto out;
            if (memcmp(b, "EFI PART", 8)) goto out;
            const u64 entries = rd64le(b + 72);
            const u32 count = rd32le(b + 80), size = rd32le(b + 84);
            if (size < 128 || size > bs) goto out;
            for (u32 k = 0; k < count && k < 128; k++) {
                const u64 at = entries * bs + (u64)k * size;
                if (read_blocks(at / bs, 1, b)) goto out;
                const u8* g = b + at % bs;
                static const u8 zero[16];
                if (!memcmp(g, zero, 16)) continue;
                *lba = rd64le(g + 32), rc = 0;
                goto out;
            }
            goto out;
        }
        if (start && (type == 0x07 || type == 0x0b || type == 0x0c || type == 0x0e ||
                      type == 0x06 || type == 0x04 || type == 0x01)) {
            *lba = start, rc = 0;
            goto out;
        }
    }
out:
    free(b);
    return rc;
}

int usbms_mount(void) {
    lock();
    int result = -1;
    u64 lba = 0;
    if (!g_ready) {
        fail("no drive attached");
    } else if (find_partition(&lba)) {
        fail("no FAT32 or exFAT partition found");
    } else {
        g_info.partition_lba = lba;
        const FRESULT fr = f_mount(&g_fs, "", 1);
        if (fr != FR_OK) {
            char text[64];
            snprintf(text, sizeof(text), "mount failed (FatFs %d)", fr);
            fail(text);
        } else {
            g_info.fs_type = g_fs.fs_type;
            g_mounted = true;
            result = 0;
            hs_logf("usbms: mounted at block %llu, type %u", (unsigned long long)lba, g_fs.fs_type);
        }
    }
    unlock();
    return result;
}

void usbms_close(void) {
    lock();
    if (g_mounted) f_unmount("");
    g_mounted = false, g_ready = false;
    hs_close();
    unlock();
}

const UsbmsInfo* usbms_info(void) { return &g_info; }
const char* usbms_error(void) { return g_error; }

int usbms_read_blocks(u64 lba, u32 count, void* out) {
    lock();
    const int rc = g_ready ? read_blocks(lba, count, out) : -1;
    unlock();
    return rc;
}

/* Where the file's bytes are on the drive, run by run, so that a read goes
 * straight to the drive in whole commands (FatFs reads a file one cluster
 * at a time). From the cluster link map (FAT32), or the single run of an
 * exFAT file that is contiguous; any other file is left to FatFs. */
static void map_extents(UsbmsFile* f) {
    const u64 cluster = (u64)g_fs.csize * g_info.block_size;
    if (!cluster || !f->size) return;
    DWORD one[3];
    const DWORD* table;
    if (f->link_map) {
        table = f->link_map + 1;
    } else if (g_fs.fs_type == FS_EXFAT && f->fil.obj.stat == 2) {
        const u64 clusters = (f->size + cluster - 1) / cluster;
        if (clusters > 0xffffffffull) return;
        one[0] = (DWORD)clusters, one[1] = f->fil.obj.sclust, one[2] = 0;
        table = one;
    } else {
        return;
    }
    u32 runs = 0;
    while (table[2 * runs]) runs++;
    if (!runs) return;
    Extent* e = malloc(runs * sizeof(Extent));
    if (!e) return;
    u64 start = 0;
    for (u32 k = 0; k < runs; k++) {
        const u64 clusters = table[2 * k], first = table[2 * k + 1];
        const u64 lba = g_info.partition_lba + g_fs.database + (first - 2) * g_fs.csize;
        if (first < 2 || first + clusters > g_fs.n_fatent ||
            lba + clusters * g_fs.csize > g_info.block_count) {
            free(e);
            return;
        }
        e[k].start = start, e[k].bytes = clusters * cluster, e[k].lba = lba;
        start += e[k].bytes;
    }
    if (start < f->size) {
        free(e);
        return;
    }
    f->extent = e, f->extents = runs, f->at = 0;
    hs_logf("usbms: a file of %u run%s (clusters of %u KiB): read straight from the drive",
            runs, runs == 1 ? "" : "s", (u32)(cluster >> 10));
}

/* size bytes at offset of a file whose runs are known. */
static int read_direct(UsbmsFile* f, u64 offset, u8* out, size_t size) {
    const u32 bs = g_info.block_size;
    while (size) {
        u32 k = f->at;
        if (k >= f->extents || offset < f->extent[k].start) k = 0;
        while (k < f->extents && offset >= f->extent[k].start + f->extent[k].bytes) k++;
        if (k >= f->extents) return -1;
        f->at = k;
        const Extent* e = &f->extent[k];
        const u64 inside = offset - e->start, left = e->bytes - inside;
        u32 n = size < 0x40000000 ? (u32)size : 0x40000000;
        if (n > left) n = (u32)left;
        if (read_bytes(e->lba + inside / bs, (u32)(inside % bs), n, out)) return -1;
        out += n, offset += n, size -= n;
    }
    return 0;
}

UsbmsFile* usbms_file_open(const char* path, u64* size) {
    lock();
    UsbmsFile* f = NULL;
    if (!g_mounted) goto out;
    f = calloc(1, sizeof(*f));
    if (!f) goto out;
    const FRESULT fr = f_open(&f->fil, path, FA_READ);
    if (fr != FR_OK) {
        char text[64];
        snprintf(text, sizeof(text), "cannot open the file (FatFs %d)", fr);
        fail(text);
        free(f), f = NULL;
        goto out;
    }
    f->size = f_size(&f->fil);
    if (size) *size = f->size;
    /* A cluster link map makes a seek in a big FAT32 file cheap. exFAT's
     * contiguous files need none. */
    if (g_fs.fs_type != FS_EXFAT) {
        DWORD want = 4096;
        for (int tries = 0; tries < 4 && !f->link_map; tries++) {
            f->link_map = malloc(want * sizeof(DWORD));
            if (!f->link_map) break;
            f->link_map[0] = want;
            f->fil.cltbl = f->link_map;
            const FRESULT lm = f_lseek(&f->fil, CREATE_LINKMAP);
            if (lm == FR_OK) break;
            f->fil.cltbl = NULL;
            want = f->link_map[0];   /* the size it needs */
            free(f->link_map), f->link_map = NULL;
            if (lm != FR_NOT_ENOUGH_CORE || want > (1u << 22)) break;
        }
    }
    map_extents(f);
out:
    unlock();
    return f;
}

int usbms_file_read(UsbmsFile* f, u64 offset, void* out, size_t size) {
    if (!f || offset > f->size || size > f->size - offset) return -1;
    lock();
    int rc = -1;
    UINT got = 0;
    if (g_mounted && f->extent)
        rc = read_direct(f, offset, out, size);
    else if (g_mounted && f_lseek(&f->fil, (FSIZE_t)offset) == FR_OK &&
             f_read(&f->fil, out, (UINT)size, &got) == FR_OK && got == size)
        rc = 0;
    unlock();
    return rc;
}

void usbms_file_close(UsbmsFile* f) {
    if (!f) return;
    lock();
    if (g_mounted) f_close(&f->fil);
    free(f->link_map);
    free(f->extent);
    free(f);
    unlock();
}

#define MAX_PARTS 64

struct UsbmsImage {
    u32 count;          /* files open: 1 for an image in one file */
    bool in_parts;
    u64 total;
    u64 start[MAX_PARTS];
    u64 size[MAX_PARTS];
    UsbmsFile* file[MAX_PARTS];
};

UsbmsImage* usbms_image_open(const char* path, u64* size) {
    UsbmsImage* image = calloc(1, sizeof(*image));
    if (!image) return NULL;
    FILINFO info;
    lock();
    const bool folder = g_mounted && f_stat(path, &info) == FR_OK && (info.fattrib & AM_DIR);
    unlock();
    image->in_parts = folder;
    for (u32 k = 0; k < (folder ? MAX_PARTS : 1); k++) {
        char part[300];
        if (folder) snprintf(part, sizeof(part), "%s/%02u", path, k);
        else snprintf(part, sizeof(part), "%s", path);
        if (folder) {   /* the parts end at the first name that is not there */
            lock();
            const bool there = f_stat(part, &info) == FR_OK && !(info.fattrib & AM_DIR);
            unlock();
            if (!there) break;
        }
        u64 n = 0;
        UsbmsFile* f = usbms_file_open(part, &n);
        if (!f || !n) {
            usbms_file_close(f);
            usbms_image_close(image);
            return NULL;
        }
        image->file[k] = f;
        image->start[k] = image->total;
        image->size[k] = n;
        image->total += n;
        image->count = k + 1;
    }
    if (!image->count) {
        fail("the image folder has no part 00");
        free(image);
        return NULL;
    }
    if (size) *size = image->total;
    return image;
}

int usbms_image_read(UsbmsImage* image, u64 offset, void* out, size_t size) {
    if (!image || offset > image->total || size > image->total - offset) return -1;
    u8* to = out;
    u32 k = 0;
    while (size) {
        while (k + 1 < image->count && offset >= image->start[k] + image->size[k]) k++;
        const u64 inside = offset - image->start[k];
        const u64 left = image->size[k] - inside;
        const size_t n = size < left ? size : (size_t)left;
        if (usbms_file_read(image->file[k], inside, to, n)) return -1;
        to += n, offset += n, size -= n;
    }
    return 0;
}

void usbms_image_close(UsbmsImage* image) {
    if (!image) return;
    for (u32 k = 0; k < MAX_PARTS; k++) usbms_file_close(image->file[k]);
    free(image);
}

u32 usbms_image_parts(const UsbmsImage* image) {
    return image && image->in_parts ? image->count : 0;
}

int usbms_list(const char* path,
               void (*each)(const char* name, int is_dir, u64 size, void* context),
               void* context) {
    lock();
    int count = -1;
    DIR dir;
    if (g_mounted && f_opendir(&dir, path) == FR_OK) {
        count = 0;
        FILINFO info;
        while (f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
            if (each) each(info.fname, (info.fattrib & AM_DIR) != 0, info.fsize, context);
            count++;
        }
        f_closedir(&dir);
    }
    unlock();
    return count;
}
