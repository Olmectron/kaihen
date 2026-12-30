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

// One-slot session-handle broker inside FS (IFileSystemProxy::ProcessMessage)
// for multi-core plugins that cannot register mig:usr in SM space 1.
//
// HEN arms the slot with the target plugin's PID and a COPY of an unnamed
// server session (HandoffCommandPut), starts the plugin, and drives the
// existing AdoptHandles protocol on the client end. The plugin claims the
// server end via its native fsp-srv client permission (HandoffCommandTake,
// out MOVE handle), authenticated by the kernel-stamped HIPC caller PID.
// HandoffCommandCancel closes an unclaimed handle on timeout, crash, or HEN
// reload so FS never leaks a handle and never touches its shared SM session.
#pragma once

#include <cstddef>
#include <cstdint>

namespace LayeredFs {

inline constexpr std::uint32_t HandoffCommandPut = 0x4b480001u;
inline constexpr std::uint32_t HandoffCommandTake = 0x4b480002u;
inline constexpr std::uint32_t HandoffCommandCancel = 0x4b480003u;

/// Mutable broker state stored in ResidentRoot (FS heap).
struct HandoffBrokerState {
    std::uint64_t hen_pid;
    std::uint64_t target_pid;
    std::uint32_t handle;
    std::uint32_t lock;
};
static_assert(sizeof(HandoffBrokerState) == 24);

/// Span passed into and out of FS's ServerMessageProcessor methods.
struct HandoffCmifSpan {
    std::uint8_t* ptr;
    std::uint64_t size;
};
static_assert(sizeof(HandoffCmifSpan) == 16);

/// Layout of nn::sf::cmif::CmifMessageMeta in Switch 2 23.0.1 FS.
struct HandoffCmifMeta {
    std::uint16_t in_raw_size;
    std::uint16_t out_raw_size;
    std::uint8_t in_send_pid;
    std::uint8_t num_buffers;
    std::uint8_t in_num_objects;
    std::uint8_t out_num_objects;
    std::uint8_t in_num_handles;
    std::uint8_t out_num_handles;
    std::uint8_t buffer_attrs[8];
    std::uint8_t in_handle_attrs[8];
    std::uint8_t out_handle_attrs[8];
};
static_assert(sizeof(HandoffCmifMeta) == 34);
static_assert(offsetof(HandoffCmifMeta, in_send_pid) == 4);
static_assert(offsetof(HandoffCmifMeta, in_num_handles) == 8);
static_assert(offsetof(HandoffCmifMeta, out_num_handles) == 9);
static_assert(offsetof(HandoffCmifMeta, in_handle_attrs) == 18);
static_assert(offsetof(HandoffCmifMeta, out_handle_attrs) == 26);

/// Layout of nn::sf::NativeHandle passed to GetInHandles / SetOutHandles.
struct HandoffHandleRecord {
    std::uint32_t handle;
    std::uint8_t owned;
    std::uint8_t padding[3];
};
static_assert(sizeof(HandoffHandleRecord) == 8);

/// Virtual table shared by FS's HipcServerMessageProcessor and
/// DomainServerMessageProcessor.
struct ServerMessageProcessorVtable {
    std::uint32_t (*prepare_for_process)(void* processor,
                                         const HandoffCmifMeta* meta);
    std::uint32_t (*get_in_client_process_id)(void* processor,
                                              std::uint64_t* out_pid);
    void* get_in_objects;
    std::uint32_t (*get_in_handles)(void* processor,
                                    HandoffHandleRecord* out_handles);
    void* get_in_buffers;
    void (*begin_prepare_for_reply)(void* processor,
                                    HandoffCmifSpan* out_raw);
    void* prepare_for_reply;
    void* set_out_objects;
    void (*set_out_handles)(void* processor, HandoffHandleRecord* in_handles);
    void (*prepare_for_error_reply)(void* processor, HandoffCmifSpan* out_raw,
                                    std::uint64_t size, std::uint32_t result);
    void (*commit_reply)(void* processor);
};
static_assert(offsetof(ServerMessageProcessorVtable, prepare_for_process) ==
              0x00);
static_assert(offsetof(ServerMessageProcessorVtable,
                       get_in_client_process_id) == 0x08);
static_assert(offsetof(ServerMessageProcessorVtable, get_in_handles) == 0x18);
static_assert(offsetof(ServerMessageProcessorVtable,
                       begin_prepare_for_reply) == 0x28);
static_assert(offsetof(ServerMessageProcessorVtable, set_out_handles) == 0x40);
static_assert(offsetof(ServerMessageProcessorVtable,
                       prepare_for_error_reply) == 0x48);
static_assert(offsetof(ServerMessageProcessorVtable, commit_reply) == 0x50);

struct ServerMessageProcessor {
    const ServerMessageProcessorVtable* vtable;
};

using HandoffCloseHandleFn = std::uint32_t (*)(std::uint32_t handle);

/// Serves HandoffCommandPut, HandoffCommandTake, or HandoffCommandCancel.
/// Returns 0 once a CMIF reply has been committed, or a framework Result if
/// the message was rejected before reply preparation.
std::uint32_t processHandoffMessage(HandoffBrokerState* state,
                                    ServerMessageProcessor* processor,
                                    const HandoffCmifSpan* in_span,
                                    HandoffCloseHandleFn close_handle);

} // namespace LayeredFs
