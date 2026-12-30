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

// Host test of the one-slot FS handoff broker state machine and CMIF
// processor interaction.
#include "handoff_broker.hpp"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace LayeredFs;

namespace {

constexpr std::uint32_t CmifInMagic = 0x49434653u;
constexpr std::uint32_t CmifOutMagic = 0x4f434653u;
constexpr std::uint32_t ResultBadInput = 345u | (4u << 9);
constexpr std::uint32_t ResultNotFound = 345u | (11u << 9);
constexpr std::uint32_t ResultInvalidMessage = 0x3480bu;
constexpr std::uint32_t ResultInvalidSize = 0x1940au;
constexpr std::uint32_t ResultInvalidMagic = 0x1a60au;
constexpr std::uint32_t ResultUnknownCommand = 0x1ba0au;

struct FakeProcessor {
    const ServerMessageProcessorVtable* vtable;
    std::uint64_t caller_pid = 0;
    std::uint32_t in_handle = 0;
    std::uint32_t prep_rc = 0;
    bool short_reply = false;

    HandoffCmifMeta last_meta = {};
    bool prepared = false;
    bool reply_started = false;
    bool error_reply_started = false;
    std::uint32_t error_reply_rc = 0;
    bool committed = false;
    std::uint32_t out_handle = 0;
    std::uint8_t reply_buf[0x20] = {};
};

std::vector<std::uint32_t> g_closed_handles;

std::uint32_t fakeCloseHandle(std::uint32_t handle) {
    g_closed_handles.push_back(handle);
    return 0;
}

std::uint32_t fakePrepareForProcess(void* raw, const HandoffCmifMeta* meta) {
    auto* p = static_cast<FakeProcessor*>(raw);
    p->last_meta = *meta;
    if (p->prep_rc)
        return p->prep_rc;
    p->prepared = true;
    return 0;
}

std::uint32_t fakeGetInClientProcessId(void* raw, std::uint64_t* out_pid) {
    auto* p = static_cast<FakeProcessor*>(raw);
    assert(p->prepared && p->last_meta.in_send_pid == 1);
    *out_pid = p->caller_pid;
    return 0;
}

std::uint32_t fakeGetInHandles(void* raw, HandoffHandleRecord* out_handles) {
    auto* p = static_cast<FakeProcessor*>(raw);
    assert(p->prepared && p->last_meta.in_num_handles == 1 &&
           p->last_meta.in_handle_attrs[0] == 1);
    assert(out_handles->handle == 0 && out_handles->owned == 0);
    out_handles->handle = p->in_handle;
    out_handles->owned = 1;
    return 0;
}

void fakeBeginPrepareForReply(void* raw, HandoffCmifSpan* out_raw) {
    auto* p = static_cast<FakeProcessor*>(raw);
    assert(p->prepared && !p->reply_started && !p->error_reply_started);
    p->reply_started = true;
    std::memset(p->reply_buf, 0, sizeof(p->reply_buf));
    out_raw->ptr = p->reply_buf;
    out_raw->size = p->short_reply ? 8 : 0x10;
}

void fakeSetOutHandles(void* raw, HandoffHandleRecord* in_handles) {
    auto* p = static_cast<FakeProcessor*>(raw);
    // Matches FS's HipcServerMessageProcessor::SetOutHandles contract:
    // BeginPrepareForReply must run first, and out MOVE requires owned == 1.
    assert(p->reply_started && p->last_meta.out_num_handles == 1 &&
           p->last_meta.out_handle_attrs[0] == 2);
    assert((in_handles->owned & 1) != 0);
    p->out_handle = in_handles->handle;
    in_handles->handle = 0;
    in_handles->owned = 0;
}

void fakePrepareForErrorReply(void* raw, HandoffCmifSpan* out_raw,
                              std::uint64_t size, std::uint32_t result) {
    auto* p = static_cast<FakeProcessor*>(raw);
    assert(p->prepared && !p->reply_started && !p->error_reply_started);
    assert(size == 0x10);
    p->error_reply_started = true;
    p->error_reply_rc = result;
    std::memset(p->reply_buf, 0, sizeof(p->reply_buf));
    out_raw->ptr = p->reply_buf;
    out_raw->size = p->short_reply ? 8 : size;
}

void fakeCommitReply(void* raw) {
    auto* p = static_cast<FakeProcessor*>(raw);
    assert(p->reply_started || p->error_reply_started);
    p->committed = true;
}

constexpr ServerMessageProcessorVtable FakeVtable = {
    fakePrepareForProcess,
    fakeGetInClientProcessId,
    nullptr,
    fakeGetInHandles,
    nullptr,
    fakeBeginPrepareForReply,
    nullptr,
    nullptr,
    fakeSetOutHandles,
    fakePrepareForErrorReply,
    fakeCommitReply,
};

std::uint32_t replyResult(const FakeProcessor& proc) {
    std::uint32_t magic = 0;
    std::uint32_t rc = 0;
    std::memcpy(&magic, proc.reply_buf + 0, sizeof(magic));
    std::memcpy(&rc, proc.reply_buf + 8, sizeof(rc));
    assert(magic == CmifOutMagic);
    return rc;
}

std::vector<std::uint8_t> makeRequest(std::uint32_t command,
                                      std::uint64_t payload,
                                      bool has_payload) {
    std::vector<std::uint8_t> buf(has_payload ? 0x18 : 0x10, 0);
    std::memcpy(buf.data() + 0, &CmifInMagic, 4);
    std::memcpy(buf.data() + 8, &command, 4);
    if (has_payload)
        std::memcpy(buf.data() + 16, &payload, 8);
    return buf;
}

void testPutTakeCycle() {
    g_closed_handles.clear();
    HandoffBrokerState state = {100, 0, 0, 0};

    // HEN (PID 100) puts handle 0x1111 for plugin PID 200.
    FakeProcessor put = {&FakeVtable};
    put.caller_pid = 100;
    put.in_handle = 0x1111;
    auto put_bytes = makeRequest(HandoffCommandPut, 200, true);
    HandoffCmifSpan put_span = {put_bytes.data(), put_bytes.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&put),
               &put_span, fakeCloseHandle) == 0);
    assert(put.committed && put.reply_started && replyResult(put) == 0);
    assert(put.last_meta.in_raw_size == 0x18 &&
           put.last_meta.out_raw_size == 0x10 &&
           put.last_meta.in_send_pid == 1 &&
           put.last_meta.in_num_handles == 1 &&
           put.last_meta.in_handle_attrs[0] == 1);
    assert(state.target_pid == 200 && state.handle == 0x1111);
    assert(g_closed_handles.empty());

    // Wrong process (PID 201) cannot claim it.
    FakeProcessor wrong = {&FakeVtable};
    wrong.caller_pid = 201;
    auto take_bytes = makeRequest(HandoffCommandTake, 0, false);
    HandoffCmifSpan take_span = {take_bytes.data(), take_bytes.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&wrong),
               &take_span, fakeCloseHandle) == 0);
    assert(wrong.committed && wrong.error_reply_started &&
           replyResult(wrong) == ResultNotFound && wrong.out_handle == 0);
    assert(state.target_pid == 200 && state.handle == 0x1111);

    // Target plugin (PID 200) claims it via out MOVE handle.
    FakeProcessor take = {&FakeVtable};
    take.caller_pid = 200;
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&take),
               &take_span, fakeCloseHandle) == 0);
    assert(take.committed && take.reply_started && replyResult(take) == 0);
    assert(take.out_handle == 0x1111);
    assert(take.last_meta.in_raw_size == 0x10 &&
           take.last_meta.out_raw_size == 0x10 &&
           take.last_meta.in_send_pid == 1 &&
           take.last_meta.out_num_handles == 1 &&
           take.last_meta.out_handle_attrs[0] == 2);
    assert(state.target_pid == 0 && state.handle == 0);
    assert(g_closed_handles.empty());

    // Second take by same PID fails with NotFound.
    FakeProcessor again = {&FakeVtable};
    again.caller_pid = 200;
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&again),
               &take_span, fakeCloseHandle) == 0);
    assert(again.committed && again.error_reply_started &&
           replyResult(again) == ResultNotFound && again.out_handle == 0);
}

