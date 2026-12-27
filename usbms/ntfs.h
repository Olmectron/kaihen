/* SPDX-License-Identifier: GPL-2.0-only
 * A read-only NTFS reader for usbms: finds an NTFS volume on a drive (the
 * whole disk, MBR or GPT), lists directories, looks paths up and reads files.
 * It never writes, and needs nothing but a function that reads the drive's
 * blocks, so the host tests run it on NTFS images that ntfs-3g made.
 *
 * Read: the MFT (fragmented too), record fixups, resident and non-resident
 * attributes, attribute lists (a file whose runs fill more than one record),
 * the $I30 index (root and allocation, as the bitmap says), sparse runs, and
 * an initialized size below the file's size. Refused: compressed and
 * encrypted files. A volume that Windows left in use (dirty) or hibernated
 * (Fast Startup) is reported: its files may be older than they look.
 *
 * One caller at a time: a volume and its files share one buffer (put a lock
 * around it). A read formats no text, so any thread may read.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Reads count blocks of the drive at lba into out. 0 on success.
typedef int (*NtfsReadBlocks)(void* context, uint64_t lba, uint32_t count, void* out);

#define NTFS_ROOT 5

typedef struct {
    char label[129];        ///< UTF-8
    unsigned major, minor;  ///< the NTFS version (3.1 today)
    int dirty;              ///< Windows didn't unmount it cleanly
    int hibernated;         ///< hiberfil.sys says Windows is hibernated (Fast Startup)
    uint32_t sector_size, cluster_size, record_size, index_size;
    uint64_t total_bytes;
    uint64_t volume_lba;    ///< where the volume starts, in the drive's blocks
} NtfsInfo;

typedef struct {
    char name[766];         ///< UTF-8 (255 UTF-16 units at most)
    uint64_t mft;           ///< its MFT record
    uint64_t size;          ///< as the directory lists it (a file's own size: ntfs_open)
    int is_dir;
    int64_t mtime;          ///< last change, seconds since 1970 (the directory's copy, which Windows updates lazily)
} NtfsEntry;

typedef struct Ntfs Ntfs;
typedef struct NtfsFile NtfsFile;

/// Finds the first NTFS volume: at block 0, in an MBR or in a GPT. 0 on
/// success; err says why not.
int ntfs_find_volume(NtfsReadBlocks read, void* context, uint32_t block_size, uint64_t block_count, uint64_t* volume_lba,
                     char* err, size_t len);
Ntfs* ntfs_mount(NtfsReadBlocks read, void* context, uint32_t block_size, uint64_t block_count, uint64_t volume_lba,
                 char* err, size_t len);
void ntfs_unmount(Ntfs* fs);
const NtfsInfo* ntfs_info(const Ntfs* fs);

/// Calls each for every entry of a directory but its system files, until it
/// returns non-zero. 0 on success, -1 when the directory can't be read.
int ntfs_list(Ntfs* fs, uint64_t dir, int (*each)(void* user, const NtfsEntry* entry), void* user);
/// Looks a path up from the root ("/games/x/romfs.bin"), without regard to
/// the case of ASCII letters. 0 when found.
int ntfs_lookup(Ntfs* fs, const char* path, NtfsEntry* out);

NtfsFile* ntfs_open(Ntfs* fs, uint64_t mft, uint64_t* size, char* err, size_t len);
/// Reads size bytes at offset (within the file). 0 on success.
int ntfs_read(NtfsFile* file, uint64_t offset, void* out, size_t size);
/// The file's runs on the drive (1: contiguous), 0 for a file kept in its record.
unsigned ntfs_file_runs(const NtfsFile* file);
void ntfs_close(NtfsFile* file);
/// The last failure, as text.
const char* ntfs_error(const Ntfs* fs);

#ifdef __cplusplus
}
#endif
