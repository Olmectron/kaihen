/* SPDX-License-Identifier: GPL-2.0-only
 * Host test of the NTFS reader (../ntfs.c) on images that ntfs-3g made
 * (make_images.sh): a whole-disk volume read with 512- and 4096-byte drive
 * blocks, MBR and GPT disks, and the reader on MFT records with random
 * damage, which must be refused without a crash.
 *   ntfs_test IMAGES_DIR
 */
#include "../ntfs.c"

#include <assert.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pattern.h"

typedef struct {
    const uint8_t* data;
    uint64_t size;
    uint32_t block;
    unsigned long long reads;
} Image;

static int read_image(void* context, uint64_t lba, uint32_t count, void* out) {
    Image* im = context;
    const uint64_t at = lba * im->block, size = (uint64_t)count * im->block;
    if (at > im->size || size > im->size - at) return -1;
    memcpy(out, im->data + at, size);
    im->reads++;
    return 0;
}

static uint8_t* load(const char* dir, const char* name, uint64_t* size) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    const int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    struct stat st;
    assert(fstat(fd, &st) == 0);
    uint8_t* data = malloc((size_t)st.st_size);
    assert(data);
    for (off_t at = 0; at < st.st_size;) {
        const ssize_t n = pread(fd, data + at, (size_t)(st.st_size - at), at);
        assert(n > 0);
        at += n;
    }
    close(fd);
    *size = (uint64_t)st.st_size;
    return data;
}

static Ntfs* mount_image(Image* im, uint64_t* lba) {
    char err[256];
    const uint64_t blocks = im->size / im->block;
    assert(ntfs_find_volume(read_image, im, im->block, blocks, lba, err, sizeof err) == 0);
    Ntfs* fs = ntfs_mount(read_image, im, im->block, blocks, *lba, err, sizeof err);
    if (!fs) fprintf(stderr, "mount: %s\n", err);
    assert(fs);
    return fs;
}

/// The file at path is size bytes of the pattern for seed (sparse: zeros but for the pattern at one place).
static void check_file(Ntfs* fs, const char* path, unsigned seed, uint64_t size, uint64_t pattern_at, uint64_t pattern_size) {
    NtfsEntry e;
    if (ntfs_lookup(fs, path, &e)) fprintf(stderr, "%s: %s\n", path, ntfs_error(fs));
    assert(ntfs_lookup(fs, path, &e) == 0 && !e.is_dir);
    char err[256];
    uint64_t got = 0;
    NtfsFile* f = ntfs_open(fs, e.mft, &got, err, sizeof err);
    if (!f) fprintf(stderr, "%s: %s\n", path, err);
    assert(f && got == size);
    static uint8_t buffer[1 << 20];
    // the whole file in pieces that don't line up with clusters
    for (uint64_t at = 0; at < size;) {
        const size_t n = size - at < 777777 ? (size_t)(size - at) : 777777;
        assert(ntfs_read(f, at, buffer, n) == 0);
        for (size_t i = 0; i < n; i++) {
            const uint64_t where = at + i;
            const uint8_t want = pattern_size == UINT64_MAX || (where >= pattern_at && where < pattern_at + pattern_size)
                                     ? pattern_byte(seed, where - (pattern_size == UINT64_MAX ? 0 : pattern_at))
                                     : 0;
            if (buffer[i] != want) fprintf(stderr, "%s: byte %llu is %u, not %u\n", path, (unsigned long long)where, buffer[i], want);
            assert(buffer[i] == want);
        }
        at += n;
    }
    // small reads at odd places
    for (uint64_t at = 1; size > 64 && at + 64 < size; at = at * 3 + 4093) {
        assert(ntfs_read(f, at, buffer, 64) == 0);
        if (pattern_size == UINT64_MAX)
            for (int i = 0; i < 64; i++) assert(buffer[i] == pattern_byte(seed, at + i));
    }
    assert(ntfs_read(f, size, buffer, 0) == 0);
    assert(ntfs_read(f, size - 1, buffer, 2) != 0);  // past the end
    ntfs_close(f);
}

typedef struct {
    unsigned count, files;
    int has[8];
} Listing;

static int list_each(void* user, const NtfsEntry* e) {
    Listing* l = user;
    static const char* const names[] = {"hello.txt", "games", "frag", "big.bin", "dir", "sparse.bin", "ção 日本.txt", "$MFT"};
    for (int i = 0; i < 8; i++)
        if (!strcmp(e->name, names[i])) l->has[i] = 1;
    l->count++;
    l->files += !e->is_dir;
    return 0;
}

