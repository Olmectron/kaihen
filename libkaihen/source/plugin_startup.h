// SPDX-License-Identifier: ISC
// The bootstrap's side of the plugin handoff (plugin_runtime.cpp has
// the plugin's side).
#pragma once

#include <switch.h>

enum PluginStartupCommand : u32 {
    PluginStartupCommand_AdoptHandles = 1,
};

/// Private commands on FS's IFileSystemProxy installed by LayeredFS for
/// multi-core plugins (0400000000000012), which cannot register mig:usr in SM
/// space 1 but have native fsp-srv client permission.
enum PluginHandoffCommand : u32 {
    PluginHandoffCommand_Put = 0x4b480001u,
    PluginHandoffCommand_Take = 0x4b480002u,
    PluginHandoffCommand_Cancel = 0x4b480003u,
};

/// Arms FS's one-slot handoff broker for `target_process_id` with a COPY of
/// `server_session`. Only HEN's PID is accepted by the broker.
NX_INLINE Result pluginPutHandoff(Handle fs_root, u64 target_process_id,
                                  Handle server_session) {
    Service root = {};
    serviceCreate(&root, fs_root);
    root.own_handle = false;
    return serviceDispatchIn(&root, PluginHandoffCommand_Put, target_process_id,
        .in_send_pid = true,
        .in_num_handles = 1,
        .in_handles = {server_session},
    );
}

/// Claims the server session armed for the calling process (out MOVE handle).
NX_INLINE Result pluginTakeHandoff(Service* fs_proxy, Handle* out_server_session) {
    *out_server_session = INVALID_HANDLE;
    return serviceDispatch(fs_proxy, PluginHandoffCommand_Take,
        .in_send_pid = true,
        .out_handle_attrs = {SfOutHandleAttr_HipcMove},
        .out_handles = out_server_session,
    );
}

/// Clears any unclaimed server session in FS's handoff broker and closes FS's
/// handle to it. Only HEN's PID is accepted by the broker.
NX_INLINE Result pluginCancelHandoff(Handle fs_root) {
    Service root = {};
    serviceCreate(&root, fs_root);
    root.own_handle = false;
    return serviceDispatch(&root, PluginHandoffCommand_Cancel,
        .in_send_pid = true,
    );
}

/// The version of the plugin runtime's AdoptHandles reply. A later version
/// may add data or handles after the current ones, but keeps these.
/// Versions 0 and 1 did not exist as such: the first runtime replied with a
/// "publishes a service" flag in this word, and sent the third handle only
/// when the flag was 1.
constexpr u32 PluginRuntimeVersion = 2;

/// Sends the plugin copies of the SM session and the FS root. The reply has
/// the release event (writable), the ready event (readable) and the client
/// end of the plugin's control session, which is INVALID_HANDLE when the
/// plugin does not publish a service. The caller owns the returned handles.
NX_INLINE Result pluginAdoptHandles(Service* plugin, Handle sm, Handle fs_root,
                                    Handle* release_event, Handle* ready_event,
                                    Handle* control_session) {
    Handle handles[3] = {INVALID_HANDLE, INVALID_HANDLE, INVALID_HANDLE};
    u32 runtime_version = 0;
    Result rc = serviceDispatchOut(plugin, PluginStartupCommand_AdoptHandles, runtime_version,
        .in_num_handles = 2,
        .in_handles = {sm, fs_root},
        .out_handle_attrs = {SfOutHandleAttr_HipcCopy, SfOutHandleAttr_HipcCopy, SfOutHandleAttr_HipcCopy},
        .out_handles = handles,
    );
    if (R_FAILED(rc))
        return rc;

    // The first runtime's reply has two handles when the flag is 0, so the
    // third value read is not a handle.
    if (runtime_version == 0)
        handles[2] = INVALID_HANDLE;

    *release_event = handles[0];
    *ready_event = handles[1];
    *control_session = handles[2];
    return 0;
}
