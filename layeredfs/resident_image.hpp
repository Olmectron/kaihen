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

// A LayeredFS resident image describes itself. Its first bytes are a table,
// written by resident_header.S, that gives the offset of every entry point
// HEN connects FS hooks or views to, of every slot HEN fills before
// installing it, and of the relocations HEN applies for the address the
// image runs at. All offsets are from the image's start, so the table is
// valid wherever the image is placed.
#pragma once

#include <cstddef>
#include <cstdint>

namespace LayeredFs {

constexpr std::uint32_t ResidentImageMagic = 0x5253464c; // "LFSR"
constexpr std::uint32_t ResidentImageVersion = 1;

/// The resident's functions that FS hooks and views call. The tail image
/// has only the first three; resident_header.S lists them in this order.
enum class ResidentEntry : std::uint32_t {
    Read,
    Size,
    MemoryRead,
    MappedSelfTest,
    PathRead,
    OpenCurrent,
    OpenProgram,
    OpenIndexed,
    Retire,
    CodeFsGetType,
    CodeFsOpenFile,
    CodeFsOpenDirectory,
    CodeFsMount,
    CodeFsRelease,
    CodeFsDirectoryRead,
    CodeFsDirectoryCount,
    CodeFsDirectoryRelease,
    CodeFsFileRead,
    CodeFsFileSize,
    CodeFsFileRelease,
    HandoffProcessMessage,
    Count,
};

/// The 8-byte words HEN fills before installing the image: the resident's
/// data, the continuations of the FS functions it hooks, and the FS
/// functions it calls, from HEN's profile of the qualified FS image. The
/// tail image has only Context; resident_header.S lists them in this order.
enum class ResidentSlot : std::uint32_t {
    Context,
    SdFilesystem,
    CodeFsBindings,
    OpenCurrentContinuation,
    OpenProgramContinuation,
    OpenIndexedContinuation,
    RetireContinuation,
    CodeFsGetTypeOriginal,
    CodeFsOpenFileOriginal,
    CodeFsOpenDirectoryOriginal,
    CodeFsMountOriginal,
    CodeFsReleaseOriginal,
    CodeFsDirectoryReadOriginal,
    CodeFsDirectoryCountOriginal,
    CodeFsDirectoryReleaseOriginal,
    CodeFsFileReadOriginal,
    CodeFsFileSizeOriginal,
    CodeFsFileReleaseOriginal,
    FsFileRead,
    FsFileSize,
    FsFileRelease,
    FsFileAddReference,
    FsDirectoryRelease,
    FsBlockAllocate,
    FsBlockRelease,
    FsBlockManager,
    HandoffOriginal,
    /// (nx2 fork) usb_mailbox.hpp
    UsbMailbox,
    Count,
};

/// The table's fixed part. entry_count entry offsets follow it, then
/// slot_count slot offsets, each a 32-bit offset from the image's start; an
/// offset of zero means the image has no such entry or slot.
struct ResidentImageHeader {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t image_size;
    /// The image's Elf64_Rela records: [relocations_start, relocations_end).
    std::uint32_t relocations_start;
    std::uint32_t relocations_end;
    std::uint16_t entry_count;
    std::uint16_t slot_count;
};
static_assert(sizeof(ResidentImageHeader) == 24);

/// A validated view of an image's table. load() checks the table against the
/// image; afterwards every offset it returns lies inside the image.
class ResidentImage {
  public:
    bool load(const std::uint8_t* image, std::size_t size);

    std::size_t size() const { return size_; }
    bool hasEntry(ResidentEntry entry) const;
    /// The entry's offset from the image's start; zero when it has none.
    std::uint32_t entry(ResidentEntry entry) const;
    bool hasSlot(ResidentSlot slot) const;

    /// Applies the image's relocations to copy, a copy of the image that
    /// will run at load_address. Only R_AARCH64_RELATIVE is accepted.
    bool relocate(std::uint8_t* copy, std::uint64_t load_address) const;
    /// Writes value into the slot in copy. False when the image has no such
    /// slot or the slot is not empty, so a value is never written twice.
    bool setSlot(std::uint8_t* copy, ResidentSlot slot,
                 std::uint64_t value) const;

  private:
    std::uint32_t tableWord(std::size_t index) const;

    const std::uint8_t* image_ = nullptr;
    std::size_t size_ = 0;
    ResidentImageHeader header_ = {};
};

} // namespace LayeredFs
