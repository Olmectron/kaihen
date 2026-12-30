/*
 * Copyright (c) ouncebrew
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "codefs_view.hpp"

namespace LayeredFs {

struct CodeFsDirectoryOutput {
    void** value;
};

struct CodeFsDirectoryBuffer {
    void* data;
    uint64_t capacity;
};

struct CodeFsDirectoryEntry {
    char name[CodeFsNameCapacity];
    uint8_t pad[3];
    int8_t type;
    uint8_t pad2[3];
    int64_t file_size;
};
static_assert(offsetof(CodeFsDirectoryEntry, type) == 0x304);
static_assert(offsetof(CodeFsDirectoryEntry, file_size) == 0x308);
static_assert(sizeof(CodeFsDirectoryEntry) == 0x310);

struct CodeFsDirectoryMethods {
    // FS-owned OpenDirectory, Read and Release methods. The caller
    // supplies the qualified image's addresses.
    uint32_t (*open)(void* filesystem, CodeFsDirectoryOutput* out,
                     const char* path, uint32_t mode);
    uint32_t (*read)(void* directory, uint64_t* out_count,
                     const CodeFsDirectoryBuffer* buffer);
    void (*release)(void* directory);
};

struct CodeFsScannedFile {
    char name[CodeFsNameCapacity];
    uint64_t size;
};

enum class CodeFsScanStatus {
    Success,
    InvalidInput,
    OpenFailed,
    ReadFailed,
    InvalidEntry,
    CapacityExceeded,
};

struct CodeFsScanResult {
    CodeFsScanStatus status;
    uint32_t fs_result; ///< Original FS Result when open or read fails.
};

/// Scans a flat FS-owned directory. `scratch` keeps the 0x310-byte record off
/// the FS worker's stack. `out_count` changes only after end-of-directory.
/// It lists files, and a nested directory is an error; with `skip_directories`
/// nested directories are left out instead.
CodeFsScanResult scanCodeFsDirectory(void* filesystem, const char* path,
                                     const CodeFsDirectoryMethods& methods,
                                     CodeFsDirectoryEntry* scratch,
                                     CodeFsScannedFile* files, size_t capacity,
                                     size_t* out_count,
                                     bool skip_directories = false);

} // namespace LayeredFs
