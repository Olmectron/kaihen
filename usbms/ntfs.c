/* SPDX-License-Identifier: GPL-2.0-only
 * A read-only NTFS reader for usbms (ntfs.h). Written from the on-disk format
 * as the Linux-NTFS project documented it; no code of another NTFS driver is
 * used.
 */
#include "ntfs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NO_LCN UINT64_MAX
#define ATTR_ATTRIBUTE_LIST 0x20
#define ATTR_FILE_NAME 0x30
#define ATTR_VOLUME_NAME 0x60
#define ATTR_VOLUME_INFORMATION 0x70
#define ATTR_DATA 0x80
#define ATTR_INDEX_ROOT 0x90
#define ATTR_INDEX_ALLOCATION 0xA0
#define ATTR_BITMAP 0xB0
#define ATTR_END 0xFFFFFFFFu
#define FLAG_COMPRESSED 0x0001
#define FLAG_ENCRYPTED 0x4000
#define MFT_REF(x) ((x) & 0xFFFFFFFFFFFFull)
/// Values read whole into memory (attribute lists, bitmaps, index roots) are at most this large.
#define VALUE_MAX (16u << 20)

typedef struct {
    uint64_t vcn, lcn, len;  // lcn NO_LCN: a sparse run (zeros)
} Run;

typedef struct {
    int found, resident;
    uint8_t* value;  // resident
    Run* runs;       // non-resident
    unsigned count, cap;
    uint64_t size, init_size;
    uint16_t flags;
} Attr;

typedef struct {
    NtfsReadBlocks read;
    void* context;
    uint32_t block;
    uint64_t blocks;
    uint8_t* bounce;  // one block
} Dev;

struct Ntfs {
    Dev dev;
    uint64_t base;  // the volume's first byte on the drive
    uint64_t clusters;
    NtfsInfo info;
    Attr mft;  // $MFT's $DATA
    char error[200];
};

struct NtfsFile {
    Ntfs* fs;
    Attr data;
};

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t* p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static void fail(Ntfs* fs, const char* format, ...) __attribute__((format(printf, 2, 3)));
static void fail(Ntfs* fs, const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(fs->error, sizeof fs->error, format, args);
    va_end(args);
}

const char* ntfs_error(const Ntfs* fs) { return fs->error; }

/// A fixed text (no formatting: the read path runs on threads that libounce didn't make, where newlib's formatting can't).
static void fail_text(Ntfs* fs, const char* text) {
    size_t n = 0;
    for (; text[n] && n + 1 < sizeof fs->error; n++) fs->error[n] = text[n];
    fs->error[n] = 0;
}

//-----------------------------------------------------------------------------
// The drive
//-----------------------------------------------------------------------------

/// Reads bytes at a byte offset of the drive: whole blocks straight into out, the edges through one block.
static int dev_read(Dev* d, uint64_t at, size_t size, void* out) {
    uint8_t* o = out;
    while (size) {
        const uint64_t lba = at / d->block;
        const uint32_t in = (uint32_t)(at % d->block);
        if (in || size < d->block) {
            if (lba >= d->blocks || d->read(d->context, lba, 1, d->bounce)) return -1;
            const size_t take = size < d->block - in ? size : d->block - in;
            memcpy(o, d->bounce + in, take);
            o += take, at += take, size -= take;
        } else {
            uint64_t n = size / d->block;
            if (n > 0x4000) n = 0x4000;
            if (lba + n > d->blocks || d->read(d->context, lba, (uint32_t)n, o)) return -1;
            o += n * d->block, at += n * d->block, size -= (size_t)(n * d->block);
        }
    }
    return 0;
}

static int is_ntfs_boot(const uint8_t* b) { return !memcmp(b + 3, "NTFS    ", 8) && b[510] == 0x55 && b[511] == 0xAA; }

