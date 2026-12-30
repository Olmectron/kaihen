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

#include <cstring>
#include "result.hpp"
#include "sd_writer.hpp"

namespace {

constexpr Result InvalidPath = MAKERESULT(Module_Libnx, LibnxError_BadInput);

/// IFileSystemProxy command 18, OpenSdCardFileSystem. HEN opens the SD card
/// on its own copy of the FS root, not on libnx's FS session, so it sends the
/// command itself.
constexpr u32 FsProxyCommand_OpenSdCardFileSystem = 18;

/// An absolute path on the SD card that fits FS's path buffer.
bool isSdFilePath(const char* path) {
    return path && path[0] == '/' && path[1] != '\0' && std::strlen(path) < FS_MAX_PATH;
}

} // namespace

Result openSdCardFileSystem(Handle root, FsFileSystem* out) {
    Service service = {};
    serviceCreate(&service, root);
    service.own_handle = false;
    R_TRY(serviceDispatch(&service, FsProxyCommand_OpenSdCardFileSystem,
        .out_num_objects = 1,
        .out_objects = &out->s,
    ));
    // Files opened on a domain share its session. FS has few sessions for the
    // whole system and aborts when they run out. Without a domain, each file
    // has a session of its own.
    serviceConvertToDomain(&out->s);
    return 0;
}

Result createSdParents(FsFileSystem* filesystem, const char* path) {
    char parent[FS_MAX_PATH] = {};
    std::strncpy(parent, path, sizeof(parent) - 1);

    for (char* separator = parent + 1; *separator; separator++) {
        if (*separator != '/') {
            continue;
        }
        *separator = '\0';
        FsDirEntryType type = FsDirEntryType_File;
        Result rc = fsFsGetEntryType(filesystem, parent, &type);
        if (R_SUCCEEDED(rc)) {
            if (type != FsDirEntryType_Dir) {
                return InvalidPath;
            }
        } else {
            rc = fsFsCreateDirectory(filesystem, parent);
            if (R_FAILED(rc)) {
                return rc;
            }
        }
        *separator = '/';
    }
    return 0;
}

SdWriter::~SdWriter() {
    close();
}

Result SdWriter::begin(Handle root, const char* path, u64 size) {
    close();
    if (root == INVALID_HANDLE || !isSdFilePath(path) || size > INT64_MAX) {
        return InvalidPath;
    }

    Result rc = openSdCardFileSystem(root, &filesystem_);
    if (R_FAILED(rc)) {
        return rc;
    }
    filesystem_open_ = true;

    rc = createSdParents(&filesystem_, path);
    if (R_FAILED(rc)) {
        close();
        return rc;
    }

    FsDirEntryType type = FsDirEntryType_File;
    rc = fsFsGetEntryType(&filesystem_, path, &type);
    if (R_SUCCEEDED(rc)) {
        if (type != FsDirEntryType_File) {
            close();
            return InvalidPath;
        }
        rc = fsFsDeleteFile(&filesystem_, path);
        if (R_FAILED(rc)) {
            close();
            return rc;
        }
    }

    rc = fsFsCreateFile(&filesystem_, path, static_cast<s64>(size), 0);
    if (R_SUCCEEDED(rc)) {
        rc = fsFsOpenFile(&filesystem_, path, FsOpenMode_Write, &file_);
    }
    if (R_FAILED(rc)) {
        close();
        return rc;
    }
    file_open_ = true;
    expected_size_ = size;
    return 0;
}

Result SdWriter::write(const void* bytes, size_t size) {
    if (!file_open_ || size > expected_size_ - offset_) {
        return InvalidPath;
    }
    Result rc = fsFileWrite(&file_, static_cast<s64>(offset_), bytes, size,
                            FsWriteOption_None);
    if (R_SUCCEEDED(rc)) {
        offset_ += size;
    }
    return rc;
}

Result SdWriter::finish() {
    if (!file_open_ || offset_ != expected_size_) {
        return InvalidPath;
    }
    Result rc = fsFileFlush(&file_);
    fsFileClose(&file_);
    file_open_ = false;
    if (R_SUCCEEDED(rc)) {
        rc = fsFsCommit(&filesystem_);
    }
    close();
    return rc;
}

void SdWriter::close() {
    if (file_open_) {
        fsFileClose(&file_);
        file_open_ = false;
    }
    if (filesystem_open_) {
        fsFsClose(&filesystem_);
        filesystem_open_ = false;
    }
    offset_ = 0;
    expected_size_ = 0;
}

SdAppendFile::~SdAppendFile() {
    close();
}

