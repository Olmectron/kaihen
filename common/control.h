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
#include "game_arm.h"
#include "hen_reload.h"
#include "../libkaihen/include/kaihen.h"

// kaiHEN's CMIF interface
enum HenControlCommand {
    HenControlCommand_GetStatus = HenHomebrewCommand_GetStatus,
    HenControlCommand_CreateHomebrewSession = 2,
    HenControlCommand_AdoptFilesystemRoot = 3,
    HenControlCommand_ConfigureGame = 4,
    HenControlCommand_AdoptGameHandles0 = 5,
    HenControlCommand_AdoptGameHandles1 = 6,
    HenControlCommand_StartGameArm = 7,
    HenControlCommand_GetGameStatus = 8,
    HenControlCommand_GetLayeredFsStatus = 9,
    HenControlCommand_AdoptLoaderRoot = 10,
    HenControlCommand_AdoptServiceManager = 11,
    HenControlCommand_AdoptPlugin = 12,
    HenControlCommand_ReleaseControlPort = 13,
    HenControlCommand_CreateServiceManagerSession = 14,
    HenControlCommand_CloneFilesystemRoot = 15,
    HenControlCommand_BeginReload = 16,
    HenControlCommand_FinishReload = 17,
    HenControlCommand_AdoptReloadClient = 18,
    HenControlCommand_GetApplicationLaunchStatus = 25,
    HenControlCommand_TakeBootPlugins = 26,
};



/// Create a fresh client session for an RO-initialized process. The caller
/// keeps its process handle and owns the returned client session.
NX_INLINE Result henCreateHomebrewSession(Service* s, Handle process, Handle* out) {
    return serviceDispatch(s, HenControlCommand_CreateHomebrewSession,
        .in_num_handles = 1,
        .in_handles = {process},
        .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
        .out_handles = out,
    );
}

/// Give HEN a COPY of the initialized FS proxy root. The caller keeps its handle.
NX_INLINE Result henAdoptFilesystemRoot(Service* s, Handle root) {
    return serviceDispatch(s, HenControlCommand_AdoptFilesystemRoot,
        .in_num_handles = 1,
        .in_handles = {root},
    );
}

/// Supply the current Loader layout and game identity. The following two
/// calls copy the handles that are local to the bootstrap process.
NX_INLINE Result henConfigureGame(Service* s, const HenGameConfig* config) {
    return serviceDispatchIn(s, HenControlCommand_ConfigureGame, *config);
}

/// COPY the retained memory channel followed by the seven Loader workers.
NX_INLINE Result henAdoptGameHandles0(Service* s, Handle storage, const Handle workers[7]) {
    return serviceDispatch(s, HenControlCommand_AdoptGameHandles0,
        .in_num_handles = 8,
        .in_handles = {storage, workers[0], workers[1], workers[2], workers[3],
                       workers[4], workers[5], workers[6]},
    );
}

/// COPY the local server endpoint, event read/write and PM monitor handles,
/// followed by the RO process-reader session, real FS process handle, and
/// owned FS notifier session. Retaining the notifier keeps the FS-local
/// parking event alive after the bootstrap application closes.
/// FS-process receive/wait/park values travel in HenGameConfig instead.
NX_INLINE Result henAdoptGameHandles1(Service* s, const Handle handles[7]) {
    return serviceDispatch(s, HenControlCommand_AdoptGameHandles1,
        .in_num_handles = 7,
        .in_handles = {handles[0], handles[1], handles[2], handles[3],
                       handles[4], handles[5], handles[6]},
    );
}

/// Give HEN a COPY of the initialized fsp-ldr root for first-launch policy capture.
NX_INLINE Result henAdoptLoaderRoot(Service* s, Handle root) {
    return serviceDispatch(s, HenControlCommand_AdoptLoaderRoot,
        .in_num_handles = 1,
        .in_handles = {root},
    );
}