int ntfs_find_volume(NtfsReadBlocks read, void* context, uint32_t block_size, uint64_t block_count, uint64_t* volume_lba,
                     char* err, size_t len) {
    if (block_size < 512 || block_size > 65536 || (block_size & (block_size - 1))) return snprintf(err, len, "block size %u", block_size), -1;
    uint8_t* b = malloc(block_size * 2u);
    if (!b) return snprintf(err, len, "out of memory"), -1;
    Dev d = {read, context, block_size, block_count, b + block_size};
    uint8_t sector[512];
    int rc = -1;
    snprintf(err, len, "no NTFS volume on the drive (whole disk, MBR or GPT)");
    if (dev_read(&d, 0, 512, sector)) {
        snprintf(err, len, "block 0 can't be read");
    } else if (is_ntfs_boot(sector)) {
        *volume_lba = 0, rc = 0;
    } else if (sector[510] == 0x55 && sector[511] == 0xAA) {
        int gpt = 0;
        for (int i = 0; i < 4 && rc; i++) {
            const uint8_t* e = sector + 0x1BE + 16 * i;
            const uint32_t start = rd32(e + 8);
            if (e[4] == 0xEE) gpt = 1;
            uint8_t boot[512];
            if (e[4] && e[4] != 0xEE && start && !dev_read(&d, (uint64_t)start * block_size, 512, boot) && is_ntfs_boot(boot))
                *volume_lba = start, rc = 0;
        }
        uint8_t header[512];
        if (rc && gpt && !dev_read(&d, block_size, 512, header) && !memcmp(header, "EFI PART", 8)) {
            const uint64_t entries = rd64(header + 0x48);
            const uint32_t count = rd32(header + 0x50), size = rd32(header + 0x54);
            uint8_t e[128];
            for (uint32_t i = 0; i < count && i < 256 && rc && size >= 0x38 && size <= sizeof e; i++) {
                if (dev_read(&d, entries * block_size + (uint64_t)i * size, size, e)) break;
                static const uint8_t zero[16];
                const uint64_t first = rd64(e + 0x20);
                uint8_t boot[512];
                if (memcmp(e, zero, 16) && first && !dev_read(&d, first * block_size, 512, boot) && is_ntfs_boot(boot))
                    *volume_lba = first, rc = 0;
            }
        }
    }
    free(b);
    return rc;
}

//-----------------------------------------------------------------------------
// Runs and attributes
//-----------------------------------------------------------------------------

static void attr_free(Attr* a) {
    free(a->value);
    free(a->runs);
    memset(a, 0, sizeof *a);
}

static int runs_add(Attr* a, uint64_t vcn, uint64_t lcn, uint64_t len) {
    if (a->count == a->cap) {
        const unsigned cap = a->cap ? a->cap * 2 : 16;
        Run* runs = realloc(a->runs, cap * sizeof *runs);
        if (!runs) return -1;
        a->runs = runs, a->cap = cap;
    }
    a->runs[a->count++] = (Run){vcn, lcn, len};
    return 0;
}

/// The mapping pairs of one extent, starting at vcn.
static int runs_decode(Ntfs* fs, Attr* a, const uint8_t* p, const uint8_t* end, uint64_t vcn) {
    uint64_t lcn = 0;
    while (p < end && *p) {
        const unsigned lsize = *p & 15, osize = *p >> 4;
        p++;
        if (!lsize || lsize > 8 || osize > 8 || p + lsize + osize > end) return fail(fs, "a damaged run list"), -1;
        uint64_t len = 0;
        for (unsigned i = 0; i < lsize; i++) len |= (uint64_t)p[i] << (8 * i);
        p += lsize;
        if (!len || len > fs->clusters) return fail(fs, "a damaged run list"), -1;
        if (osize) {
            uint64_t delta = 0;
            for (unsigned i = 0; i < osize; i++) delta |= (uint64_t)p[i] << (8 * i);
            if (osize < 8 && (p[osize - 1] & 0x80)) delta |= ~0ull << (8 * osize);
            p += osize;
            lcn += delta;
            if (lcn >= fs->clusters || len > fs->clusters - lcn) return fail(fs, "a run outside the volume"), -1;
            if (runs_add(a, vcn, lcn, len)) return fail(fs, "out of memory"), -1;
        } else if (runs_add(a, vcn, NO_LCN, len)) {
            return fail(fs, "out of memory"), -1;
        }
        vcn += len;
    }
    return 0;
}

static void runs_sort(Attr* a) {
    for (unsigned i = 1; i < a->count; i++)
        for (unsigned k = i; k > 0 && a->runs[k - 1].vcn > a->runs[k].vcn; k--) {
            const Run t = a->runs[k];
            a->runs[k] = a->runs[k - 1], a->runs[k - 1] = t;
        }
}