void testAuthorizationAndCleanup() {
    g_closed_handles.clear();
    HandoffBrokerState state = {100, 0, 0, 0};

    // Unauthorized caller trying Put must have its copied handle closed.
    FakeProcessor spoof = {&FakeVtable};
    spoof.caller_pid = 999;
    spoof.in_handle = 0x2222;
    auto put_bytes = makeRequest(HandoffCommandPut, 200, true);
    HandoffCmifSpan put_span = {put_bytes.data(), put_bytes.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&spoof),
               &put_span, fakeCloseHandle) == 0);
    assert(spoof.committed && spoof.error_reply_started &&
           replyResult(spoof) == ResultBadInput);
    assert(state.handle == 0 && state.target_pid == 0);
    assert(g_closed_handles.size() == 1 && g_closed_handles[0] == 0x2222);

    // Put, then overwrite with a second Put: displaced handle is closed.
    FakeProcessor put1 = {&FakeVtable};
    put1.caller_pid = 100;
    put1.in_handle = 0x3333;
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&put1),
               &put_span, fakeCloseHandle) == 0);
    assert(state.handle == 0x3333 && state.target_pid == 200);

    FakeProcessor put2 = {&FakeVtable};
    put2.caller_pid = 100;
    put2.in_handle = 0x4444;
    auto put2_bytes = makeRequest(HandoffCommandPut, 300, true);
    HandoffCmifSpan put2_span = {put2_bytes.data(), put2_bytes.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&put2),
               &put2_span, fakeCloseHandle) == 0);
    assert(put2.committed && replyResult(put2) == 0);
    assert(state.handle == 0x4444 && state.target_pid == 300);
    assert(g_closed_handles.size() == 2 && g_closed_handles[1] == 0x3333);

    // Unauthorized Cancel is rejected and leaves handle untouched.
    FakeProcessor bad_cancel = {&FakeVtable};
    bad_cancel.caller_pid = 300;
    auto cancel_bytes = makeRequest(HandoffCommandCancel, 0, false);
    HandoffCmifSpan cancel_span = {cancel_bytes.data(), cancel_bytes.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&bad_cancel),
               &cancel_span, fakeCloseHandle) == 0);
    assert(bad_cancel.committed && bad_cancel.error_reply_started &&
           replyResult(bad_cancel) == ResultBadInput);
    assert(state.handle == 0x4444 && state.target_pid == 300);

    // HEN Cancel closes handle and clears slot; repeated Cancel is idempotent.
    FakeProcessor cancel1 = {&FakeVtable};
    cancel1.caller_pid = 100;
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&cancel1),
               &cancel_span, fakeCloseHandle) == 0);
    assert(cancel1.committed && cancel1.reply_started &&
           replyResult(cancel1) == 0);
    assert(state.handle == 0 && state.target_pid == 0);
    assert(g_closed_handles.size() == 3 && g_closed_handles[2] == 0x4444);

    FakeProcessor cancel2 = {&FakeVtable};
    cancel2.caller_pid = 100;
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&cancel2),
               &cancel_span, fakeCloseHandle) == 0);
    assert(cancel2.committed && replyResult(cancel2) == 0);
    assert(g_closed_handles.size() == 3);
}

