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

#include "handoff_broker.hpp"
#include "resident_adapter.hpp"

#if defined(LAYEREDFS_BUILTIN)
extern "C" __attribute__((visibility("hidden"))) std::uint32_t
layeredfsCloseHandle(std::uint32_t handle);
#endif

namespace LayeredFs {
namespace {

constexpr std::uint32_t CmifInMagic = 0x49434653u;  // "SFCI"
constexpr std::uint32_t CmifOutMagic = 0x4f434653u; // "SFCO"
constexpr std::uint32_t ResultBadInput = 345u | (4u << 9);
constexpr std::uint32_t ResultNotFound = 345u | (11u << 9);
constexpr std::uint32_t ResultInvalidSize = 0x1940au;
constexpr std::uint32_t ResultInvalidMagic = 0x1a60au;
constexpr std::uint32_t ResultUnknownCommand = 0x1ba0au;
constexpr std::uint8_t HandleAttrCopy = 1;
constexpr std::uint8_t HandleAttrMove = 2;

constexpr HandoffCmifMeta PutMeta = {
    0x18, 0x10, 1, 0, 0, 0, 1, 0, {}, {HandleAttrCopy}, {},
};

constexpr HandoffCmifMeta TakeMeta = {
    0x10, 0x10, 1, 0, 0, 0, 0, 1, {}, {}, {HandleAttrMove},
};

constexpr HandoffCmifMeta CancelMeta = {
    0x10, 0x10, 1, 0, 0, 0, 0, 0, {}, {}, {},
};

std::uint32_t readU32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
        (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}

std::uint64_t readU64(const std::uint8_t* p) {
    return std::uint64_t(readU32(p)) | (std::uint64_t(readU32(p + 4)) << 32);
}

void writeU32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xffu);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
}

void writeOutHeader(std::uint8_t* out, std::uint32_t result) {
    writeU32(out + 0, CmifOutMagic);
    writeU32(out + 4, 0);
    writeU32(out + 8, result);
    writeU32(out + 12, 0);
}

void acquireLock(HandoffBrokerState* state) {
    while (__atomic_exchange_n(&state->lock, 1u, __ATOMIC_ACQUIRE) != 0) {
#if defined(__aarch64__) && !defined(__APPLE__)
        __asm__ volatile("yield" ::: "memory");
#endif
    }
}

void releaseLock(HandoffBrokerState* state) {
    __atomic_store_n(&state->lock, 0u, __ATOMIC_RELEASE);
}

std::uint32_t sendErrorReply(ServerMessageProcessor* processor,
                             std::uint32_t result) {
    HandoffCmifSpan out = {};
    processor->vtable->prepare_for_error_reply(processor, &out, 0x10, result);
    if (!out.ptr || out.size < 0x10)
        return ResultInvalidSize;
    writeOutHeader(out.ptr, result);
    processor->vtable->commit_reply(processor);
    return 0;
}

std::uint32_t sendSuccessReply(ServerMessageProcessor* processor,
                               std::uint32_t out_move_handle,
                               HandoffCloseHandleFn close_handle) {
    HandoffCmifSpan out = {};
    processor->vtable->begin_prepare_for_reply(processor, &out);
    if (!out.ptr || out.size < 0x10) {
        if (out_move_handle && close_handle)
            close_handle(out_move_handle);
        return ResultInvalidSize;
    }
    if (out_move_handle) {
        HandoffHandleRecord record = {out_move_handle, 1, {}};
        processor->vtable->set_out_handles(processor, &record);
    }
    writeOutHeader(out.ptr, 0);
    processor->vtable->commit_reply(processor);
    return 0;
}

