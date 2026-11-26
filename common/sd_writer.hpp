// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <switch.h>

// Open the SD card on the caller's initialized FS root, which stays open.
Result openSdCardFileSystem(Handle root, FsFileSystem* out);

// Create every missing directory above an absolute path on the SD card.
Result createSdParents(FsFileSystem* filesystem, const char* path);

// One SD file replacement owned by the PC upload connection. The caller
// supplies an already-initialized FS root; the writer never reinitializes it.
class SdWriter {
  public:
    ~SdWriter();

    Result begin(Handle root, const char* path, u64 size);
    Result write(const void* bytes, size_t size);
    Result finish();
    void close();

  private:
    FsFileSystem filesystem_ = {};
    FsFile file_ = {};
    u64 offset_ = 0;
    u64 expected_size_ = 0;
    bool filesystem_open_ = false;
    bool file_open_ = false;
};

/// A file opened once and appended to. Unlike SdWriter, which replaces a
/// whole file, this keeps the file handle and the write offset, so a log can
/// grow across flushes without rewriting its earlier lines.
class SdAppendFile {
  public:
    ~SdAppendFile();

    /// Opens path for writing at its current end. With truncate, an existing
    /// file is replaced with an empty one first. Creates the file if missing.
    Result open(Handle root, const char* path, bool truncate);
    Result write(const void* bytes, size_t size);
    Result flush();
    void close();
    bool isOpen() const { return file_open_; }
    u64 size() const { return offset_; }

  private:
    FsFileSystem filesystem_ = {};
    FsFile file_ = {};
    u64 offset_ = 0;
    u64 file_size_ = 0;
    bool filesystem_open_ = false;
    bool file_open_ = false;
};

class SdReader {
  public:
    ~SdReader();

    Result begin(Handle root, const char* path, u64* size);
    Result read(void* bytes, size_t capacity, u64* count);
    void close();

  private:
    FsFileSystem filesystem_ = {};
    FsFile file_ = {};
    u64 offset_ = 0;
    bool filesystem_open_ = false;
    bool file_open_ = false;
};