void testFrameworkErrors() {
    g_closed_handles.clear();
    HandoffBrokerState state = {100, 200, 0x5555, 0};

    // Short span, bad magic, unknown command.
    std::uint8_t tiny[8] = {};
    HandoffCmifSpan tiny_span = {tiny, sizeof(tiny)};
    FakeProcessor proc = {&FakeVtable};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&proc),
               &tiny_span, fakeCloseHandle) == ResultInvalidSize);

    auto bad_magic = makeRequest(HandoffCommandTake, 0, false);
    bad_magic[0] = 0;
    HandoffCmifSpan bad_magic_span = {bad_magic.data(), bad_magic.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&proc),
               &bad_magic_span, fakeCloseHandle) == ResultInvalidMagic);

    auto unknown = makeRequest(0x4b480099u, 0, false);
    HandoffCmifSpan unknown_span = {unknown.data(), unknown.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&proc),
               &unknown_span, fakeCloseHandle) == ResultUnknownCommand);

    // PrepareForProcess failure returns framework Result without committing.
    FakeProcessor bad_prep = {&FakeVtable};
    bad_prep.prep_rc = ResultInvalidMessage;
    auto take_bytes = makeRequest(HandoffCommandTake, 0, false);
    HandoffCmifSpan take_span = {take_bytes.data(), take_bytes.size()};
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&bad_prep),
               &take_span, fakeCloseHandle) == ResultInvalidMessage);
    assert(!bad_prep.committed && state.handle == 0x5555);

    // Short reply buffer during Take closes the taken handle to avoid leaks.
    FakeProcessor short_take = {&FakeVtable};
    short_take.caller_pid = 200;
    short_take.short_reply = true;
    assert(processHandoffMessage(
               &state, reinterpret_cast<ServerMessageProcessor*>(&short_take),
               &take_span, fakeCloseHandle) == ResultInvalidSize);
    assert(!short_take.committed && state.handle == 0);
    assert(g_closed_handles.size() == 1 && g_closed_handles[0] == 0x5555);
}

} // namespace

int main() {
    testPutTakeCycle();
    testAuthorizationAndCleanup();
    testFrameworkErrors();
    return 0;
}