/// Give HEN a COPY of the initialized FS SM session. It remains a borrowed
/// protocol connection; only kernel handles are closed by HEN and its clients.
NX_INLINE Result henAdoptServiceManager(Service* s, Handle sm) {
    return serviceDispatch(s, HenControlCommand_AdoptServiceManager,
        .in_num_handles = 1,
        .in_handles = {sm},
    );
}

/// A plugin that publishes a service.
typedef struct {
    HenPluginName name; ///< The plugin's folder name (its .nso name without the extension).
    u64 process_id;     ///< HEN stops listing the plugin once this process has exited.
} HenPluginRecord;

/// Give HEN a COPY of an opt-in plugin's control session, with its name and process.
NX_INLINE Result henAdoptPlugin(Service* s, const HenPluginRecord* plugin, Handle control_session) {
    return serviceDispatchIn(s, HenControlCommand_AdoptPlugin, *plugin,
        .in_num_handles = 1,
        .in_handles = {control_session});
}

/// Leave the plugins that start at boot to HEN, which starts them once startup
/// is over (game arming running, LayeredFS settled), as it does after a reload.
/// A HEN that does not know the command answers KAIHEN_RESULT_UNKNOWN_COMMAND:
/// the bootstrap then starts them itself, as before.
NX_INLINE Result henTakeBootPlugins(Service* s) {
    return serviceDispatch(s, HenControlCommand_TakeBootPlugins);
}

/// Unregister mig:usr and close HEN's port. The sessions already open stay.
/// The bootstrap calls it once it is connected, so that each plugin can
/// register mig:usr for its own handoff.
NX_INLINE Result henReleaseControlPort(Service* s) {
    return serviceDispatch(s, HenControlCommand_ReleaseControlPort);
}

/// Get a new session on HEN's SM proxy, for a plugin. The caller owns it.
NX_INLINE Result henCreateServiceManagerSession(Service* s, Handle* out) {
    return serviceDispatch(s, HenControlCommand_CreateServiceManagerSession,
        .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
        .out_handles = out,
    );
}

/// Get a new clone of HEN's FS root, for a plugin. The caller owns it.
NX_INLINE Result henCloneFilesystemRoot(Service* s, Handle* out) {
    return serviceDispatch(s, HenControlCommand_CloneFilesystemRoot,
        .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
        .out_handles = out,
    );
}

/// Start game arming. HEN closes its COPY of the bootstrap process handle.
NX_INLINE Result henStartGameArm(Service* s, Handle bootstrap_process) {
    return serviceDispatch(s, HenControlCommand_StartGameArm,
        .in_num_handles = 1,
        .in_handles = {bootstrap_process},
    );
}

/// Tell a new HEN that it replaces a running one. It is the first message: a
/// HEN that does not know it answers KAIHEN_RESULT_UNKNOWN_COMMAND.
NX_INLINE Result henBeginReload(Service* s, const HenReloadBegin* begin) {
    return serviceDispatchIn(s, HenControlCommand_BeginReload, *begin);
}

/// COPY the server end of the session of the application that stays open
/// during the reload, and its process handle.
NX_INLINE Result henAdoptReloadClient(Service* s, Handle server, Handle process) {
    return serviceDispatch(s, HenControlCommand_AdoptReloadClient,
        .in_num_handles = 2,
        .in_handles = {server, process});
}

/// Tell the new HEN that the old one is about to exit.
NX_INLINE Result henFinishReload(Service* s, const HenReloadFinish* finish) {
    return serviceDispatchIn(s, HenControlCommand_FinishReload, *finish);
}

NX_INLINE Result henGetGameStatus(Service* s, HenGameStatus* out) {
    return serviceDispatchOut(s, HenControlCommand_GetGameStatus, *out);
}

NX_INLINE Result henGetLayeredFsControlStatus(Service* s,
                                               HenLayeredFsStatus* out) {
    return serviceDispatchOut(s, HenControlCommand_GetLayeredFsStatus, *out);
}

NX_INLINE Result henGetApplicationLaunchControlStatus(Service* s,
                                                       HenApplicationLaunchStatus* out) {
    return serviceDispatchOut(s, HenControlCommand_GetApplicationLaunchStatus, *out);
}

