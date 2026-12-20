// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) rescue.hpp
#include "rescue.hpp"

#include <atomic>

#include "log.hpp"
#include "rescue_hold.hpp"
#include "sm_proxy.hpp"

namespace {

constexpr char OrderPath[] = "/kaihen/end-application";
constexpr u64 Buttons = HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_Down;
constexpr u64 HoldMs = 5000;
constexpr u64 PollNs = 200000000;
/// The file is looked for once in this many polls.
constexpr u32 FilePolls = 10;
constexpr u32 TerminateProcess = 1;  // (pm:shell)
constexpr u32 OpenSdCardFileSystem = 18;  // (fsp-srv)
constexpr size_t ThreadStackSize = 0x4000;
/// As the launch watchdog: above HEN's main thread, which may be busy or stuck.
constexpr int ThreadPriority = 0x2B;

constexpr HidNpadIdType InputIds[] = {
    HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4, HidNpadIdType_No5,
    HidNpadIdType_No6, HidNpadIdType_No7, HidNpadIdType_No8, HidNpadIdType_Handheld,
};

Handle g_fs_root = INVALID_HANDLE;
SmProxy* g_sm = nullptr;
bool g_buttons = false, g_file = false, g_started = false;
std::atomic<bool> g_input{false};
Thread g_thread = {};
alignas(0x1000) u8 g_stack[ThreadStackSize] = {};

/// Only reads the controllers' shared memory: no request to HID, which could wait.
bool held(const RescueHold& hold) {
    for (HidNpadIdType id : InputIds) {
        HidNpadSystemExtState state = {};
        if (hidGetNpadStatesSystemExt(id, &state, 1) == 1 && (state.attributes & HidNpadAttribute_IsConnected) &&
            hold.matches(state.buttons)) {
            return true;
        }
    }
    return false;
}

/// Deletes the order. True when there was one: an order that cannot be deleted is not followed, or it would end every
/// application from then on.
bool takeOrder(FsFileSystem* sd) {
    if (!serviceIsActive(&sd->s)) {
        Service root = {};
        serviceCreate(&root, g_fs_root);
        root.own_handle = false;
        if (R_FAILED(serviceDispatch(&root, OpenSdCardFileSystem, .out_num_objects = 1, .out_objects = &sd->s))) return false;
    }
    return R_SUCCEEDED(fsFsDeleteFile(sd, OrderPath));
}

/// PM's shell is asked for only now, and given back: the plugin launcher keeps a session of its own.
void endApplication(const char* asked) {
    u64 process = 0, program = 0;
    Result rc = serviceIsActive(pmdmntGetServiceSession()) ? pmdmntGetApplicationProcessId(&process)
                                                           : MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (R_SUCCEEDED(rc) && !process) rc = MAKERESULT(Module_Libnx, LibnxError_NotFound);
    if (R_FAILED(rc)) {
        hen::logWrite("rescue: asked by %s, no application to end (0x%08x)", asked, static_cast<unsigned>(rc));
        return;
    }
    pmdmntGetProgramId(&program, process);
    Handle handle = INVALID_HANDLE;
    rc = g_sm->openService("pm:shell", &handle);
    if (R_SUCCEEDED(rc)) {
        Service shell = {};
        serviceCreate(&shell, handle);
        rc = serviceDispatchIn(&shell, TerminateProcess, process);
        serviceClose(&shell);
    }
    hen::logWrite("rescue: asked by %s, application %016lx (process %lu) ended: 0x%08x", asked, program, process,
                  static_cast<unsigned>(rc));
}

void rescueMain(void*) {
    RescueHold hold(Buttons, HoldMs);
    FsFileSystem sd = {};
    for (u32 poll = 0;; poll++) {
        svcSleepThread(PollNs);
        if (g_buttons && g_input.load(std::memory_order_acquire) &&
            hold.look(held(hold), armTicksToNs(armGetSystemTick()) / 1000000)) {
            endApplication("the buttons");
        }
        if (g_file && poll % FilePolls == 0 && takeOrder(&sd)) endApplication("the file");
    }
}

} // namespace

namespace Rescue {

void configure(Handle fs_root, SmProxy* sm, bool buttons, bool file) {
    if (g_started || !sm || (!buttons && !file)) return;
    g_fs_root = fs_root;
    g_sm = sm;
    g_buttons = buttons;
    g_file = file && fs_root != INVALID_HANDLE;
    Result rc = threadCreate(&g_thread, rescueMain, nullptr, g_stack, sizeof(g_stack), ThreadPriority, -2);
    if (R_SUCCEEDED(rc)) {
        rc = threadStart(&g_thread);
        if (R_FAILED(rc)) threadClose(&g_thread);
    }
    g_started = R_SUCCEEDED(rc);
    hen::logWrite("rescue: buttons %s, file %s (thread 0x%08x)", g_buttons ? "on" : "off", g_file ? "on" : "off",
                  static_cast<unsigned>(rc));
}

void inputReady() { g_input.store(true, std::memory_order_release); }

} // namespace Rescue
