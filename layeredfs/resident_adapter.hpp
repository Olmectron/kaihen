// SPDX-License-Identifier: ISC
// Copyright 2026 OunceHEN contributors
#pragma once

#include "handoff_broker.hpp"
#include "overlay_map.hpp"
#include "resident_entry.hpp"

namespace LayeredFs {

using OriginalReadFunction = std::uint32_t (*)(void* storage, std::int64_t offset,
                                               const Buffer* buffer,
                                               std::int64_t size);
using OriginalSizeFunction = std::uint32_t (*)(void* storage,
                                               std::uint64_t* out_size);

struct IdentitySample {
    std::uint64_t offset;
    const std::uint8_t* bytes;
    std::uint32_t size;
};

struct MemorySource {
    const std::uint8_t* bytes;
    std::uint64_t size;
};

// Source callback for immutable bytes staged in FS-owned memory.
std::uint32_t readMemorySource(void* source, std::uint64_t offset,
                               void* destination, std::uint64_t size);

// FS's file wrapper Read reads the 16-byte buffer descriptor at x3, signed
// offset at x2, signed length at x4, and 32-bit option at x5. It calls the
// wrapped file's virtual Read slot. This is a direct FS-owned object
// method, not an IPC client call. Qualify the object before publishing it.
struct FileBuffer {
    void* data;
    std::uint64_t capacity;
};

using FileReadFunction = std::uint32_t (*)(void* file, std::uint64_t* out_read,
                                           std::int64_t offset,
                                           const FileBuffer* buffer,
                                           std::int64_t size,
                                           std::uint32_t option);

struct FileSource {
    void* file;
    FileReadFunction read;
    std::uint64_t base_offset;
    std::uint64_t size;
};

// The size of an FS path buffer, including its terminating zero.
constexpr std::size_t PathSourceCapacity = 0x301;

// An SD file read by its path: the resident opens it through FS's SD
// filesystem for each read and releases it afterwards, as ExeFS overrides
// do, so a view holds no file open. The path is directory followed by name:
// a title's romfs folder and "/Model/Link.bfres", or a whole file path and
// no name. A view stores each directory once and shares it among its
// ranges; joined, the two fit PathSourceCapacity.
struct PathSource {
    const char* directory;
    const char* name;
    std::uint64_t base_offset;
    std::uint64_t size;
};

// Fills the request through direct FS-internal reads, including short reads.
// A zero-length successful read before completion is treated as an error.
std::uint32_t readFileSource(void* source, std::uint64_t offset,
                             void* destination, std::uint64_t size);

struct MountedView {
    View view;
    const IdentitySample* samples;
    std::size_t sample_count;
    // Full program ID of the CodeFS owner. The open hook chooses a view
    // once, so two titles with identical RomFS bytes cannot share one.
    std::uint64_t program_id = 0;
};

struct StorageBindingTable;
struct RomfsMountBindingTable;
struct ResidentContext {
    OriginalReadFunction original_read;
    OriginalSizeFunction original_size;
    const MountedView* mounts;
    std::size_t mount_count;
    std::uint64_t heap_target_size;
    std::uint64_t probe_source;
    std::uint64_t executable_probe;
    std::uint64_t probe_control;
    // Stable across published generations. The FS worker owns this page.
    StorageBindingTable* bindings = nullptr;
    std::uint64_t probe_mapping_base = 0;
    RomfsMountBindingTable* romfs_mounts = nullptr;
};

// The plugin stages immutable contexts in FS heap memory. A hooked FS worker
// publishes one after seeing a completed request in this mutable mailbox.
// Hook entries pin the active context while using it. A recycler freezes new
// bindings, waits for those entries and all bound storages to retire, then
// rebuilds every configured view before reusing the version region.
struct ResidentRoot {
    const ResidentContext* active;
    const ResidentContext* expected;
    const ResidentContext* desired;
    std::uint64_t request;
    std::uint64_t completed;
    std::uint64_t result;
    std::uint64_t wrapper_vtable;
    std::uint64_t program_backing_vtable;
    // The high bit stops new overlay bindings; the lower bits count active
    // bindings. A recycler may set the high bit only when the count is zero.
    std::uint64_t binding_state;
    // Every hooked entry increments this before it can read active or a
    // binding pointer. Recycling waits for zero after freezing bindings.
    std::uint64_t in_flight;
    // The first context stays outside the recyclable version region.
    const ResidentContext* fallback;
    // Serializes mailbox completion across FS workers.
    std::uint64_t processing;
    // One-slot session-handle broker for multi-core plugins (handoff_broker.hpp).
    HandoffBrokerState handoff;
    // (nx2 fork: its words come after kaiHEN's own, so those stay where
    // kaiHEN has them.)
    // (nx2 fork, diagnostics) Zero, or the address of a ReadDiag
    // (usb_mailbox.hpp) that HEN has mapped and set up: the reads in flight
    // are then noted there.
    std::uint64_t read_diag;
    // (nx2 fork) The image a view names by its path stays open between
    // reads (romfs_path_source.cpp): the address of its path, or zero,
    // under a generation in the top 16 bits, and up to two open files of
    // it, each with its generation and used by one worker at a time. The
    // retire hook empties them. The resident's own pages are read-only in
    // FS, so they live here.
    std::uint64_t image_path;
    std::uint64_t image_files[2];
};
// (nx2 fork) The root lies near the end of a page, before the probe's words
// (hen's VersionRootOffset and VersionRootEnd): it may not grow past 0xa0.
static_assert(sizeof(ResidentRoot) <= 0xa0);

// Diagnostic forwarding does not publish a new context, so it can reserve
// this bit in the otherwise unused mailbox result word.
constexpr std::uint64_t ResidentForwardingOnly = 1ull << 63;
constexpr std::uint64_t ResidentBindingsFrozen = 1ull << 63;
constexpr std::uint64_t ResidentRequestKindMask = 3ull << 62;
constexpr std::uint64_t ResidentRequestSequenceMask =
    ~ResidentRequestKindMask;
constexpr std::uint64_t ResidentRequestPublish = 0ull;
constexpr std::uint64_t ResidentRequestFreeze = 1ull << 62;
constexpr std::uint64_t ResidentRequestThaw = 2ull << 62;
constexpr std::uint64_t ResidentRequestQuiesce = 3ull << 62;

std::uint64_t nextResidentRequest(std::uint64_t completed,
                                  std::uint64_t kind);
bool reserveResidentBinding(ResidentRoot* root);
void releaseResidentBinding(ResidentRoot* root);

const ResidentContext* currentResidentContext();

} // namespace LayeredFs

// The installer fills this pointer in the resident image before mapping it
// into FS. Every object it reaches remains immutable while hooks are active.
extern "C" __attribute__((visibility("hidden")))
const LayeredFs::ResidentContext* layeredfsContext;

extern "C" std::uint32_t layeredfsReadMemorySource(
    void* source, std::uint64_t offset, void* destination, std::uint64_t size);
