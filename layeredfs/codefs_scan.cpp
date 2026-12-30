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

#include "codefs_scan.hpp"

namespace LayeredFs {
namespace {

// FS directory names are zero-terminated in the 0x301-byte name field.
bool copyEntryName(char (&destination)[CodeFsNameCapacity],
                   const char (&source)[CodeFsNameCapacity]) {
    if (source[0] == '\0') {
        return false;
    }
    for (size_t index = 0; index < CodeFsNameCapacity; index++) {
        const char ch = source[index];
        destination[index] = ch;
        if (ch == '\0') {
            return true;
        }
        if (ch == '/' || ch == '\\') {
            return false;
        }
    }
    return false;
}

} // namespace

CodeFsScanResult scanCodeFsDirectory(void* filesystem, const char* path,
                                     const CodeFsDirectoryMethods& methods,
                                     CodeFsDirectoryEntry* scratch,
                                     CodeFsScannedFile* files, size_t capacity,
                                     size_t* out_count, bool skip_directories) {
    if (!filesystem || !path || !methods.open || !methods.read ||
        !methods.release || !scratch || (!files && capacity) || !out_count) {
        return {CodeFsScanStatus::InvalidInput, 0};
    }

    void* directory = nullptr;
    CodeFsDirectoryOutput output = {&directory};
    // Open files and directories, then reject a nested directory explicitly;
    // FS leaves the directories out when only files are asked for.
    const uint32_t open_result = methods.open(filesystem, &output, path,
                                              skip_directories ? 2 : 3);
    if (open_result || !directory) {
        if (directory) {
            methods.release(directory);
        }
        return {CodeFsScanStatus::OpenFailed, open_result};
    }

    CodeFsScanResult result = {CodeFsScanStatus::Success, 0};
    size_t count = 0;
    const CodeFsDirectoryBuffer buffer = {scratch, sizeof(*scratch)};
    for (;;) {
        uint64_t read_count = 0;
        const uint32_t read_result = methods.read(directory, &read_count,
                                                  &buffer);
        if (read_result) {
            result = {CodeFsScanStatus::ReadFailed, read_result};
            break;
        }
        if (read_count == 0) {
            break;
        }
        if (read_count != 1 || scratch->type != 1 ||
            scratch->file_size < 0) {
            result = {CodeFsScanStatus::InvalidEntry, 0};
            break;
        }
        if (count == capacity) {
            result = {CodeFsScanStatus::CapacityExceeded, 0};
            break;
        }

        CodeFsScannedFile& file = files[count];
        if (!copyEntryName(file.name, scratch->name)) {
            result = {CodeFsScanStatus::InvalidEntry, 0};
            break;
        }
        file.size = static_cast<uint64_t>(scratch->file_size);
        count++;
    }

    methods.release(directory);
    if (result.status == CodeFsScanStatus::Success) {
        *out_count = count;
    }
    return result;
}

} // namespace LayeredFs