/// Reads a non-resident attribute's bytes, run by run: each contiguous piece is one read of the drive.
static int runs_read(Ntfs* fs, const Attr* a, uint64_t offset, size_t size, void* out) {
    const uint64_t cluster = fs->info.cluster_size;
    uint8_t* o = out;
    unsigned hint = 0;
    while (size) {
        const uint64_t vcn = offset / cluster;
        unsigned k = hint < a->count && a->runs[hint].vcn <= vcn ? hint : 0;
        while (k < a->count && !(vcn >= a->runs[k].vcn && vcn < a->runs[k].vcn + a->runs[k].len)) k++;
        if (k == a->count) return fail_text(fs, "a read past the file's runs"), -1;
        hint = k;
        const Run* r = &a->runs[k];
        const uint64_t in_run = (vcn - r->vcn) * cluster + offset % cluster;
        const uint64_t avail = r->len * cluster - in_run;
        const size_t take = size < avail ? size : (size_t)avail;
        if (r->lcn == NO_LCN) memset(o, 0, take);
        else if (dev_read(&fs->dev, fs->base + r->lcn * cluster + in_run, take, o)) return fail_text(fs, "the drive failed a read"), -1;
        o += take, offset += take, size -= take;
    }
    return 0;
}

static int fixups(uint8_t* b, uint32_t size) {
    const uint16_t at = rd16(b + 4), count = rd16(b + 6);
    if (count < 2 || (uint32_t)at + 2u * count > size || (uint32_t)(count - 1) * 512u > size) return -1;
    const uint16_t usn = rd16(b + at);
    for (uint32_t i = 1; i < count; i++) {
        const uint32_t pos = i * 512 - 2;
        if (rd16(b + pos) != usn) return -1;
        memcpy(b + pos, b + at + 2 * i, 2);
    }
    return 0;
}

static int mft_read(Ntfs* fs, uint64_t n, uint8_t* rec) {
    const uint32_t size = fs->info.record_size;
    if (n >= fs->mft.size / size) return fail(fs, "MFT record %llu is outside the MFT", (unsigned long long)n), -1;
    if (runs_read(fs, &fs->mft, n * size, size, rec)) return -1;
    if (memcmp(rec, "FILE", 4) || fixups(rec, size)) return fail(fs, "MFT record %llu is damaged", (unsigned long long)n), -1;
    if (!(rd16(rec + 0x16) & 1)) return fail(fs, "MFT record %llu is not in use", (unsigned long long)n), -1;
    return 0;
}

/// The next attribute of a record at *at, or NULL at the end (or when the record is damaged).
static const uint8_t* next_attr(const uint8_t* rec, uint32_t record_size, uint32_t* at, uint32_t* len) {
    uint32_t used = rd32(rec + 0x18);
    if (used > record_size) used = record_size;
    if (!*at) *at = rd16(rec + 0x14);
    if (*at + 16 > used) return NULL;
    const uint8_t* a = rec + *at;
    if (rd32(a) == ATTR_END) return NULL;
    *len = rd32(a + 4);
    if (*len < 0x18 || *at + *len > used) return NULL;
    *at += *len;
    return a;
}

/// Whether a UTF-16 name is the ASCII name given.
static int name_is(const uint8_t* name16, unsigned units, const char* name) {
    if (strlen(name) != units) return 0;
    for (unsigned i = 0; i < units; i++)
        if (rd16(name16 + 2 * i) != (uint8_t)name[i]) return 0;
    return 1;
}

static int attr_matches(const uint8_t* a, uint32_t len, uint32_t type, const char* name) {
    const unsigned units = a[9];
    const uint16_t at = rd16(a + 0x0A);
    return rd32(a) == type && (!units || at + 2u * units <= len) && name_is(a + at, units, name);
}

