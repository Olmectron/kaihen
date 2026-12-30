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

#include <switch.h>
#include "../../layeredfs/fs_image.hpp"
#include "../../layeredfs/storage_bindings.hpp"
#include "../../layeredfs/codefs_bindings.hpp"
#include "../../layeredfs/romfs_mount_bindings.hpp"
#include "../../layeredfs/usb_mailbox.hpp"

/// The region that LayeredFsInstallation adds to FS's heap, shared by its
/// installation (layeredfs_install_plan.cpp) and view (layeredfs_views.cpp)
/// halves. The first pulse grows FS's heap by HeapExpansion; the region
/// starts at the old heap end (LayeredFsInstallPlan::heap_source):
///
/// - [0, BuiltinCodeSize): the built-in resident's code. HEN stages it here
///   and RO maps it as executable at the plan's executable_destination,
///   which locks these source pages.
/// - DataOffset: the forwarding-only resident context, with the resident
///   root at VersionRootOffset within the page. The page after it is the
///   probe control page.
/// - StorageBindingsOffset, CodeFsBindingsOffset, RomfsBindingsOffset: the
///   resident's mutable binding tables, each page aligned.
/// - [VersionStartOffset, HeapExpansion): published views and their overlay
///   tables, appended in order and reclaimed when all views retire.
namespace LayeredFsHeapLayout {

inline constexpr u64 HeapExpansion = LayeredFs::FsHeapExpansion;
/// The resident's code pages: BUILTIN_CODE_SIZE in ../../layeredfs/Makefile.
inline constexpr u64 BuiltinCodeSize = 0x9000;
inline constexpr u64 DataOffset = BuiltinCodeSize;
inline constexpr u64 StorageBindingsOffset = BuiltinCodeSize + 0x2000;
inline constexpr u64 CodeFsBindingsOffset = StorageBindingsOffset + 0x1000;
inline constexpr u64 RomfsBindingsOffset =
    (CodeFsBindingsOffset + sizeof(LayeredFs::CodeFsBindingTable) + 0xfff) &
    ~u64(0xfff);
inline constexpr u64 VersionStartOffset =
    (RomfsBindingsOffset + sizeof(LayeredFs::RomfsMountBindingTable) +
     0xfff) & ~u64(0xfff);
/// (nx2 fork, experimental) The USB image's mailbox and window, at the
/// region's end; views stop before it (VersionEndOffset).
inline constexpr u64 UsbMailboxOffset = HeapExpansion - LayeredFs::UsbReserveSize;
inline constexpr u64 VersionEndOffset = UsbMailboxOffset;
/// (nx2 fork, experimental) RO maps those pages as data after the resident's
/// code, this far from it (LayeredFsInstallPlan::usb_destination): the
/// address the resident and HEN use the mailbox at.
inline constexpr u64 UsbMappingGap = 0x10000;
static_assert(VersionStartOffset < VersionEndOffset);

/// The resident root's offset within the page at DataOffset.
/// (nx2 fork) kaiHEN's is 0xf60. The root holds kaiHEN's words and the
/// fork's (resident_adapter.hpp), 0x98 bytes together, and ends before the
/// probe's words at 0xfe0: it starts 0x20 lower. Only HEN knows this offset
/// (the resident is given the root's address), and the page's start holds
/// the forwarding-only context alone, far smaller.
inline constexpr u64 VersionRootOffset = 0xf40;
inline constexpr u64 VersionRootEnd = 0xfe0;

static_assert(sizeof(LayeredFs::StorageBindingTable) <=
              CodeFsBindingsOffset - StorageBindingsOffset);
static_assert(sizeof(LayeredFs::CodeFsBindingTable) <=
              HeapExpansion - CodeFsBindingsOffset);
static_assert(RomfsBindingsOffset +
              sizeof(LayeredFs::RomfsMountBindingTable) <= HeapExpansion);
static_assert(VersionStartOffset < HeapExpansion);

/// What an installation call returns when made in the wrong state or with
/// unusable input.
inline constexpr Result InvalidState =
    MAKERESULT(Module_Libnx, LibnxError_BadInput);

} // namespace LayeredFsHeapLayout