static void test_whole(const char* dir, uint32_t block) {
    Image im = {0};
    im.data = load(dir, "whole.img", &im.size);
    im.block = block;
    uint64_t lba = 1;
    Ntfs* fs = mount_image(&im, &lba);
    assert(lba == 0);
    const NtfsInfo* info = ntfs_info(fs);
    assert(!strcmp(info->label, "kaiHEN test") && info->major == 3 && info->minor == 1 && !info->dirty && !info->hibernated);
    assert(info->cluster_size == 4096 && info->sector_size == 512 && info->record_size == 1024);

    Listing root = {0};
    assert(ntfs_list(fs, NTFS_ROOT, list_each, &root) == 0);
    for (int i = 0; i < 7; i++) assert(root.has[i]);
    assert(!root.has[7]);  // (the system files aren't listed)

    NtfsEntry e;
    char err[256];
    assert(ntfs_lookup(fs, "/hello.txt", &e) == 0);
    assert(e.mtime > 1700000000);  // (made today: the directory's copy of its time)
    uint64_t size = 0;
    NtfsFile* f = ntfs_open(fs, e.mft, &size, err, sizeof err);
    char text[32] = "";
    assert(f && size == 16 && ntfs_file_runs(f) == 0 && ntfs_read(f, 0, text, 16) == 0 && !memcmp(text, "hello from NTFS\n", 16));
    ntfs_close(f);

    check_file(fs, "/games/x/romfs.bin", 1, 6291456, 0, UINT64_MAX);
    check_file(fs, "/GAMES/X/ROMFS.BIN", 1, 6291456, 0, UINT64_MAX);  // (ASCII case doesn't matter)
    check_file(fs, "/big.bin", 2, 8388608, 0, UINT64_MAX);
    assert(ntfs_lookup(fs, "/big.bin", &e) == 0);
    f = ntfs_open(fs, e.mft, &size, err, sizeof err);
    assert(f);
    const unsigned runs = ntfs_file_runs(f);
    printf("  big.bin: %u runs\n", runs);
    assert(runs > 300);  // (more than one MFT record holds: read through its attribute list)
    ntfs_close(f);
    check_file(fs, "/sparse.bin", 3, 20971520, 10485760, 4096);
    check_file(fs, "/ção 日本.txt", 4, 1000, 0, UINT64_MAX);

    Listing many = {0};
    assert(ntfs_lookup(fs, "/dir", &e) == 0 && e.is_dir);
    assert(ntfs_list(fs, e.mft, list_each, &many) == 0);
    assert(many.count == 300 && many.files == 300);
    for (unsigned i = 0; i < 300; i += 7) {
        char path[64];
        snprintf(path, sizeof path, "/dir/file%u.dat", i);
        check_file(fs, path, 100 + i, i * 37 + 1, 0, UINT64_MAX);
    }
    Listing frag = {0};
    assert(ntfs_lookup(fs, "/frag", &e) == 0 && ntfs_list(fs, e.mft, list_each, &frag) == 0);
    assert(frag.count == 600);  // (the 600 deleted entries aren't listed)

    assert(ntfs_lookup(fs, "/missing", &e) != 0);
    assert(ntfs_lookup(fs, "/hello.txt/x", &e) != 0);
    printf("  whole disk, %u-byte blocks: %llu reads of the drive\n", block, im.reads);
    ntfs_unmount(fs);
    free((void*)im.data);
}

static void test_partitioned(const char* dir, const char* name) {
    Image im = {0};
    im.data = load(dir, name, &im.size);
    im.block = 512;
    uint64_t lba = 0;
    Ntfs* fs = mount_image(&im, &lba);
    assert(lba == 2048);
    check_file(fs, "/in-partition.bin", 5, 300000, 0, UINT64_MAX);
    ntfs_unmount(fs);
    free((void*)im.data);
    printf("  %s: the volume at block 2048\n", name);
}

static int walk_each(void* user, const NtfsEntry* e) {
    Ntfs* fs = user;
    char err[256];
    uint64_t size = 0;
    NtfsFile* f = ntfs_open(fs, e->mft, &size, err, sizeof err);
    if (f) {
        static uint8_t buffer[65536];
        const size_t n = size < sizeof buffer ? (size_t)size : sizeof buffer;
        ntfs_read(f, 0, buffer, n);
        ntfs_close(f);
    }
    if (e->is_dir) {
        static int depth;
        if (depth < 3) {
            depth++;
            ntfs_list(fs, e->mft, walk_each, fs);
            depth--;
        }
    }
    return 0;
}

/// Random damage in the MFT's records: every failure is reported, none crashes (run under ASan).
static void test_damage(const char* dir) {
    Image im = {0};
    uint8_t* data = load(dir, "whole.img", &im.size);
    im.data = data, im.block = 512;
    uint64_t lba = 0;
    Ntfs* fs = mount_image(&im, &lba);
    const uint64_t mft_at = fs->mft.runs[0].lcn * fs->info.cluster_size;
    const uint64_t mft_size = fs->mft.runs[0].len * fs->info.cluster_size;
    ntfs_unmount(fs);
    srand(1234);
    unsigned mounted = 0;
    for (int round = 0; round < 400; round++) {
        uint64_t where[12];
        uint8_t was[12];
        for (int k = 0; k < 12; k++) {
            // (mostly in the first records, where the root and the test files are)
            const uint64_t span = round % 2 ? mft_size : 64 * 1024;
            where[k] = mft_at + ((uint64_t)rand() * 7919u) % span;
            was[k] = data[where[k]];
            data[where[k]] ^= (uint8_t)(1u << (rand() % 8));
        }
        char err[256];
        Ntfs* hurt = ntfs_mount(read_image, &im, 512, im.size / 512, 0, err, sizeof err);
        if (hurt) {
            mounted++;
            ntfs_list(hurt, NTFS_ROOT, walk_each, hurt);
            ntfs_unmount(hurt);
        }
        for (int k = 11; k >= 0; k--) data[where[k]] = was[k];
    }
    printf("  400 damaged MFTs: %u mounted, none crashed\n", mounted);
    free(data);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    test_whole(argv[1], 512);
    test_whole(argv[1], 4096);
    test_partitioned(argv[1], "dos.img");
    test_partitioned(argv[1], "gpt.img");
    test_damage(argv[1]);
    puts("ntfs test: PASS");
    return 0;
}