Result SdAppendFile::open(Handle root, const char* path, bool truncate) {
    close();
    if (root == INVALID_HANDLE || !isSdFilePath(path)) {
        return InvalidPath;
    }

    Result rc = openSdCardFileSystem(root, &filesystem_);
    if (R_FAILED(rc)) {
        return rc;
    }
    filesystem_open_ = true;

    rc = createSdParents(&filesystem_, path);
    if (R_FAILED(rc)) {
        close();
        return rc;
    }

    FsDirEntryType type = FsDirEntryType_File;
    rc = fsFsGetEntryType(&filesystem_, path, &type);
    const bool exists = R_SUCCEEDED(rc);
    if (exists && type != FsDirEntryType_File) {
        close();
        return InvalidPath;
    }
    if (exists && truncate) {
        rc = fsFsDeleteFile(&filesystem_, path);
        if (R_FAILED(rc)) {
            close();
            return rc;
        }
    }
    if (!exists || truncate) {
        rc = fsFsCreateFile(&filesystem_, path, 0, 0);
        if (R_FAILED(rc)) {
            close();
            return rc;
        }
    }

    rc = fsFsOpenFile(&filesystem_, path, FsOpenMode_Read | FsOpenMode_Write,
                      &file_);
    if (R_FAILED(rc)) {
        close();
        return rc;
    }
    file_open_ = true;

    s64 size = 0;
    rc = fsFileGetSize(&file_, &size);
    if (R_FAILED(rc) || size < 0) {
        close();
        return R_FAILED(rc) ? rc : InvalidPath;
    }
    offset_ = static_cast<u64>(size);
    file_size_ = static_cast<u64>(size);

    if (truncate) {
        // Publish the new empty file before the first append.
        rc = fsFsCommit(&filesystem_);
        if (R_FAILED(rc)) {
            close();
            return rc;
        }
    }
    return 0;
}

Result SdAppendFile::write(const void* bytes, size_t size) {
    if (!file_open_ || (size && !bytes)) {
        return InvalidPath;
    }
    if (!size) {
        return 0;
    }
    const u64 end = offset_ + size;
    // FS does not extend a file on a write past its current size. SdWriter
    // pre-created the exact length for the same reason; an append file must
    // grow itself before each write.
    if (end > file_size_) {
        const Result grow = fsFileSetSize(&file_, static_cast<s64>(end));
        if (R_FAILED(grow)) {
            return grow;
        }
        file_size_ = end;
    }
    const Result rc = fsFileWrite(&file_, static_cast<s64>(offset_), bytes, size,
                                  FsWriteOption_None);
    if (R_SUCCEEDED(rc)) {
        offset_ = end;
    }
    return rc;
}

Result SdAppendFile::flush() {
    if (!file_open_) {
        return InvalidPath;
    }
    Result rc = fsFileFlush(&file_);
    if (R_SUCCEEDED(rc)) {
        // Make the new length visible to other FS clients (the FTP plugin).
        rc = fsFsCommit(&filesystem_);
    }
    return rc;
}

void SdAppendFile::close() {
    if (file_open_) {
        fsFileClose(&file_);
        file_open_ = false;
    }
    if (filesystem_open_) {
        fsFsClose(&filesystem_);
        filesystem_open_ = false;
    }
    offset_ = 0;
    file_size_ = 0;
}

SdReader::~SdReader() {
    close();
}

Result SdReader::begin(Handle root, const char* path, u64* size) {
    close();
    if (root == INVALID_HANDLE || !isSdFilePath(path) || !size) {
        return InvalidPath;
    }

    Result rc = openSdCardFileSystem(root, &filesystem_);
    if (R_FAILED(rc)) {
        return rc;
    }
    filesystem_open_ = true;

    rc = fsFsOpenFile(&filesystem_, path, FsOpenMode_Read, &file_);
    if (R_FAILED(rc)) {
        close();
        return rc;
    }
    file_open_ = true;

    s64 signed_size = 0;
    rc = fsFileGetSize(&file_, &signed_size);
    if (R_FAILED(rc) || signed_size < 0) {
        close();
        return R_FAILED(rc) ? rc : InvalidPath;
    }
    *size = static_cast<u64>(signed_size);
    return 0;
}

Result SdReader::read(void* bytes, size_t capacity, u64* count) {
    if (!file_open_ || !bytes || !count) {
        return InvalidPath;
    }
    Result rc = fsFileRead(&file_, static_cast<s64>(offset_), bytes, capacity,
                           FsReadOption_None, count);
    if (R_SUCCEEDED(rc)) {
        offset_ += *count;
    }
    return rc;
}

void SdReader::close() {
    if (file_open_) {
        fsFileClose(&file_);
        file_open_ = false;
    }
    if (filesystem_open_) {
        fsFsClose(&filesystem_);
        filesystem_open_ = false;
    }
    offset_ = 0;
}