std::uint32_t handlePut(HandoffBrokerState* state,
                        ServerMessageProcessor* processor,
                        const HandoffCmifSpan* in_span,
                        HandoffCloseHandleFn close_handle) {
    const std::uint32_t prep =
        processor->vtable->prepare_for_process(processor, &PutMeta);
    if (prep)
        return prep;

    std::uint64_t caller_pid = 0;
    const std::uint32_t pid_rc =
        processor->vtable->get_in_client_process_id(processor, &caller_pid);

    HandoffHandleRecord incoming = {};
    const std::uint32_t handle_rc =
        processor->vtable->get_in_handles(processor, &incoming);
    if (pid_rc || handle_rc) {
        if (incoming.handle && close_handle)
            close_handle(incoming.handle);
        return pid_rc ? pid_rc : handle_rc;
    }

    const std::uint64_t target_pid =
        in_span->size >= 0x18 ? readU64(in_span->ptr + 0x10) : 0;
    const std::uint64_t hen_pid =
        state ? __atomic_load_n(&state->hen_pid, __ATOMIC_ACQUIRE) : 0;
    if (!state || !hen_pid || caller_pid != hen_pid || !target_pid ||
        !incoming.handle) {
        if (incoming.handle && close_handle)
            close_handle(incoming.handle);
        return sendErrorReply(processor, ResultBadInput);
    }

    acquireLock(state);
    const std::uint32_t displaced = state->handle;
    state->target_pid = target_pid;
    state->handle = incoming.handle;
    releaseLock(state);

    if (displaced && close_handle)
        close_handle(displaced);
    return sendSuccessReply(processor, 0, close_handle);
}

std::uint32_t handleTake(HandoffBrokerState* state,
                         ServerMessageProcessor* processor,
                         HandoffCloseHandleFn close_handle) {
    const std::uint32_t prep =
        processor->vtable->prepare_for_process(processor, &TakeMeta);
    if (prep)
        return prep;

    std::uint64_t caller_pid = 0;
    const std::uint32_t pid_rc =
        processor->vtable->get_in_client_process_id(processor, &caller_pid);
    if (pid_rc)
        return pid_rc;

    if (!state || !caller_pid)
        return sendErrorReply(processor, ResultNotFound);

    std::uint32_t taken = 0;
    acquireLock(state);
    if (state->target_pid == caller_pid && state->handle) {
        taken = state->handle;
        state->handle = 0;
        state->target_pid = 0;
    }
    releaseLock(state);

    if (!taken)
        return sendErrorReply(processor, ResultNotFound);
    return sendSuccessReply(processor, taken, close_handle);
}

std::uint32_t handleCancel(HandoffBrokerState* state,
                           ServerMessageProcessor* processor,
                           HandoffCloseHandleFn close_handle) {
    const std::uint32_t prep =
        processor->vtable->prepare_for_process(processor, &CancelMeta);
    if (prep)
        return prep;

    std::uint64_t caller_pid = 0;
    const std::uint32_t pid_rc =
        processor->vtable->get_in_client_process_id(processor, &caller_pid);
    if (pid_rc)
        return pid_rc;

    const std::uint64_t hen_pid =
        state ? __atomic_load_n(&state->hen_pid, __ATOMIC_ACQUIRE) : 0;
    if (!state || !hen_pid || caller_pid != hen_pid)
        return sendErrorReply(processor, ResultBadInput);

    acquireLock(state);
    const std::uint32_t abandoned = state->handle;
    state->handle = 0;
    state->target_pid = 0;
    releaseLock(state);

    if (abandoned && close_handle)
        close_handle(abandoned);
    return sendSuccessReply(processor, 0, close_handle);
}

} // namespace

std::uint32_t processHandoffMessage(HandoffBrokerState* state,
                                    ServerMessageProcessor* processor,
                                    const HandoffCmifSpan* in_span,
                                    HandoffCloseHandleFn close_handle) {
    if (!processor || !processor->vtable || !in_span || !in_span->ptr ||
        in_span->size < 0x10)
        return ResultInvalidSize;
    if (readU32(in_span->ptr) != CmifInMagic)
        return ResultInvalidMagic;

    const std::uint32_t command = readU32(in_span->ptr + 8);
    if (command == HandoffCommandPut)
        return handlePut(state, processor, in_span, close_handle);
    if (command == HandoffCommandTake)
        return handleTake(state, processor, close_handle);
    if (command == HandoffCommandCancel)
        return handleCancel(state, processor, close_handle);
    return ResultUnknownCommand;
}

} // namespace LayeredFs

#if defined(LAYEREDFS_BUILTIN)
extern "C" std::uint32_t layeredfsHandleHandoffMessage(
    void*, LayeredFs::ServerMessageProcessor* processor,
    const LayeredFs::HandoffCmifSpan* in_span) {
    auto* root = reinterpret_cast<LayeredFs::ResidentRoot*>(
        const_cast<LayeredFs::ResidentContext*>(layeredfsContext));
    LayeredFs::HandoffBrokerState* state = root ? &root->handoff : nullptr;
    return LayeredFs::processHandoffMessage(state, processor, in_span,
                                            layeredfsCloseHandle);
}
#endif
