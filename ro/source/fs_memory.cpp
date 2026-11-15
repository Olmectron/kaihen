// SPDX-License-Identifier: GPL-2.0-only
#include "fs_memory.h"

#include <cstring>
#include <switch.h>
#include "../../common/ro_dmnt.h"
#include "control.h"
#include "session.h"
#include "wire.h"

namespace {

constexpr u64 FilesystemProgramId = 0x0400000000000000ULL;
constexpr u64 PageSize = 0x1000;
constexpr u64 MaximumReadSize = 0x400000;
constexpr u64 MaximumWriteSize = 256;
constexpr size_t MessageSize = 0x100;

/// Checks that @p process is FS with the requested process ID, and that the
/// range fits the caller's buffer and the command's limit.
Result checkFsRequest(Handle process, const RoProcessMemoryRequest& request, u64 limit, u64 capacity) {
    u64 process_id = 0;
    u64 program_id = 0;
    Result rc = svcGetProcessId(&process_id, process);
    if (R_SUCCEEDED(rc))
        rc = svcGetInfo(&program_id, InfoType_ProgramId, process, 0);
    if (R_FAILED(rc))
        return rc;

    if (program_id != FilesystemProgramId || request.process_id != process_id || !request.size ||
        request.size > limit || request.size > capacity || request.address > UINT64_MAX - request.size)
        return RoResult_BadRequest;
    return 0;
}

/// Checks that the range lies in one block of FS code memory: static or
/// mutable code for a read, writable mutable code for a write.
Result checkCodeBlock(Handle process, const RoProcessMemoryRequest& request, bool write) {
    MemoryInfo info = {};
    u32 page = 0;
    const Result rc = svcQueryProcessMemory(&info, &page, process, request.address);
    if (R_FAILED(rc))
        return rc;

    const bool inside = request.address >= info.addr && request.size <= info.size &&
                        request.address - info.addr <= info.size - request.size;
    const bool code = write ? (info.type == MemType_CodeMutable && (info.perm & Perm_W))
                            : (info.type == MemType_CodeStatic || info.type == MemType_CodeMutable);
    if (!inside || !code || info.attr)
        return RoResult_BadRequest;
    return 0;
}

/// The pages of a range, mapped into RO.
struct MappedRange {
    void* local;
    u64 page_address;
    u64 mapping_size;
    u8* bytes; ///< The range itself, within the mapped pages.
};

Result mapRange(Handle process, u64 address, u64 size, MappedRange* out) {
    const u64 page_address = address & ~(PageSize - 1);
    const u64 within_page = address - page_address;
    const u64 mapping_size = (within_page + size + PageSize - 1) & ~(PageSize - 1);

    virtmemLock();
    void* local = virtmemFindAslr(mapping_size, PageSize);
    if (!local) {
        virtmemUnlock();
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    const Result rc = svcMapProcessMemory(local, process, page_address, mapping_size);
    virtmemUnlock();
    if (R_FAILED(rc))
        return rc;

    *out = MappedRange{local, page_address, mapping_size, static_cast<u8*>(local) + within_page};
    return 0;
}

Result unmapRange(Handle process, const MappedRange& range) {
    return svcUnmapProcessMemory(range.local, process, range.page_address, range.mapping_size);
}

Result readFsMemory(Handle process, const RoProcessMemoryRequest& request, void* output, u64 capacity) {
    Result rc = checkFsRequest(process, request, MaximumReadSize, capacity);
    if (R_SUCCEEDED(rc))
        rc = checkCodeBlock(process, request, false);
    MappedRange range;
    if (R_SUCCEEDED(rc))
        rc = mapRange(process, request.address, request.size, &range);
    if (R_FAILED(rc))
        return rc;

    std::memcpy(output, range.bytes, request.size);
    return unmapRange(process, range);
}

Result writeFsMemory(Handle process, const RoProcessMemoryRequest& request, const void* input, u64 capacity) {
    Result rc = checkFsRequest(process, request, MaximumWriteSize, capacity);
    if (R_SUCCEEDED(rc))
        rc = checkCodeBlock(process, request, true);
    MappedRange range;
    if (R_SUCCEEDED(rc))
        rc = mapRange(process, request.address, request.size, &range);
    if (R_FAILED(rc))
        return rc;

    std::memcpy(range.bytes, input, request.size);
    armDCacheFlush(range.bytes, request.size);
    return unmapRange(process, range);
}

/// The CMIF header, or null when it does not fit with @p payload_size bytes
/// after it.
const CmifInHeader* getHeader(void* message, const HipcParsedRequest& request, size_t payload_size) {
    const u8* end = reinterpret_cast<const u8*>(request.data.data_words + request.meta.num_data_words);
    const auto* header = static_cast<const CmifInHeader*>(cmifGetAlignedDataStart(request.data.data_words, message));
    if (end > static_cast<const u8*>(message) + MessageSize ||
        reinterpret_cast<const u8*>(header + 1) + payload_size > end)
        return nullptr;
    return header;
}

/// True for a Request without a PID or descriptors other than the given buffers.
bool hasShape(const HipcParsedRequest& request, u32 copy_handles, u32 send_buffers, u32 recv_buffers) {
    const HipcMetadata& meta = request.meta;
    return meta.type == CmifCommandType_Request && !meta.send_pid &&
           meta.num_copy_handles == copy_handles && !meta.num_move_handles &&
           !meta.num_send_statics && meta.num_send_buffers == send_buffers &&
           meta.num_recv_buffers == recv_buffers && !meta.num_exch_buffers && !meta.num_recv_statics;
}

/// Answers RoDiagnosticsCommand, if that is the request.
bool serveDiagnostics(void* message, const HipcParsedRequest& request) {
    const CmifInHeader* header = getHeader(message, request, 0);
    if (!header || !hasShape(request, 0, 0, 1) || header->magic != CMIF_IN_HEADER_MAGIC ||
        header->command_id != RoDiagnosticsCommand)
        return false;

    const RoDiagnostics diagnostics = roGetDiagnostics();
    void* output = hipcGetBufferAddress(&request.data.recv_buffers[0]);
    const u64 capacity = hipcGetBufferSize(&request.data.recv_buffers[0]);
    Result rc = RoResult_BadRequest;
    if (output && capacity >= sizeof(diagnostics)) {
        std::memcpy(output, &diagnostics, sizeof(diagnostics));
        rc = 0;
    }
    roWriteReply(message, rc, 0, false);
    return true;
}

/// Runs a read or write request, or returns RoResult_BadRequest for any other.
Result runMemoryCommand(void* message, const HipcParsedRequest& request) {
    const CmifInHeader* header = getHeader(message, request, sizeof(RoProcessMemoryRequest));
    if (!header || header->magic != CMIF_IN_HEADER_MAGIC)
        return RoResult_BadRequest;

    const bool read = header->command_id == RoProcessReadCommand;
    const bool write = header->command_id == RoProcessWriteCommand;
    if ((!read && !write) || !hasShape(request, 1, write ? 1 : 0, read ? 1 : 0))
        return RoResult_BadRequest;

    const Handle process = request.data.copy_handles[0];
    if (process == INVALID_HANDLE)
        return RoResult_BadRequest;

    RoProcessMemoryRequest args;
    std::memcpy(&args, header + 1, sizeof(args));
    if (read) {
        return readFsMemory(process, args, hipcGetBufferAddress(&request.data.recv_buffers[0]),
                            hipcGetBufferSize(&request.data.recv_buffers[0]));
    }
    return writeFsMemory(process, args, hipcGetBufferAddress(&request.data.send_buffers[0]),
                         hipcGetBufferSize(&request.data.send_buffers[0]));
}


// ---------------------------------------------------------------------------
// ns2jb proof commands, merged into the full kaiHEN RO frontend.
// These keep the proof payload's request/reply layout (PID descriptor + one
// copied process handle, values at reply+0x30) so CFS can run the same
// fsread/fspatch/f s-execute sequence.
// ---------------------------------------------------------------------------

constexpr u64 ProofSelfProcess = 0xffff8001ULL;
constexpr u64 ProofPage = 0x1000;
constexpr u64 ProofMaxRead = 128;
constexpr u64 ProofPatchSize = 16;

void copyInfo(u64* out, const MemoryInfo& info) {
    out[0] = info.addr;
    out[1] = info.size;
    out[2] = info.type | (static_cast<u64>(info.attr) << 32);
    out[3] = info.perm | (static_cast<u64>(info.ipc_refcount) << 32);
    out[4] = info.device_refcount;
}

u64 getInfoValue(u32 type, Handle handle) {
    u64 value = 0;
    return R_SUCCEEDED(svcGetInfo(&value, type, handle, 0)) ? value : 0;
}

u64 proofFreeAddress(Handle handle, u64 size) {
    const u64 begin = getInfoValue(12, handle);
    const u64 extent = getInfoValue(13, handle);
    const u64 alias = getInfoValue(2, handle);
    const u64 aliasSize = getInfoValue(3, handle);
    const u64 heap = getInfoValue(4, handle);
    const u64 heapSize = getInfoValue(5, handle);
    if (!extent || begin > UINT64_MAX - extent)
        return 0;
    const u64 end = begin + extent;
    u64 at = begin ? begin : ProofPage;
    for (u32 i = 0; i < 256 && at < end; i++) {
        MemoryInfo info = {};
        u32 page = 0;
        const Result rc = handle == ProofSelfProcess
            ? svcQueryMemory(&info, &page, at)
            : svcQueryProcessMemory(&info, &page, handle, at);
        if (R_FAILED(rc) || !info.size || info.addr > UINT64_MAX - info.size ||
            info.addr + info.size <= at)
            return 0;
        const u64 next = info.addr + info.size;
        if (at < alias + aliasSize && at + size > alias) {
            at = alias + aliasSize;
            continue;
        }
        if (at < heap + heapSize && at + size > heap) {
            at = heap + heapSize;
            continue;
        }
        if (info.type == MemType_Unmapped && at + size <= next && at + size <= end)
            return at;
        at = next;
    }
    return 0;
}

void writeProofReply(void* base, Result rc, const u64* values, u32 count,
                     const void* extra = nullptr, u32 extraBytes = 0) {
    auto* p = static_cast<u8*>(base);
    std::memset(p, 0, MessageSize);
    const u32 bytes = count * sizeof(u64) + extraBytes;
    *reinterpret_cast<u32*>(p + 4) = 0x80000000u | ((32 + bytes + 3) / 4);
    *reinterpret_cast<u32*>(p + 8) = 1; // kernel inserts our PID
    *reinterpret_cast<u32*>(p + 0x20) = 0x4f434653u; // SFCO
    *reinterpret_cast<u32*>(p + 0x28) = rc;
    std::memcpy(p + 0x30, values, count * sizeof(u64));
    if (extraBytes)
        std::memcpy(p + 0x30 + count * sizeof(u64), extra, extraBytes);
}

bool parseProofRequest(void* message, const HipcParsedRequest& request,
                       u32& command, Handle& process, u64* args, u32& argCount) {
    if (request.meta.type != CmifCommandType_Request || !request.meta.send_pid ||
        request.meta.num_copy_handles != 1 || request.meta.num_move_handles ||
        request.meta.num_send_buffers || request.meta.num_recv_buffers ||
        request.meta.num_send_statics || request.meta.num_recv_statics ||
        request.meta.num_exch_buffers)
        return false;
    const u8* end = reinterpret_cast<const u8*>(request.data.data_words +
        request.meta.num_data_words);
    const auto* header = static_cast<const CmifInHeader*>(
        cmifGetAlignedDataStart(request.data.data_words, message));
    if (reinterpret_cast<const u8*>(header + 1) > end ||
        header->magic != CMIF_IN_HEADER_MAGIC)
        return false;
    const u8* input = reinterpret_cast<const u8*>(header + 1);
    const u32 bytes = static_cast<u32>(end - input);
    // The proof request length includes the CMIF header words beyond the
    // arguments; 8 arguments arrive as 80 bytes (10 u64), not 64.
    if (bytes < sizeof(u64) || bytes > 10 * sizeof(u64))
        return false;
    command = header->command_id;
    process = request.data.copy_handles[0];
    // rocmd writes input[0]=pid directly at packet+0x30; the PID descriptor
    // lives in the HIPC special header, not in this payload.
    argCount = bytes / sizeof(u64);
    for (u32 i = 0; i < argCount && i < 8; i++)
        std::memcpy(&args[i], input + i * sizeof(u64), sizeof(u64));
    return true;
}

Result proofRead(Handle process, const u64* args, u64* out, u8* data, u32& dataBytes) {
    RoProcessMemoryRequest request = {args[0], args[1], args[2], args[3]};
    u64 pid = 0, program = 0;
    const Result pidRc = svcGetProcessId(&pid, process);
    const Result programRc = svcGetInfo(&program, InfoType_ProgramId, process, 0);
    out[0] = pid;
    out[1] = program;
    out[2] = static_cast<u64>(pidRc) | (static_cast<u64>(programRc) << 32);
    if (R_FAILED(pidRc)) return pidRc;
    if (R_FAILED(programRc)) return programRc;
    Result rc = checkFsRequest(process, request, ProofMaxRead, ProofMaxRead);
    if (R_SUCCEEDED(rc))
        rc = checkCodeBlock(process, request, false);
    MappedRange range;
    if (R_SUCCEEDED(rc))
        rc = mapRange(process, request.address, request.size, &range);
    if (R_FAILED(rc))
        return rc;
    std::memcpy(data, range.bytes, request.size);
    out[3] = 0;
    out[4] = 0;
    out[5] = unmapRange(process, range);
    out[6] = request.size;
    dataBytes = static_cast<u32>(request.size);
    return 0;
}

Result proofPatch(Handle process, const u64* args, u64* out) {
    u64 pid = 0, program = 0;
    const Result pidRc = svcGetProcessId(&pid, process);
    const Result programRc = svcGetInfo(&program, InfoType_ProgramId, process, 0);
    out[0] = pid;
    out[1] = program;
    out[2] = static_cast<u64>(pidRc) | (static_cast<u64>(programRc) << 32);
    if (R_FAILED(pidRc)) return pidRc;
    if (R_FAILED(programRc)) return programRc;
    if (args[2] != ProofPatchSize || (args[1] & 3) ||
        (args[1] & (ProofPage - 1)) + ProofPatchSize > ProofPage)
        return RoResult_BadRequest;
    MemoryInfo info = {};
    u32 page = 0;
    Result rc = svcQueryProcessMemory(&info, &page, process, args[1]);
    if (R_FAILED(rc))
        return rc;
    if (!(info.perm & Perm_X) || info.attr ||
        args[1] < info.addr || args[1] + ProofPatchSize > info.addr + info.size)
        return RoResult_BadRequest;
    MappedRange range;
    rc = mapRange(process, args[1] & ~(ProofPage - 1), ProofPage, &range);
    out[4] = rc;
    if (R_FAILED(rc))
        return rc;
    const auto* expected = reinterpret_cast<const u8*>(&args[4]);
    const auto* replacement = reinterpret_cast<const u8*>(&args[6]);
    u8* mapped = range.bytes + (args[1] & (ProofPage - 1));
    out[6] = std::memcmp(mapped, expected, ProofPatchSize) == 0 ? 1 : 0;
    if (!out[6]) {
        out[8] = unmapRange(process, range);
        return RoResult_BadRequest;
    }
    std::memcpy(mapped, replacement, ProofPatchSize);
    armDCacheFlush(mapped, ProofPatchSize);
    out[7] = std::memcmp(mapped, replacement, ProofPatchSize) == 0 ? 1 : 0;
    out[8] = unmapRange(process, range);
    return out[7] ? 0 : RoResult_BadRequest;
}

Result proofMapCode(Handle process, const u64* args, u64* out) {
    const u64 source = args[1], destination = args[2], size = args[3];
    if ((source | destination) & (ProofPage - 1) || size != ProofPage)
        return RoResult_BadRequest;
    MemoryInfo sourceInfo = {};
    u32 page = 0;
    Result rc = svcQueryProcessMemory(&sourceInfo, &page, process, source);
    if (R_FAILED(rc)) return rc;
    if (sourceInfo.type != MemType_Heap || sourceInfo.perm != Perm_Rw ||
        sourceInfo.attr || sourceInfo.ipc_refcount || sourceInfo.device_refcount ||
        source + size > sourceInfo.addr + sourceInfo.size)
        return RoResult_BadRequest;
    MemoryInfo target = {};
    rc = svcQueryProcessMemory(&target, &page, process, destination);
    if (R_FAILED(rc)) return rc;
    if (target.type != MemType_Unmapped || destination + size > target.addr + target.size)
        return RoResult_BadRequest;
    out[3] = svcMapProcessCodeMemory(process, destination, source, size);
    if (R_FAILED(out[3])) return out[3];
    out[4] = svcSetProcessMemoryPermission(process, destination, size, Perm_Rx);
    if (R_FAILED(out[4]))
        out[5] = svcUnmapProcessCodeMemory(process, destination, source, size);
    return out[4];
}

Result proofUnmapCode(Handle process, const u64* args) {
    const u64 source = args[1], destination = args[2], size = args[3];
    if ((source | destination) & (ProofPage - 1) || size != ProofPage)
        return RoResult_BadRequest;
    return svcUnmapProcessCodeMemory(process, destination, source, size);
}

Result proofPermission(Handle process, const u64* args, u64* out) {
    const u64 address = args[1], size = args[2], permission = args[3];
    if ((address | size) & (ProofPage - 1) || !size || size > 0x4000000 ||
        (permission != 4 && permission != 5))
        return RoResult_BadRequest;
    MemoryInfo info = {};
    u32 page = 0;
    Result rc = svcQueryProcessMemory(&info, &page, process, address);
    if (R_FAILED(rc)) return rc;
    if ((info.type != MemType_CodeStatic && info.type != MemType_CodeMutable) ||
        info.attr || (info.perm != 4 && info.perm != 5) ||
        address + size > info.addr + info.size)
        return RoResult_BadRequest;
    out[3] = info.perm;
    out[4] = svcSetProcessMemoryPermission(process, address, size, permission);
    if (R_FAILED(out[4])) return out[4];
    return 0;
}

bool roProofDispatch(void* message, const HipcParsedRequest& request) {
    u32 command = 0, argCount = 0;
    Handle process = INVALID_HANDLE;
    u64 args[8] = {};
    if (!parseProofRequest(message, request, command, process, args, argCount))
        return false;
    u64 out[16] = {};
    u8 data[ProofMaxRead] = {};
    u32 dataBytes = 0;
    Result rc = RoResult_BadRequest;
    switch (command) {
    case 0x524f0010: {
        u64 pid = 0, program = 0;
        const Result pidRc = svcGetProcessId(&pid, process);
        const Result programRc = svcGetInfo(&program, InfoType_ProgramId, process, 0);
        out[0] = pid; out[1] = program;
        out[2] = static_cast<u64>(pidRc) | (static_cast<u64>(programRc) << 32);
        if (R_FAILED(pidRc)) { rc = pidRc; break; }
        if (R_FAILED(programRc)) { rc = programRc; break; }
        MemoryInfo info = {}; u32 page = 0;
        rc = svcQueryProcessMemory(&info, &page, process, args[1]);
        out[3] = rc;
        copyInfo(out + 4, info);
        out[9] = getInfoValue(12, process);
        out[10] = getInfoValue(13, process);
        out[11] = proofFreeAddress(process, ProofPage);
        out[12] = proofFreeAddress(ProofSelfProcess, ProofPage);
        writeProofReply(message, rc, out, 13);
        return true;
    }
    case 0x524f0011: {
        rc = proofRead(process, args, out, data, dataBytes);
        writeProofReply(message, rc, out, 7, data, dataBytes);
        return true;
    }
    case 0x524f0012:
        rc = proofMapCode(process, args, out);
        writeProofReply(message, rc, out, 6);
        return true;
    case 0x524f0013:
        rc = proofUnmapCode(process, args);
        writeProofReply(message, rc, out, 4);
        return true;
    case 0x524f0014:
        rc = proofPatch(process, args, out);
        writeProofReply(message, rc, out, 10);
        return true;
    case 0x524f0015:
        rc = proofPermission(process, args, out);
        writeProofReply(message, rc, out, 8);
        return true;
    case 0x524f0019: {
        // HEN's GameArm phase/result (kaiHEN control command 8).  Diagnostic
        // only: it tells us whether the arm is waiting for R, parking, or
        // faulted after the bootstrap returned.
        HenGameStatus status = {};
        rc = roControlGameStatus(&status);
        out[0] = status.phase;
        out[1] = static_cast<u32>(status.result);
        out[2] = status.serial;
        out[3] = status.mounts;
        out[4] = status.process_id;
        writeProofReply(message, rc, out, 5);
        return true;
    }
    default:
        return false;
    }
    return true;
}

void closeRequestHandles(const HipcParsedRequest& request) {
    for (u32 i = 0; i < request.meta.num_copy_handles; i++) {
        if (request.data.copy_handles[i] != INVALID_HANDLE)
            svcCloseHandle(request.data.copy_handles[i]);
    }
    for (u32 i = 0; i < request.meta.num_move_handles; i++) {
        if (request.data.move_handles[i] != INVALID_HANDLE)
            svcCloseHandle(request.data.move_handles[i]);
    }
}

} // namespace

void roFsMemoryDispatch(void* message) {
    if (roReplyQueryPointerBufferSize(message))
        return;

    const HipcParsedRequest request = hipcParseRequest(message);
    if (serveDiagnostics(message, request))
        return;
    if (roProofDispatch(message, request)) {
        closeRequestHandles(request);
        return;
    }

    const Result rc = runMemoryCommand(message, request);
    closeRequestHandles(request);
    roWriteReply(message, rc, 0, false);
}
