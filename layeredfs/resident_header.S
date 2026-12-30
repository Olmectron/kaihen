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

/*
 *
 * The table at the start of a resident image (resident_image.hpp). Every
 * field is the linker-computed offset of a symbol from this table, so the
 * table holds no address and stays valid wherever the image is placed. The
 * order of entries and slots is ResidentEntry and ResidentSlot. The tail
 * image (without LAYEREDFS_BUILTIN) lists only its first entries and slot.
 */

#define OFFSET(symbol) .word symbol - layeredfsResidentHeader

.section .text.layeredfs_header, "a", %progbits
.balign 8
.global layeredfsResidentHeader
layeredfsResidentHeader:
    .ascii "LFSR"
    .word 1
    OFFSET(__resident_end)
    OFFSET(__relocations_start)
    OFFSET(__relocations_end)
#if defined(LAYEREDFS_BUILTIN)
    .hword 21 /* entries */
    .hword 28 /* slots */
#else
    .hword 3
    .hword 1
#endif

    OFFSET(layeredfsReadEntry)
    OFFSET(layeredfsSizeEntry)
    OFFSET(layeredfsReadMemorySource)
#if defined(LAYEREDFS_BUILTIN)
    OFFSET(layeredfsMappedSelfTest)
    OFFSET(layeredfsReadPathSource)
    OFFSET(layeredfsOpenCurrentEntry)
    OFFSET(layeredfsOpenProgramEntry)
    OFFSET(layeredfsOpenIndexedEntry)
    OFFSET(layeredfsRetireEntry)
    OFFSET(layeredfsCodeFsGetTypeEntry)
    OFFSET(layeredfsCodeFsOpenFileEntry)
    OFFSET(layeredfsCodeFsOpenDirectoryEntry)
    OFFSET(layeredfsCodeFsMountEntry)
    OFFSET(layeredfsCodeFsReleaseEntry)
    OFFSET(layeredfsCodeFsDirectoryReadEntry)
    OFFSET(layeredfsCodeFsDirectoryCountEntry)
    OFFSET(layeredfsCodeFsDirectoryReleaseEntry)
    OFFSET(layeredfsCodeFsFileReadEntry)
    OFFSET(layeredfsCodeFsFileSizeEntry)
    OFFSET(layeredfsCodeFsFileReleaseEntry)
    OFFSET(layeredfsHandoffProcessMessageEntry)
#endif

    OFFSET(layeredfsContext)
#if defined(LAYEREDFS_BUILTIN)
    OFFSET(layeredfsSdFilesystem)
    OFFSET(layeredfsCodeFsBindings)
    OFFSET(layeredfsOpenCurrentContinuation)
    OFFSET(layeredfsOpenProgramContinuation)
    OFFSET(layeredfsOpenIndexedContinuation)
    OFFSET(layeredfsRetireContinuation)
    OFFSET(layeredfsCodeFsGetTypeOriginal)
    OFFSET(layeredfsCodeFsOpenFileOriginal)
    OFFSET(layeredfsCodeFsOpenDirectoryOriginal)
    OFFSET(layeredfsCodeFsMountOriginal)
    OFFSET(layeredfsCodeFsReleaseOriginal)
    OFFSET(layeredfsCodeFsDirectoryReadOriginal)
    OFFSET(layeredfsCodeFsDirectoryCountOriginal)
    OFFSET(layeredfsCodeFsDirectoryReleaseOriginal)
    OFFSET(layeredfsCodeFsFileReadOriginal)
    OFFSET(layeredfsCodeFsFileSizeOriginal)
    OFFSET(layeredfsCodeFsFileReleaseOriginal)
    OFFSET(layeredfsFsFileRead)
    OFFSET(layeredfsFsFileSize)
    OFFSET(layeredfsFsFileRelease)
    OFFSET(layeredfsFsFileAddReference)
    OFFSET(layeredfsFsDirectoryRelease)
    OFFSET(layeredfsFsBlockAllocate)
    OFFSET(layeredfsFsBlockRelease)
    OFFSET(layeredfsFsBlockManager)
    OFFSET(layeredfsHandoffOriginal)
    OFFSET(layeredfsUsbMailbox)
#endif