/// Takes one extent of an attribute into out.
static int take(Ntfs* fs, const uint8_t* a, uint32_t len, Attr* out) {
    out->flags |= rd16(a + 0x0C);
    if (!a[8]) {
        const uint32_t size = rd32(a + 0x10);
        const uint16_t at = rd16(a + 0x14);
        if ((uint64_t)at + size > len) return fail(fs, "a damaged attribute"), -1;
        free(out->value);
        if (!(out->value = malloc(size ? size : 1))) return fail(fs, "out of memory"), -1;
        memcpy(out->value, a + at, size);
        out->resident = 1, out->size = out->init_size = size, out->found = 1;
        return 0;
    }
    if (len < 0x40) return fail(fs, "a damaged attribute"), -1;
    const uint64_t start = rd64(a + 0x10);
    const uint16_t pairs = rd16(a + 0x20);
    if (pairs >= len) return fail(fs, "a damaged attribute"), -1;
    if (!start) out->size = rd64(a + 0x30), out->init_size = rd64(a + 0x38);
    out->found = 1;
    return runs_decode(fs, out, a + pairs, a + len, start);
}

/// An attribute's whole value in memory (resident or not), at most VALUE_MAX bytes.
static uint8_t* value_of(Ntfs* fs, const Attr* a, uint64_t* size) {
    if (a->size > VALUE_MAX) return fail(fs, "an attribute too large to read whole"), NULL;
    *size = a->size;
    uint8_t* v = malloc(a->size ? a->size : 1);
    if (!v) return fail(fs, "out of memory"), NULL;
    if (a->resident) memcpy(v, a->value, a->size);
    else if (runs_read(fs, a, 0, (size_t)a->size, v)) return free(v), NULL;
    return v;
}

/// Loads an attribute of an MFT record, with every extent an attribute list names. 0 when found.
static int load_attr(Ntfs* fs, uint64_t mft, uint32_t type, const char* name, Attr* out) {
    memset(out, 0, sizeof *out);
    const uint32_t size = fs->info.record_size;
    uint8_t* rec = malloc(size);
    uint8_t* other = malloc(size);
    int rc = -1;
    if (!rec || !other || mft_read(fs, mft, rec)) goto done;
    uint32_t at = 0, len = 0;
    const uint8_t* a;
    Attr list = {0};
    while ((a = next_attr(rec, size, &at, &len)))
        if (rd32(a) == ATTR_ATTRIBUTE_LIST && take(fs, a, len, &list)) goto done;
    if (!list.found) {
        at = 0;
        while ((a = next_attr(rec, size, &at, &len)))
            if (attr_matches(a, len, type, name) && take(fs, a, len, out)) goto done;
    } else {
        uint64_t list_size = 0;
        uint8_t* entries = value_of(fs, &list, &list_size);
        attr_free(&list);
        if (!entries) goto done;
        for (uint64_t e = 0; e + 0x1A <= list_size;) {
            const uint8_t* p = entries + e;
            const uint16_t elen = rd16(p + 4);
            if (elen < 0x1A || e + elen > list_size) break;
            const unsigned units = p[6];
            if (rd32(p) == type && p[7] + 2u * units <= elen && name_is(p + p[7], units, name)) {
                const uint64_t ref = MFT_REF(rd64(p + 0x10));
                const uint16_t id = rd16(p + 0x18);
                const uint8_t* where = rec;
                if (ref != mft) {
                    if (mft_read(fs, ref, other)) {
                        free(entries);
                        goto done;
                    }
                    where = other;
                }
                uint32_t at2 = 0, len2 = 0;
                const uint8_t* x;
                while ((x = next_attr(where, size, &at2, &len2)))
                    if (attr_matches(x, len2, type, name) && rd16(x + 0x0E) == id && take(fs, x, len2, out)) {
                        free(entries);
                        goto done;
                    }
            }
            e += elen;
        }
        free(entries);
    }
    if (out->found) runs_sort(out), rc = 0;
done:
    if (rc && !fs->error[0]) fail(fs, "MFT record %llu has no attribute 0x%x %s", (unsigned long long)mft, type, name);
    if (rc) attr_free(out);
    free(rec);
    free(other);
    return rc;
}

//-----------------------------------------------------------------------------
// Names and directories
//-----------------------------------------------------------------------------

static void utf16_to_utf8(const uint8_t* s, unsigned units, char* out, size_t cap) {
    size_t n = 0;
    for (unsigned i = 0; i < units && n + 5 < cap; i++) {
        uint32_t c = rd16(s + 2 * i);
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < units) {
            const uint32_t low = rd16(s + 2 * i + 2);
            if (low >= 0xDC00 && low < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00), i++;
        }
        if (c < 0x80) out[n++] = (char)c;
        else if (c < 0x800) out[n++] = (char)(0xC0 | c >> 6), out[n++] = (char)(0x80 | (c & 63));
        else if (c < 0x10000) out[n++] = (char)(0xE0 | c >> 12), out[n++] = (char)(0x80 | ((c >> 6) & 63)), out[n++] = (char)(0x80 | (c & 63));
        else
            out[n++] = (char)(0xF0 | c >> 18), out[n++] = (char)(0x80 | ((c >> 12) & 63)), out[n++] = (char)(0x80 | ((c >> 6) & 63)),
            out[n++] = (char)(0x80 | (c & 63));
    }
    out[n] = 0;
}

/// The entries of one index node. 1 when each asked to stop.
static int node_entries(const uint8_t* node, size_t room, uint64_t dir, int (*each)(void*, const NtfsEntry*), void* user) {
    if (room < 16) return 0;
    uint32_t at = rd32(node);
    uint32_t end = rd32(node + 4);
    if (end > room) end = (uint32_t)room;
    NtfsEntry entry;
    while (at + 0x10 <= end) {
        const uint8_t* e = node + at;
        const uint16_t elen = rd16(e + 8), klen = rd16(e + 10), flags = rd16(e + 12);
        if (elen < 0x10 || at + elen > end || (flags & 2)) break;
        if (klen >= 0x42 && 0x10u + klen <= elen) {
            const uint8_t* key = e + 0x10;
            const unsigned units = key[0x40], space = key[0x41];
            const uint64_t ref = MFT_REF(rd64(e));
            // (not the short DOS names, which repeat a long name; not the system files, records 0 to 23)
            if (0x42u + 2u * units <= klen && space != 2 && ref >= 24 && ref != dir) {
                utf16_to_utf8(key + 0x42, units, entry.name, sizeof entry.name);
                entry.mft = ref;
                entry.size = rd64(key + 0x30);
                entry.is_dir = (rd32(key + 0x38) & 0x10000000) != 0;
                const uint64_t changed = rd64(key + 0x10);  // (100 ns since 1601)
                entry.mtime = changed > 116444736000000000ull ? (int64_t)((changed - 116444736000000000ull) / 10000000) : 0;
                if (each(user, &entry)) return 1;
            }
        }
        at += elen;
    }
    return 0;
}

int ntfs_list(Ntfs* fs, uint64_t dir, int (*each)(void*, const NtfsEntry*), void* user) {
    Attr root, alloc, bitmap;
    if (load_attr(fs, dir, ATTR_INDEX_ROOT, "$I30", &root)) return -1;
    int rc = 0;
    if (!root.resident || root.size < 0x20) rc = -1, fail(fs, "a damaged directory index");
    else if (node_entries(root.value + 0x10, (size_t)root.size - 0x10, dir, each, user)) goto done;
    if (rc || load_attr(fs, dir, ATTR_INDEX_ALLOCATION, "$I30", &alloc)) goto done;  // (a small directory has no allocation)
    uint64_t bits_size = 0;
    uint8_t* bits = NULL;
    if (!load_attr(fs, dir, ATTR_BITMAP, "$I30", &bitmap)) {
        bits = value_of(fs, &bitmap, &bits_size);
        attr_free(&bitmap);
    }
    const uint32_t size = fs->info.index_size;
    uint8_t* block = malloc(size);
    if (!bits || !block) rc = -1, fail(fs, "the directory's index bitmap can't be read");
    // (bounded by the bitmap too: a damaged allocation size could otherwise mean billions of records)
    const uint64_t records = alloc.size / size < bits_size * 8 ? alloc.size / size : bits_size * 8;
    for (uint64_t i = 0; !rc && i < records; i++) {
        if (i / 8 >= bits_size || !(bits[i / 8] & (1u << (i % 8)))) continue;  // (an unused record may hold old entries)
        if (runs_read(fs, &alloc, i * size, size, block) || memcmp(block, "INDX", 4) || fixups(block, size)) {
            rc = -1;
            if (!fs->error[0]) fail(fs, "a damaged index record");
            break;
        }
        if (node_entries(block + 0x18, size - 0x18, dir, each, user)) break;
    }
    free(block);
    free(bits);
    attr_free(&alloc);
done:
    attr_free(&root);
    return rc;
}

typedef struct {
    const char* name;
    size_t len;
    NtfsEntry* out;
    int found;
} Find;

static int same_name(const char* a, size_t alen, const char* b) {
    if (strlen(b) != alen) return 0;
    for (size_t i = 0; i < alen; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return 1;
}

static int find_each(void* user, const NtfsEntry* e) {
    Find* f = user;
    if (!same_name(f->name, f->len, e->name)) return 0;
    *f->out = *e, f->found = 1;
    return 1;
}

int ntfs_lookup(Ntfs* fs, const char* path, NtfsEntry* out) {
    memset(out, 0, sizeof *out);
    out->mft = NTFS_ROOT, out->is_dir = 1;
    while (*path) {
        while (*path == '/') path++;
        if (!*path) break;
        const char* end = strchr(path, '/');
        const size_t len = end ? (size_t)(end - path) : strlen(path);
        if (!out->is_dir) return fail(fs, "not a directory: %.*s", (int)len, path), -1;
        Find f = {path, len, out, 0};
        const uint64_t dir = out->mft;
        if (ntfs_list(fs, dir, find_each, &f)) return -1;
        if (!f.found) return fail(fs, "not found: %.*s", (int)len, path), -1;
        path += len;
    }
    return 0;
}

//-----------------------------------------------------------------------------
// Files
//-----------------------------------------------------------------------------

NtfsFile* ntfs_open(Ntfs* fs, uint64_t mft, uint64_t* size, char* err, size_t len) {
    NtfsFile* f = calloc(1, sizeof *f);
    if (!f) return snprintf(err, len, "out of memory"), NULL;
    f->fs = fs;
    fs->error[0] = 0;
    if (load_attr(fs, mft, ATTR_DATA, "", &f->data)) {
        snprintf(err, len, "%s", fs->error);
        free(f);
        return NULL;
    }
    if (f->data.flags & (FLAG_COMPRESSED | FLAG_ENCRYPTED)) {
        snprintf(err, len, "the file is %s, which this reader doesn't read", f->data.flags & FLAG_ENCRYPTED ? "encrypted" : "compressed");
        ntfs_close(f);
        return NULL;
    }
    if (f->data.init_size > f->data.size) f->data.init_size = f->data.size;
    if (size) *size = f->data.size;
    return f;
}

int ntfs_read(NtfsFile* f, uint64_t offset, void* out, size_t size) {
    const Attr* a = &f->data;
    if (offset > a->size || size > a->size - offset) return fail_text(f->fs, "a read past the end of the file"), -1;
    if (a->resident) return memcpy(out, a->value + offset, size), 0;
    // (past the initialized size the file reads as zeros, as Windows reads it)
    size_t real = offset >= a->init_size ? 0 : (size_t)(a->init_size - offset < size ? a->init_size - offset : size);
    if (real && runs_read(f->fs, a, offset, real, out)) return -1;
    memset((uint8_t*)out + real, 0, size - real);
    return 0;
}

unsigned ntfs_file_runs(const NtfsFile* f) { return f->data.resident ? 0 : f->data.count; }

void ntfs_close(NtfsFile* f) {
    if (!f) return;
    attr_free(&f->data);
    free(f);
}

//-----------------------------------------------------------------------------
// The volume
//-----------------------------------------------------------------------------

static uint32_t record_bytes(int8_t value, uint32_t cluster) { return value > 0 ? (uint32_t)value * cluster : 1u << -value; }

Ntfs* ntfs_mount(NtfsReadBlocks read, void* context, uint32_t block_size, uint64_t block_count, uint64_t volume_lba,
                 char* err, size_t len) {
    Ntfs* fs = calloc(1, sizeof *fs);
    uint8_t* bounce = malloc(block_size);
    if (!fs || !bounce) {
        free(fs), free(bounce);
        return snprintf(err, len, "out of memory"), NULL;
    }
    fs->dev = (Dev){read, context, block_size, block_count, bounce};
    fs->base = volume_lba * block_size;
    NtfsInfo* info = &fs->info;
    info->volume_lba = volume_lba;
    uint8_t boot[512];
    if (dev_read(&fs->dev, fs->base, 512, boot) || !is_ntfs_boot(boot)) {
        snprintf(err, len, "no NTFS boot sector at block %llu", (unsigned long long)volume_lba);
        ntfs_unmount(fs);
        return NULL;
    }
    info->sector_size = rd16(boot + 0x0B);
    const uint8_t spc = boot[0x0D];
    const uint32_t sectors = spc <= 0x80 ? spc : 1u << (256 - spc);
    info->cluster_size = info->sector_size * sectors;
    info->record_size = record_bytes((int8_t)boot[0x40], info->cluster_size);
    info->index_size = record_bytes((int8_t)boot[0x44], info->cluster_size);
    info->total_bytes = rd64(boot + 0x28) * info->sector_size;
    const uint64_t mft_lcn = rd64(boot + 0x30);
    const uint32_t c = info->cluster_size, r = info->record_size, x = info->index_size;
    if (info->sector_size < 256 || info->sector_size > 4096 || (info->sector_size & (info->sector_size - 1)) || !c || (c & (c - 1)) ||
        c > (2u << 20) || r < 256 || r > 65536 || (r & (r - 1)) || x < 256 || x > 65536 || (x & (x - 1))) {
        snprintf(err, len, "the NTFS boot sector has sizes this reader doesn't know (sector %u, cluster %u, record %u, index %u)",
                 info->sector_size, c, r, x);
        ntfs_unmount(fs);
        return NULL;
    }
    fs->clusters = info->total_bytes / c;
    if (fs->base + info->total_bytes > block_count * (uint64_t)block_size)
        snprintf(fs->error, sizeof fs->error, "the volume is larger than the drive reports (beyond 2 TiB?): its end can't be read");
    if (mft_lcn >= fs->clusters) {
        snprintf(err, len, "the MFT is outside the volume");
        ntfs_unmount(fs);
        return NULL;
    }
    // $MFT's own record, at the start of the MFT, gives where the rest of the MFT is
    uint8_t* rec = malloc(r);
    uint32_t at = 0, alen = 0;
    const uint8_t* a;
    int ok = rec && !dev_read(&fs->dev, fs->base + mft_lcn * c, r, rec) && !memcmp(rec, "FILE", 4) && !fixups(rec, r);
    while (ok && (a = next_attr(rec, r, &at, &alen)))
        if (attr_matches(a, alen, ATTR_DATA, "") && a[8]) ok = !take(fs, a, alen, &fs->mft);
    free(rec);
    if (!ok || !fs->mft.found || !fs->mft.size) {
        snprintf(err, len, "the MFT's own record can't be read%s%s", fs->error[0] ? ": " : "", fs->error);
        ntfs_unmount(fs);
        return NULL;
    }
    runs_sort(&fs->mft);
    Attr whole;
    if (!load_attr(fs, 0, ATTR_DATA, "", &whole)) attr_free(&fs->mft), fs->mft = whole;  // (an MFT in more than one record)
    fs->error[0] = 0;

    Attr v;
    if (!load_attr(fs, 3, ATTR_VOLUME_NAME, "", &v)) {
        if (v.resident) utf16_to_utf8(v.value, (unsigned)(v.size / 2), info->label, sizeof info->label);
        attr_free(&v);
    }
    if (!load_attr(fs, 3, ATTR_VOLUME_INFORMATION, "", &v)) {
        if (v.resident && v.size >= 12) info->major = v.value[8], info->minor = v.value[9], info->dirty = (rd16(v.value + 10) & 1) != 0;
        attr_free(&v);
    }
    NtfsEntry hiber;
    if (!ntfs_lookup(fs, "/hiberfil.sys", &hiber)) {
        char e[8];
        NtfsFile* f = ntfs_open(fs, hiber.mft, NULL, e, sizeof e);
        uint8_t magic[4];
        if (f && f->data.size >= 4 && !ntfs_read(f, 0, magic, 4)) info->hibernated = !memcmp(magic, "hibr", 4) || !memcmp(magic, "HIBR", 4);
        ntfs_close(f);
    }
    fs->error[0] = 0;
    return fs;
}

void ntfs_unmount(Ntfs* fs) {
    if (!fs) return;
    attr_free(&fs->mft);
    free(fs->dev.bounce);
    free(fs);
}

const NtfsInfo* ntfs_info(const Ntfs* fs) { return &fs->info; }
