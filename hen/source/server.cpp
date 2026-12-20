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

#include <cstdio>
#include <cstring>
#include <new>
#include <switch/arm/counter.h>
#include "server.hpp"
#include "log.hpp"
#include "diag.hpp"
#include "rescue.hpp"
#include "plugin_image.hpp"
#include "../../common/plugin_folder.hpp"
#include "../../common/sd_writer.hpp"

namespace {

/// The service space that HEN registers mig:usr in.
constexpr u32 MigrationServiceSpace = 1;
/// How long the loop sleeps when no request is waiting.
constexpr u64 IdleSleepNs = 1000000;
/// How long a plugin action waits for a game launch or the installation of
/// LayeredFS to finish.
constexpr u64 ActionWaitNs = 10000000000;
/// How many process IDs after HEN's own can belong to the plugins that the
/// bootstrap started.
constexpr u64 StartupProcessRange = 128;
constexpr size_t PluginStatusCapacity = 4096;
/// How often reading plugin-status.txt and /kaihen/plugins is tried.
constexpr u32 ReadAttempts = 5;
constexpr u64 ReadRetryNs = 100000000;
/// FS's result for a path that does not exist.
constexpr Result PathNotFound = MAKERESULT(2, 1);
/// How often a waiting reload looks whether an application still runs, and a
/// new HEN whether the old one does.
constexpr u64 ReloadPollNs = 100000000;
/// How often HEN asks PM which application runs, to tell the plugins of a change.
constexpr u64 ApplicationPollNs = 500000000;
/// How long the new HEN lets the old one take to exit, and then how long it
/// waits for LayeredFS before it starts the plugins.
constexpr u64 TakeoverNs = 10000000000;
/// How often a plugin's start is tried again while a game is being launched.
constexpr u32 ReloadPluginAttempts = 30;
/// What the last reload did, for the user.
constexpr char ReloadFilePath[] = "/kaihen/hen-reload.txt";
/// What happened to each plugin at boot, for the user (as the bootstrap writes it).
constexpr char PluginStatusPath[] = "/kaihen/plugin-status.txt";

/// Hidden names are rejected: they are never plugin folders.
bool validPluginName(const HenPluginName& name) {
    return name.name[0] && std::memchr(name.name, '\0', sizeof(name.name)) &&
        !std::strpbrk(name.name, "/\\:") && !ounce::isHiddenPluginEntry(name.name);
}

bool isRequest(u32 type) {
    return type == CmifCommandType_Request || type == CmifCommandType_RequestWithContext;
}

bool hasBuffers(const HipcMetadata& meta) {
    return meta.num_send_statics || meta.num_recv_statics || meta.num_send_buffers ||
        meta.num_recv_buffers || meta.num_exch_buffers;
}

} // namespace

HenServer::HenServer()
    : layeredfs_(game_, sm_proxy_), launcher_(game_, sm_proxy_),
      reloader_(game_, sm_proxy_, layeredfs_, launcher_),
      ro_reloader_(game_, sm_proxy_, launcher_) {}

HenServer::~HenServer() {
    // The installation's SD filesystem and RO session came through the FS
    // root and SM session: release them first.
    layeredfs_.closeInstallation();
    ounce::closeHandle(&fs_root_);
    ounce::closeHandle(&sm_session_);
    if (settings_ready_) {
        setsysExit();
    }
    for (Handle& session : sessions_) {
        ounce::closeHandle(&session);
    }
    for (Handle& session : homebrew_sessions_) {
        ounce::closeHandle(&session);
    }
    for (Handle& process : homebrew_processes_) {
        ounce::closeHandle(&process);
    }
    ounce::closeHandle(&port_);
    ounce::closeHandle(&reload_client_session_);
    ounce::closeHandle(&reload_client_handle_);
    delete[] reload_plugins_;
    delete[] boot_status_;
    for (PluginRecord& plugin : plugins_) {
        ounce::closeHandle(&plugin.control_session);
    }
}

Result HenServer::initialize() {
    status_.protocol_version = HEN_PROTOCOL_VERSION;
    Result rc = svcGetProcessId(&status_.process_id, CUR_PROCESS_HANDLE);
    if (R_SUCCEEDED(rc)) {
        rc = setsysInitialize();
        settings_ready_ = R_SUCCEEDED(rc);
    }
    if (R_SUCCEEDED(rc)) {
        rc = smRegisterServiceInSpace(&port_, MigrationServiceSpace, smEncodeName("mig:usr"),
                                      false, MaxSessions);
    }
    status_.initialization_result = rc;
    return rc;
}

//-----------------------------------------------------------------------------
// The loop
//-----------------------------------------------------------------------------

Result HenServer::run() {
    for (;;) {
        WaitList waits;
        collectWaits(waits);

        std::memset(armGetTls(), 0, ounce::MessageSize);
        s32 index = -1;
        const Result rc = svcReplyAndReceive(&index, waits.handles, waits.count,
                                             INVALID_HANDLE, 0);
        if (index < 0 || index >= waits.count) {
            if (rc == KERNELRESULT(TimedOut)) {
                stepBetweenRequests();
                if (exit_requested_) {
                    return 0;
                }
                continue;
            }
            if (R_FAILED(rc)) {
                return rc;
            }
            continue;
        }
        if (R_FAILED(rc) && !(index != waits.port_index && rc == KERNELRESULT(ConnectionClosed))) {
            return rc;
        }

        if (index == waits.port_index) {
            acceptSession();
            continue;
        }
        const SessionRef session = waits.sessions[index];
        if (rc == KERNELRESULT(ConnectionClosed)) {
            closeSession(session);
            continue;
        }
        const Result serve_result = serveSession(session);
        if (R_FAILED(serve_result)) {
            return serve_result;
        }
    }
}

void HenServer::collectWaits(WaitList& waits) const {
    waits.count = 0;
    waits.port_index = -1;
    if (port_ != INVALID_HANDLE) {
        waits.port_index = waits.count;
        waits.handles[waits.count++] = port_;
    }
    for (u32 index = 0; index < MaxSessions; index++) {
        if (sessions_[index] != INVALID_HANDLE) {
            waits.sessions[waits.count] = {SessionKind::Control, index};
            waits.handles[waits.count++] = sessions_[index];
        }
    }
    // The old HEN still serves programs. An application's first request on its
    // session with this one waits until that one has exited.
    for (u32 index = 0; index < MaxSessions && !old_hen_process_; index++) {
        if (homebrew_sessions_[index] != INVALID_HANDLE) {
            waits.sessions[waits.count] = {SessionKind::Homebrew, index};
            waits.handles[waits.count++] = homebrew_sessions_[index];
        }
    }
}

/// Advances plugin actions, LayeredFS and game arming between incoming
/// requests. An action that starts a plugin has the Loader gate and FS's
/// memory to itself.
void HenServer::stepBetweenRequests() {
    stepReload();
    if (ro_reloader_.busy() || roLost()) {
        stepRoReload();
        svcSleepThread(IdleSleepNs);
        return;
    }
    if (old_hen_process_ || reloader_.busy() || exit_requested_) {
        stepTakeover();
        svcSleepThread(IdleSleepNs);
        return;
    }
    if (!startup_plugins_found_ && game_.started() && !game_.holdsLoader() &&
        armGetSystemTick() >= startup_next_attempt_) {
        findStartupPlugins();
    }
    if (boot_plugins_taken_ && !boot_plugins_listed_ && startup_plugins_found_) {
        findBootPlugins();
    }
    stepPluginAction();
    stepReloadPlugins();
    // PM can wait for Loader while an action or game arming holds the gate, so
    // PM is not asked then.
    if (!launcher_.busy() && !reloader_.busy() && !game_.holdsLoader()) {
        publishApplication();
    }
    if (!launcher_.ownsGate() && layeredfs_.step()) {
        game_.step();
        if (game_.inputReady()) Rescue::inputReady();
    }
    svcSleepThread(IdleSleepNs);
}

void HenServer::acceptSession() {
    Handle session = INVALID_HANDLE;
    if (R_FAILED(svcAcceptSession(&session, port_))) {
        return;
    }
    for (Handle& available : sessions_) {
        if (available == INVALID_HANDLE) {
            available = session;
            return;
        }
    }
    svcCloseHandle(session);
}

/// Answers the request that the session sent.
Result HenServer::serveSession(SessionRef session) {
    const ReceivedRequest request = receiveRequest();
    if (request.type == CmifCommandType_Close) {
        closeSession(session);
        return 0;
    }

    CommandReply reply = serveRequest(request, session);
    if (!reply.keeps_request_handles) {
        for (u32 index = 0; index < request.num_copy_handles; index++) {
            svcCloseHandle(request.copy_handles[index]);
        }
    }

    void* message = armGetTls();
    const u32 num_copy_handles = reply.copy_handle != INVALID_HANDLE ? 1 : 0;
    ounce::writeReply(message, reply.result, reply.data, reply.data_size,
                      &reply.copy_handle, num_copy_handles);
    const Result rc = ounce::sendReply(sessionHandle(session));
    if (reply.close_copy_after_send) {
        ounce::closeHandle(&reply.copy_handle);
    }
    if (rc == KERNELRESULT(ConnectionClosed)) {
        closeSession(session);
        return 0;
    }
    return rc;
}

Handle& HenServer::sessionHandle(SessionRef session) {
    return session.kind == SessionKind::Homebrew ? homebrew_sessions_[session.index]
                                                 : sessions_[session.index];
}

void HenServer::closeSession(SessionRef session) {
    ounce::closeHandle(&sessionHandle(session));
    if (session.kind != SessionKind::Homebrew) {
        return;
    }
    removeGameModules(session.index);
    if (session.index == reload_client_index_) {
        // The application that asked for a reload was closed. The reloader's
        // thread may still copy its handle to the new HEN.
        reload_client_handle_ = homebrew_processes_[session.index];
        homebrew_processes_[session.index] = INVALID_HANDLE;
        reload_client_index_ = MaxSessions;
        withdrawReload();
        return;
    }
    ounce::closeHandle(&homebrew_processes_[session.index]);
}

//-----------------------------------------------------------------------------
// Requests
//-----------------------------------------------------------------------------

/// Copies the request out of the message buffer. A request that is not
/// accepted still has its handles, so that they can be closed.
HenServer::ReceivedRequest HenServer::receiveRequest() const {
    void* message = armGetTls();
    const ounce::CmifRequest parsed = ounce::parseRequest(message);
    const HipcMetadata& meta = parsed.hipc.meta;

    ReceivedRequest request = {};
    request.type = meta.type;
    request.num_copy_handles = meta.num_copy_handles < MaxCopyHandles ? meta.num_copy_handles
                                                                      : MaxCopyHandles;
    for (u32 index = 0; index < request.num_copy_handles; index++) {
        request.copy_handles[index] = parsed.hipc.data.copy_handles[index];
    }
    // HEN takes no moved handles; close them now.
    for (u32 index = 0; index < meta.num_move_handles; index++) {
        svcCloseHandle(parsed.hipc.data.move_handles[index]);
    }

    request.accepted = parsed.valid && !hasBuffers(meta) && !meta.num_move_handles;
    if (request.accepted) {
        request.command_id = parsed.command_id;
        request.data_size = parsed.data_size < sizeof(request.data) ? parsed.data_size
                                                                    : sizeof(request.data);
        std::memcpy(request.data, parsed.data, request.data_size);
    }
    return request;
}

/// Answers a request. The status commands answer on both kinds of session;
/// the others on one kind only. Anything else is BadInput.
HenServer::CommandReply HenServer::serveRequest(const ReceivedRequest& request,
                                                SessionRef session) {
    CommandReply reply;
    if (!request.accepted) {
        return reply;
    }
    if (request.type == CmifCommandType_Control &&
        request.command_id == ounce::CmifControl_QueryPointerBufferSize) {
        // HEN has no pointer buffer.
        const u16 pointer_buffer_size = 0;
        reply.result = 0;
        reply.setData(pointer_buffer_size);
        return reply;
    }
    if (!isRequest(request.type)) {
        return reply;
    }

    switch (request.command_id) {
    case HenControlCommand_GetStatus:
        if (!request.num_copy_handles) {
            reply.result = 0;
            reply.setData(status_);
        }
        hen::logWrite("control status request");
        return reply;
    case HenControlCommand_GetGameStatus:
        if (!request.num_copy_handles) {
            reply.result = 0;
            reply.setData(game_.status());
        }
        hen::logWrite("control game-status request");
        return reply;
    case HenControlCommand_GetApplicationLaunchStatus:
        if (!request.num_copy_handles) {
            reply.result = 0;
            reply.setData(launchStatus());
        }
        return reply;
    default:
        break;
    }

    if (session.kind == SessionKind::Control) {
        serveControlCommand(request, reply);
    } else {
        serveHomebrewCommand(request, session.index, reply);
    }
    return reply;
}

/// The commands of the bootstrap's control session.
void HenServer::serveControlCommand(const ReceivedRequest& request, CommandReply& reply) {
    const u32 copies = request.num_copy_handles;
    const Handle* handles = request.copy_handles;

    hen::logWrite("control cmd=%u copies=%u data=%u",
                  static_cast<unsigned>(request.command_id),
                  static_cast<unsigned>(copies),
                  static_cast<unsigned>(request.data_size));
    switch (request.command_id) {
    case HenControlCommand_ConfigureGame:
        if (!copies && request.data_size >= sizeof(HenGameConfig)) {
            HenGameConfig configuration;
            std::memcpy(&configuration, request.data, sizeof(configuration));
            reply.result = game_.configure(configuration);
        }
        break;
    case HenControlCommand_AdoptGameHandles0:
        if (copies == 8) {
            reply.result = game_.adoptHandles0(handles);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_AdoptGameHandles1:
        if (copies == 7) {
            reply.result = game_.adoptHandles1(handles);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_AdoptLoaderRoot:
        if (copies == 1) {
            reply.result = game_.adoptLoaderRoot(handles[0]);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_StartGameArm:
        if (copies == 1 && fs_root_ != INVALID_HANDLE) {
            reply.result = startGameArm(handles[0]);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_CreateHomebrewSession:
        if (copies == 1) {
            reply.result = createHomebrewSession(handles[0], &reply.copy_handle);
            reply.close_copy_after_send = R_SUCCEEDED(reply.result);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_AdoptFilesystemRoot:
        if (copies == 1) {
            reply.result = adoptFilesystemRoot(handles[0]);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_AdoptServiceManager:
        if (copies == 1) {
            reply.result = adoptServiceManager(handles[0]);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_ReleaseControlPort:
        if (!copies) {
            reply.result = releaseControlPort();
        }
        break;
    case HenControlCommand_TakeBootPlugins:
        if (!copies) {
            reply.result = takeBootPlugins();
        }
        break;
    case HenControlCommand_CreateServiceManagerSession:
        // A plugin's SM session, on the proxy as a homebrew program's is.
        if (!copies) {
            reply.result = sm_proxy_.openSession(&reply.copy_handle);
            reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_CloneFilesystemRoot:
        // A plugin's FS root: a session of its own, not HEN's root.
        if (!copies && fs_root_ != INVALID_HANDLE) {
            reply.result = cmifCloneCurrentObject(fs_root_, &reply.copy_handle);
            reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_BeginReload:
        if (!copies && request.data_size >= sizeof(HenReloadBegin)) {
            HenReloadBegin begin;
            std::memcpy(&begin, request.data, sizeof(begin));
            reply.result = prepareTakeover(begin);
        }
        break;
    case HenControlCommand_AdoptReloadClient:
        if (copies == 2) {
            reply.result = adoptReloadClient(handles[0], handles[1]);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    case HenControlCommand_FinishReload:
        if (!copies && request.data_size >= sizeof(HenReloadFinish)) {
            HenReloadFinish finish;
            std::memcpy(&finish, request.data, sizeof(finish));
            reply.result = finishTakeover(finish);
        }
        break;
    case HenControlCommand_GetLayeredFsStatus:
        if (!copies) {
            reply.result = 0;
            reply.setData(layeredFsStatus());
        }
        break;
    case HenControlCommand_AdoptPlugin:
        if (copies == 1 && request.data_size >= sizeof(HenPluginRecord)) {
            HenPluginRecord plugin;
            std::memcpy(&plugin, request.data, sizeof(plugin));
            if (boot_plugins_taken_) {
                // The bootstrap starts the plugins after all (startup did not
                // finish): HEN leaves them to it. Once HEN has listed its own,
                // a second copy is refused.
                if (boot_plugins_listed_) {
                    reply.result = MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
                    break;
                }
                boot_plugins_taken_ = false;
                hen::logWrite("hen boot plugins: started by the bootstrap after all");
            }
            reply.result = adoptPlugin(plugin, handles[0]);
            reply.keeps_request_handles = R_SUCCEEDED(reply.result);
        }
        break;
    default:
        reply.result = KAIHEN_RESULT_UNKNOWN_COMMAND;
        break;
    }
    hen::logWrite("control cmd=%u result=0x%08x",
                  static_cast<unsigned>(request.command_id),
                  static_cast<unsigned>(reply.result));
}

/// The commands of a homebrew process's session.
void HenServer::serveHomebrewCommand(const ReceivedRequest& request, u32 index,
                                     CommandReply& reply) {
    if (request.num_copy_handles) {
        return;
    }

    switch (request.command_id) {
    case HenHomebrewCommand_GetFilesystemRoot:
        if (fs_root_ == INVALID_HANDLE) {
            reply.result = MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
            break;
        }
        reply.result = cmifCloneCurrentObject(fs_root_, &reply.copy_handle);
        reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        break;
    case HenHomebrewCommand_GetLayeredFsStatus:
        reply.result = 0;
        reply.setData(layeredFsStatus());
        break;
    case HenHomebrewCommand_GetSettingsSession:
        reply.result = cmifCloneCurrentObject(setsysGetServiceSession()->session,
                                              &reply.copy_handle);
        reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        break;
    case HenHomebrewCommand_GetProcessHandle:
        // The process that RO initialized this session for. HEN keeps it.
        reply.result = 0;
        reply.copy_handle = homebrew_processes_[index];
        break;
    case HenHomebrewCommand_GetCurrentGameProcessHandle:
        reply.result = getCurrentGameProcessHandle(&reply.copy_handle);
        break;
    case HenHomebrewCommand_GetFilesystemProcess:
        reply.result = getFilesystemProcess(&reply.copy_handle);
        break;
    case HenHomebrewCommand_AddGameModules: {
        HenGameModuleFolder folder;
        if (request.data_size < sizeof(folder)) {
            break;
        }
        std::memcpy(&folder, request.data, sizeof(folder));
        reply.result = addGameModules(folder, index);
        break;
    }
    case HenHomebrewCommand_GetServiceManager:
        // A session of the program's own on the SM proxy, never the master:
        // SM closes a session after a malformed request, and the master
        // serves every program.
        reply.result = sm_proxy_.openSession(&reply.copy_handle);
        reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        break;
    case HenHomebrewCommand_GetLoaderRoot:
        if (game_.loaderRoot() == INVALID_HANDLE) {
            reply.result = MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
            break;
        }
        reply.result = cmifCloneCurrentObject(game_.loaderRoot(), &reply.copy_handle);
        reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        break;
    case HenHomebrewCommand_GetPluginCount:
        removeExitedPlugins();
        reply.result = 0;
        reply.setData(plugin_count_);
        break;
    case HenHomebrewCommand_GetPluginName: {
        u32 plugin = 0;
        if (request.data_size < sizeof(plugin)) {
            break;
        }
        std::memcpy(&plugin, request.data, sizeof(plugin));
        if (plugin >= plugin_count_) {
            reply.result = MAKERESULT(Module_Libnx, LibnxError_NotFound);
            break;
        }
        reply.result = 0;
        reply.setData(plugins_[plugin].name);
        break;
    }
    case HenHomebrewCommand_OpenPlugin: {
        HenPluginName name;
        if (request.data_size < sizeof(name)) {
            break;
        }
        std::memcpy(&name, request.data, sizeof(name));
        removeExitedPlugins();
        reply.result = openPlugin(name, &reply.copy_handle);
        reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        break;
    }
    case HenHomebrewCommand_RunPluginAction: {
        HenPluginActionRequest action;
        if (request.data_size < sizeof(action)) {
            break;
        }
        std::memcpy(&action, request.data, sizeof(action));
        // After a reload HEN first starts the plugins itself.
        reply.result = reload_plugins_ || reloader_.busy() ? KAIHEN_RESULT_PLUGIN_BUSY
                                                           : requestPluginAction(action);
        break;
    }
    case HenHomebrewCommand_GetPluginActionStatus:
        reply.result = 0;
        reply.setData(pluginActionStatus());
        break;
    case HenHomebrewCommand_GetRunningPluginName: {
        u32 process = 0;
        if (request.data_size < sizeof(process)) {
            break;
        }
        std::memcpy(&process, request.data, sizeof(process));
        if (!process) {
            removeExitedPlugins();
        }
        if (process >= process_count_) {
            reply.result = MAKERESULT(Module_Libnx, LibnxError_NotFound);
            break;
        }
        reply.result = 0;
        reply.setData(processes_[process].name);
        break;
    }
    case HenHomebrewCommand_GetPluginProcess: {
        HenPluginName name;
        if (request.data_size < sizeof(name)) {
            break;
        }
        std::memcpy(&name, request.data, sizeof(name));
        if (!validPluginName(name)) {
            break;
        }
        const PluginProcess* process = findPluginProcess(name);
        HenPluginProcess state = {};
        // It stays in the list: a program may be reading that by index. PM may
        // not answer while a launch holds Loader.
        if (process && process->process_id && !launchesProcess() && !game_.holdsLoader() &&
            !game_.processExists(process->process_id)) {
            process = nullptr;
        }
        if (process) {
            state.process_id = process->process_id;
            state.state = !process->process_id ? HenPluginState_Unknown :
                process->closing ? HenPluginState_Closing : HenPluginState_Running;
        }
        reply.result = 0;
        reply.setData(state);
        break;
    }
    case HenHomebrewCommand_GetReloadStatus:
        reply.result = 0;
        reply.setData(reloadStatus());
        break;
    case HenHomebrewCommand_CancelReload:
        reply.result = withdrawReload() ? 0 : MAKERESULT(Module_Libnx, LibnxError_NotFound);
        break;
    case HenHomebrewCommand_ReloadHenFromApplication:
        reply.result = requestReloadFromApplication(index, &reply.copy_handle);
        reply.close_copy_after_send = R_SUCCEEDED(reply.result);
        break;
    default:
        reply.result = KAIHEN_RESULT_UNKNOWN_COMMAND;
        break;
    }
}

//-----------------------------------------------------------------------------
// Control commands
//-----------------------------------------------------------------------------

/// Starts game arming on a clone of HEN's FS root. The game arm closes the
/// bootstrap's process handle once it has started.
Result HenServer::startGameArm(Handle bootstrap_process) {
    Handle root = INVALID_HANDLE;
    Result rc = cmifCloneCurrentObject(fs_root_, &root);
    if (R_FAILED(rc)) {
        return rc;
    }
    hen::logWrite("hen game-arm start (bootstrap process handle 0x%x)",
        static_cast<unsigned>(bootstrap_process));
    rc = game_.start(root, bootstrap_process);
    if (R_FAILED(rc)) {
        svcCloseHandle(root);
    }
    return rc;
}

/// Creates a session for a process that RO initialized, and keeps the
/// process handle for GetProcessHandle.
Result HenServer::createHomebrewSession(Handle copied_process, Handle* out_client) {
    for (u32 index = 0; index < MaxSessions; index++) {
        if (homebrew_sessions_[index] != INVALID_HANDLE) {
            continue;
        }
        Handle server = INVALID_HANDLE;
        Handle client = INVALID_HANDLE;
        Result rc = svcCreateSession(&server, &client, 0, 0);
        if (R_SUCCEEDED(rc)) {
            homebrew_sessions_[index] = server;
            homebrew_processes_[index] = copied_process;
            *out_client = client;
        }
        return rc;
    }
    return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
}

Result HenServer::adoptFilesystemRoot(Handle copied_root) {
    if (fs_root_ != INVALID_HANDLE) {
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    }
    fs_root_ = copied_root;
    launcher_.setFilesystemRoot(fs_root_);

    // The configuration is read once, before game arming, LayeredFS and the
    // log sink start. A file that cannot be read leaves the defaults.
    KaihenConfigProblems problems;
    if (R_FAILED(loadKaihenConfig(fs_root_, &config_, &problems)))
        config_ = KaihenConfig{};
    hen::logConfigure(copied_root, config_.log_sd);
    hen::logWrite("hen fs-root 0x%x", static_cast<unsigned>(copied_root));
    // (nx2 fork, diagnostics) off unless kaihen.ini has [diag] heartbeat
    Diag::configure(copied_root, config_.diag_heartbeat, config_.diag_reads);
    // (nx2 fork) off unless kaihen.ini has [rescue]
    Rescue::configure(copied_root, &sm_proxy_, config_.rescue_buttons, config_.rescue_file);
    layeredfs_.setFilesystemRoot(fs_root_);
    layeredfs_.setConfig(config_);
    game_.setOverrideButton(config_.hbloader_override_button);
    return 0;
}

Result HenServer::adoptServiceManager(Handle copied_session) {
    if (sm_session_ != INVALID_HANDLE) {
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    }
    sm_session_ = copied_session;
    sm_proxy_.setMaster(sm_session_);
    layeredfs_.setServiceManager(sm_session_);
    launcher_.setServiceManager(sm_session_);
    return 0;
}

Result HenServer::releaseControlPort() {
    if (port_ == INVALID_HANDLE) {
        return 0;
    }
    const Result rc = smUnregisterServiceInSpace(MigrationServiceSpace, smEncodeName("mig:usr"));
    if (R_FAILED(rc)) {
        return rc;
    }
    ounce::closeHandle(&port_);
    return 0;
}

/// The bootstrap leaves the plugins that start at boot to HEN, which starts
/// them once startup is over (see findBootPlugins). Only before startup ends
/// and before any plugin was adopted: the bootstrap starts them itself when
/// this fails.
Result HenServer::takeBootPlugins() {
    if (fs_root_ == INVALID_HANDLE || sm_session_ == INVALID_HANDLE) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    if (startup_plugins_found_ || game_.started() || plugin_count_ || boot_plugins_taken_) {
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    }
    boot_plugins_taken_ = true;
    hen::logWrite("hen boot plugins: started by HEN after startup");
    return 0;
}

Result HenServer::adoptPlugin(const HenPluginRecord& plugin, Handle control_session) {
    const HenPluginName& name = plugin.name;
    if (!name.name[0] || !std::memchr(name.name, '\0', sizeof(name.name))) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    for (u32 index = 0; index < plugin_count_; index++) {
        if (ounce::samePluginName(plugins_[index].name.name, name.name)) {
            return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
        }
    }
    if (plugin_count_ == HEN_MAX_PLUGINS) {
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    plugins_[plugin_count_++] = {name, plugin.process_id, control_session};
    // The new plugin has not been told the running application yet.
    published_program_ = PublishUnknown;
    return 0;
}

/// Tells every plugin the program ID of the running application when it has
/// changed, or when a plugin was adopted since the last time. PM is asked at
/// most every ApplicationPollNs. A plugin that does not know the notice answers
/// BadInput, and that is ignored. A plugin whose control session closed is
/// removed.
void HenServer::publishApplication() {
    // GameArm lends HEN its pm:dmnt session once it has opened the game monitor.
    if (!serviceIsActive(pmdmntGetServiceSession())) {
        return;
    }
    const u64 now = armGetSystemTick();
    if (published_program_ != PublishUnknown && now < application_next_poll_) {
        return;
    }
    application_next_poll_ = now + armNsToTicks(ApplicationPollNs);

    // Zero for the Home Menu, and when PM has no application process.
    u64 program_id = 0;
    u64 process_id = 0;
    if (R_SUCCEEDED(pmdmntGetApplicationProcessId(&process_id)) && process_id) {
        if (R_FAILED(pmdmntGetProgramId(&program_id, process_id))) {
            program_id = 0;
        }
    }
    if (program_id == published_program_) {
        return;
    }
    published_program_ = program_id;

    // Down from the end, so that removing a plugin leaves the rest in place.
    for (u32 index = plugin_count_; index > 0; index--) {
        Service control = {};
        serviceCreate(&control, plugins_[index - 1].control_session);
        control.own_handle = false;
        const Result rc = serviceDispatchIn(&control, HEN_PLUGIN_CONTROL_APPLICATION, program_id);
        if (rc == KERNELRESULT(ConnectionClosed)) {
            removePlugin(index - 1);
        }
    }
}

//-----------------------------------------------------------------------------
// Homebrew commands
//-----------------------------------------------------------------------------

/// Returns HEN's retained handle only when it belongs to the application
/// that pm:dmnt currently reports. The IPC reply makes the caller's COPY.
Result HenServer::getCurrentGameProcessHandle(Handle* out_process) {
    *out_process = INVALID_HANDLE;
    // PM may not answer while a launch holds Loader.
    if (!serviceIsActive(pmdmntGetServiceSession()) || launchesProcess() ||
        game_.holdsLoader()) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }

    u64 current_pid = 0;
    Result result = pmdmntGetApplicationProcessId(&current_pid);
    if (R_FAILED(result)) return result;
    if (!current_pid) return MAKERESULT(Module_Libnx, LibnxError_NotFound);

    for (u32 index = 0; index < MaxSessions; index++) {
        if (homebrew_sessions_[index] == INVALID_HANDLE ||
            homebrew_processes_[index] == INVALID_HANDLE) {
            continue;
        }

        u64 retained_pid = 0;
        result = svcGetProcessId(&retained_pid, homebrew_processes_[index]);
        if (R_SUCCEEDED(result) && retained_pid == current_pid) {
            *out_process = homebrew_processes_[index];
            return 0;
        }
    }
    return MAKERESULT(Module_Libnx, LibnxError_NotFound);
}

/// Returns HEN's FS process handle, so that a plugin or a program can use
/// RO's FS patch commands (kaihen/patch.h). Every HEN client gets it, as it
/// gets FS's root and Loader's root. HEN keeps the handle; the IPC reply
/// makes the caller's COPY.
Result HenServer::getFilesystemProcess(Handle* out_process) {
    *out_process = game_.filesystemProcessHandle();
    if (*out_process == INVALID_HANDLE) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    return 0;
}

/// Asks the named plugin for a new client session.
Result HenServer::openPlugin(const HenPluginName& name, Handle* out_session) {
    if (!std::memchr(name.name, '\0', sizeof(name.name))) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    // A reload stops the plugins and uses their control sessions.
    if (reloader_.busy()) {
        return KAIHEN_RESULT_PLUGIN_BUSY;
    }
    for (u32 index = 0; index < plugin_count_; index++) {
        if (!ounce::samePluginName(plugins_[index].name.name, name.name)) {
            continue;
        }
        Service control = {};
        serviceCreate(&control, plugins_[index].control_session);
        control.own_handle = false;
        const Result rc = serviceDispatch(&control, HEN_PLUGIN_CONTROL_CREATE_SESSION,
            .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
            .out_handles = out_session,
        );
        // The plugin closed its control session, so it no longer serves.
        if (rc == KERNELRESULT(ConnectionClosed)) {
            removePlugin(index);
            return MAKERESULT(Module_Libnx, LibnxError_NotFound);
        }
        return rc;
    }
    return MAKERESULT(Module_Libnx, LibnxError_NotFound);
}

/// Games get the folder's modules while the session is open.
Result HenServer::addGameModules(const HenGameModuleFolder& folder, u32 session) {
    if (!ounce::isGameModuleFolder(folder.path)) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    for (u32 index = 0; index < game_module_count_; index++) {
        if (game_modules_[index].session == session ||
            ounce::samePluginName(game_modules_[index].folder.path, folder.path)) {
            return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
        }
    }
    if (game_module_count_ == HEN_MAX_GAME_MODULE_FOLDERS) {
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    game_modules_[game_module_count_++] = {folder, session};
    publishGameModules();
    hen::logWrite("hen game modules: %s added", folder.path);
    return 0;
}

void HenServer::removeGameModules(u32 session) {
    for (u32 index = 0; index < game_module_count_; index++) {
        if (game_modules_[index].session != session) {
            continue;
        }
        hen::logWrite("hen game modules: %s removed", game_modules_[index].folder.path);
        game_module_count_--;
        for (u32 next = index; next < game_module_count_; next++) {
            game_modules_[next] = game_modules_[next + 1];
        }
        publishGameModules();
        return;
    }
}

void HenServer::publishGameModules() {
    HenGameModuleFolder folders[HEN_MAX_GAME_MODULE_FOLDERS] = {};
    for (u32 index = 0; index < game_module_count_; index++) {
        folders[index] = game_modules_[index].folder;
    }
    layeredfs_.setModuleFolders(folders, game_module_count_);
}

void HenServer::removePlugin(u32 index) {
    ounce::closeHandle(&plugins_[index].control_session);
    plugin_count_--;
    for (u32 next = index; next < plugin_count_; next++) {
        plugins_[next] = plugins_[next + 1];
    }
    plugins_[plugin_count_] = {};
}

/// Stops listing the plugins whose process has exited. It runs before the
/// count is returned and before a plugin is opened, so a list read between
/// the two can still name a plugin that exits in the meantime.
void HenServer::removeExitedPlugins() {
    // PM may not answer while a launch holds Loader. The list is then
    // brought up to date by a later request.
    if (launchesProcess() || game_.holdsLoader()) {
        return;
    }
    for (u32 index = plugin_count_; index > 0; index--) {
        if (!game_.processExists(plugins_[index - 1].process_id)) {
            removePlugin(index - 1);
        }
    }
    for (u32 index = process_count_; index > 0; index--) {
        const PluginProcess process = processes_[index - 1];
        if (process.process_id && !game_.processExists(process.process_id)) {
            removePluginProcess(process.name);
        }
    }
}

//-----------------------------------------------------------------------------
// Plugin actions
//-----------------------------------------------------------------------------

void HenServer::addPluginProcess(const HenPluginName& name, u64 process_id) {
    if (process_count_ < MaxPluginProcesses) {
        PluginProcess& process = processes_[process_count_++];
        process = {};
        process.name = name;
        process.process_id = process_id;
    }
}

void HenServer::removePluginProcess(const HenPluginName& name) {
    PluginProcess* process = findPluginProcess(name);
    if (!process) {
        return;
    }
    ounce::closeHandle(&process->closing_control);
    const u32 index = static_cast<u32>(process - processes_);
    process_count_--;
    for (u32 next = index; next < process_count_; next++) {
        processes_[next] = processes_[next + 1];
    }
    processes_[process_count_] = {};
}

HenServer::PluginProcess* HenServer::findPluginProcess(const HenPluginName& name) {
    for (u32 index = 0; index < process_count_; index++) {
        if (ounce::samePluginName(processes_[index].name.name, name.name)) {
            return &processes_[index];
        }
    }
    return nullptr;
}

/// Finds the processes of the plugins that the bootstrap started. It told
/// HEN only about those with a service. The others have HEN's program ID and
/// process IDs after HEN's, in the order of plugin-status.txt. When some have
/// exited already, or the file does not list all of them, the order does not
/// say which are left: their IDs stay zero.
void HenServer::findStartupPlugins() {
    if (boot_plugins_taken_) {
        // The bootstrap started none: HEN starts them (findBootPlugins), and
        // plugin-status.txt is still the last boot's until then.
        startup_plugins_found_ = true;
        return;
    }
    char* text = new (std::nothrow) char[PluginStatusCapacity];
    u64 size = 0;
    const Result rc = text ? readPluginStatus(text, &size)
                           : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    if (R_FAILED(rc) && ++startup_attempts_ < ReadAttempts) {
        startup_next_attempt_ = armGetSystemTick() + armNsToTicks(ReadRetryNs);
        delete[] text;
        return;
    }
    startup_plugins_found_ = true;
    for (u32 index = 0; index < plugin_count_; index++) {
        addPluginProcess(plugins_[index].name, plugins_[index].process_id);
    }

    u64 own_program = 0;
    if (R_FAILED(svcGetInfo(&own_program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0))) {
        delete[] text;
        return;
    }
    u64 found[MaxPluginProcesses];
    u32 found_count = 0;
    for (u64 id = status_.process_id + 1;
         id <= status_.process_id + StartupProcessRange && found_count < MaxPluginProcesses; id++) {
        bool listed = false;
        for (u32 index = 0; index < plugin_count_; index++) {
            listed = listed || plugins_[index].process_id == id;
        }
        u64 program = 0;
        if (!listed && game_.processExists(id) &&
            R_SUCCEEDED(pmdmntGetProgramId(&program, id)) && program == own_program) {
            found[found_count++] = id;
        }
    }
    if (!found_count) {
        delete[] text;
        return;
    }
    const u32 first = process_count_;
    const char* cursor = text;
    HenPluginName name = {};
    while (size && ounce::nextStartedPlugin(&cursor, text + size, name.name, sizeof(name.name))) {
        if (!findPluginProcess(name)) {
            addPluginProcess(name, 0);
        }
    }
    const bool complete = size && ounce::isCompletePluginStatus(text, size);
    delete[] text;
    if (complete && process_count_ - first == found_count) {
        for (u32 index = 0; index < found_count; index++) {
            processes_[first + index].process_id = found[index];
        }
    }
}

/// A missing file means that no plugin was started.
Result HenServer::readPluginStatus(char* text, u64* out_size) {
    SdReader reader;
    u64 file_size = 0;
    *out_size = 0;
    Result rc = reader.begin(fs_root_, "/kaihen/plugin-status.txt", &file_size);
    if (R_SUCCEEDED(rc) && file_size) {
        rc = reader.read(text, PluginStatusCapacity, out_size);
    }
    if (R_FAILED(rc)) {
        *out_size = 0;
    }
    return rc == PathNotFound ? 0 : rc;
}

Result HenServer::requestPluginAction(const HenPluginActionRequest& request) {
    if (!validPluginName(request.name) || request.action < HenPluginAction_Start ||
        request.action > HenPluginAction_ForceRestart ||
        ounce::samePluginName(request.name.name, "layeredfs")) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    if (!startup_plugins_found_) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    if (launcher_.busy() || action_status_.phase == HenPluginActionPhase_Waiting) {
        return KAIHEN_RESULT_PLUGIN_BUSY;
    }
    removeExitedPlugins();
    const PluginProcess* process = findPluginProcess(request.name);
    if (process && !process->process_id) {
        return KAIHEN_RESULT_PLUGIN_UNKNOWN;
    }
    if (request.action == HenPluginAction_Start && process) {
        return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    }
    const bool starts = PluginLauncher::startsPlugin(request.action);
    if (!starts && !process) {
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }
    if (starts && !process && process_count_ == MaxPluginProcesses) {
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    action_ = request;
    if (process) {
        // The list keeps the file's own spelling.
        action_.name = process->name;
    }
    action_status_ = {};
    action_status_.phase = HenPluginActionPhase_Waiting;
    action_deadline_ = armGetSystemTick() + armNsToTicks(ActionWaitNs);
    return 0;
}

HenPluginActionStatus HenServer::pluginActionStatus() const {
    HenPluginActionStatus status = action_status_;
    if (launcher_.busy()) {
        status.stage = launcher_.stage();
    }
    return status;
}

void HenServer::stepPluginAction() {
    PluginLauncher::Outcome outcome;
    if (launcher_.takeOutcome(&outcome)) {
        finishPluginAction(outcome);
        return;
    }
    if (action_status_.phase != HenPluginActionPhase_Waiting) {
        return;
    }
    // Stopping needs no Loader gate.
    if (!PluginLauncher::startsPlugin(action_.action) ||
        (game_.gateIsFree() && layeredfs_.canPause())) {
        beginPluginAction();
    } else if (armGetSystemTick() >= action_deadline_) {
        action_status_.phase = HenPluginActionPhase_Finished;
        action_status_.result = KAIHEN_RESULT_PLUGIN_BUSY;
    }
}

/// Takes the plugin out of the service list, so that nothing opens it while
/// it stops, and starts the action's thread.
void HenServer::beginPluginAction() {
    PluginLauncher::Request request = {};
    request.name = action_.name;
    request.action = static_cast<HenPluginAction>(action_.action);
    request.old_control = INVALID_HANDLE;
    request.handoff_ready = layeredfs_.handoffReady();
    request.serves_creport = layeredfs_.servesCode();
    request.creport_setting = layeredfs_.creportSetting();
    if (PluginProcess* process = findPluginProcess(action_.name)) {
        request.old_process = process->process_id;
        request.old_closing = process->closing;
        request.old_control = process->closing_control;
        process->closing_control = INVALID_HANDLE;
    }
    for (u32 index = 0; index < plugin_count_; index++) {
        if (ounce::samePluginName(plugins_[index].name.name, action_.name.name)) {
            request.old_control = plugins_[index].control_session;
            plugins_[index].control_session = INVALID_HANDLE;
            removePlugin(index);
            break;
        }
    }
    action_status_.phase = HenPluginActionPhase_Running;
    const Result rc = launcher_.begin(request);
    if (R_FAILED(rc)) {
        PluginLauncher::Outcome outcome = {};
        outcome.request = request;
        outcome.closing = request.old_closing;
        outcome.result = rc;
        outcome.new_control = INVALID_HANDLE;
        finishPluginAction(outcome);
    }
}

void HenServer::finishPluginAction(const PluginLauncher::Outcome& outcome) {
    const PluginLauncher::Request& request = outcome.request;
    if (outcome.stopped) {
        removePluginProcess(request.name);
    } else if (outcome.closing) {
        Handle control = request.old_control;
        if (PluginProcess* process = findPluginProcess(request.name)) {
            process->closing = true;
            process->closing_control = control;
        } else {
            ounce::closeHandle(&control);
        }
    } else {
        // The old process, if any, still runs: list its service again.
        if (PluginProcess* process = findPluginProcess(request.name)) {
            process->closing = false;
        }
        if (request.old_control != INVALID_HANDLE &&
            R_FAILED(adoptPlugin({request.name, request.old_process}, request.old_control))) {
            svcCloseHandle(request.old_control);
        }
    }

    u32 state = HenPluginOutcome_None;
    if (outcome.new_process) {
        addPluginProcess(request.name, outcome.new_process);
        state = outcome.ready ? HenPluginOutcome_Running : HenPluginOutcome_NotReady;
        if (outcome.new_control != INVALID_HANDLE) {
            state = HenPluginOutcome_Published;
            if (R_FAILED(adoptPlugin({request.name, outcome.new_process}, outcome.new_control))) {
                svcCloseHandle(outcome.new_control);
                state = HenPluginOutcome_TooManyServices;
            }
        }
    } else if (outcome.stopped) {
        state = HenPluginOutcome_Stopped;
    }
    action_status_.phase = HenPluginActionPhase_Finished;
    action_status_.stage = launcher_.stage();
    action_status_.result = outcome.result;
    action_status_.outcome = state;
    action_status_.process_id = outcome.new_process;
}

//-----------------------------------------------------------------------------
// HEN reloads: the old HEN
//-----------------------------------------------------------------------------

Result HenServer::requestReload() {
    if (!startup_plugins_found_) {
        return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    }
    if (reloader_.busy() || reload_plugins_ || reload_status_.phase == HenReloadPhase_Waiting) {
        return KAIHEN_RESULT_PLUGIN_BUSY;
    }
    // Neither recovers: the reload would wait for ever.
    if (layeredfs_.status().phase == HenLayeredFsPhase_Unsafe ||
        game_.status().phase == HenGamePhase_Fault) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    // The application of the reload that started this HEN no longer counts.
    closeReloadClient();
    reload_status_.phase = HenReloadPhase_Waiting;
    reload_status_.stage = HenReloadStage_None;
    reload_status_.result = 0;
    reload_next_check_ = 0;
    return 0;
}

Result HenServer::requestReloadFromApplication(u32 index, Handle* out_client) {
    u64 process = 0;
    Result rc = svcGetProcessId(&process, homebrew_processes_[index]);
    // The reload would end a plugin, which runs under HEN's or the multi-core
    // plugin program ID.
    u64 program = 0;
    u64 own_program = 0;
    if (R_SUCCEEDED(svcGetInfo(&program, InfoType_ProgramId, homebrew_processes_[index], 0)) &&
        R_SUCCEEDED(svcGetInfo(&own_program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)) &&
        (program == own_program || program == PluginLauncher::MulticoreProgramId)) {
        rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    if (R_SUCCEEDED(rc)) {
        rc = requestReload();
    }
    if (R_SUCCEEDED(rc)) {
        rc = svcCreateSession(&reload_client_session_, out_client, 0, 0);
        if (R_FAILED(rc)) {
            reload_client_session_ = INVALID_HANDLE;
            *out_client = INVALID_HANDLE;
            reload_status_.phase = HenReloadPhase_None;
        } else {
            reload_client_process_ = process;
            reload_client_index_ = index;
        }
    }
    return rc;
}

/// Withdraws a reload that has changed nothing yet: its application asked for
/// that, or was closed. A later one goes on without the application.
bool HenServer::withdrawReload() {
    if (reload_status_.phase == HenReloadPhase_Waiting) {
        reload_status_.phase = HenReloadPhase_None;
        closeReloadClient();
        return true;
    }
    return reloader_.busy() && reloader_.cancel();
}

/// Not while the reloader's thread runs: it borrows the handles.
void HenServer::closeReloadClient() {
    ounce::closeHandle(&reload_client_session_);
    ounce::closeHandle(&reload_client_handle_);
    reload_client_index_ = MaxSessions;
    reload_client_process_ = 0;
}

HenLayeredFsStatus HenServer::layeredFsStatus() const {
    return reloader_.busy() ? reload_layeredfs_status_ : layeredfs_.status();
}

HenApplicationLaunchStatus HenServer::launchStatus() const {
    return reloader_.busy() ? reload_launch_status_ : layeredfs_.launchStatus();
}

HenReloadStatus HenServer::reloadStatus() const {
    HenReloadStatus status = reload_status_;
    if (reloader_.busy()) {
        status.stage = reloader_.stage();
    }
    return status;
}

/// Begins a waiting reload once nothing uses the Loader gate, LayeredFS has
/// no launch to finish, and no application but the one that asked for it runs.
void HenServer::stepReload() {
    Result result = 0;
    bool replaced = false;
    if (reloader_.takeOutcome(&result, &replaced)) {
        reload_status_.stage = reloader_.stage();
        reload_status_.result = result;
        if (replaced) {
            // The new HEN writes the report.
            exit_requested_ = true;
        } else {
            reload_status_.phase = HenReloadPhase_Failed;
            closeReloadClient();
            writeReloadFile();
            if (reloader_.stoppedPlugins()) {
                restartPlugins();
            }
        }
        return;
    }
    if (reload_status_.phase != HenReloadPhase_Waiting || reloader_.busy()) {
        return;
    }
    const u64 now = armGetSystemTick();
    if (now < reload_next_check_) {
        return;
    }
    reload_next_check_ = now + armNsToTicks(ReloadPollNs);
    if (launcher_.busy() || action_status_.phase == HenPluginActionPhase_Waiting ||
        !game_.gateIsFree() || !layeredfs_.canRemove() ||
        otherApplicationRuns(reload_client_process_) || !game_.releasePackage()) {
        return;
    }
    reload_status_.phase = HenReloadPhase_Running;
    result = beginReload();
    if (R_FAILED(result)) {
        reload_status_.phase = HenReloadPhase_Failed;
        reload_status_.result = result;
        closeReloadClient();
        writeReloadFile();
    }
}

Result HenServer::beginReload() {
    HenReloader::Request request = {};
    request.fs_root = fs_root_;
    request.sm_session = sm_session_;
    request.own_process = status_.process_id;
    request.reload_count = reload_status_.reload_count + 1;
    request.client_process = reload_client_process_;
    request.client_session = reload_client_session_;
    // Closing this session withdraws a waiting reload, so it is open here.
    request.client_process_handle = homebrew_processes_[reload_client_index_];
    // restartPlugins() starts every listed plugin that is not running.
    dropEndedPlugins(nullptr);
    static_assert(MaxPluginProcesses == ounce::MaxStatusPlugins);
    static_assert(sizeof(request.plugins) / sizeof(request.plugins[0]) == MaxPluginProcesses);
    for (u32 index = 0; index < process_count_; index++) {
        const PluginProcess& process = processes_[index];
        PluginLauncher::RunningPlugin& plugin = request.plugins[request.plugin_count++];
        plugin = {process.process_id, INVALID_HANDLE, process.closing};
        for (u32 listed = 0; listed < plugin_count_; listed++) {
            if (plugins_[listed].process_id == process.process_id) {
                plugin.control = plugins_[listed].control_session;
            }
        }
    }
    reload_layeredfs_status_ = layeredfs_.status();
    reload_launch_status_ = layeredfs_.launchStatus();
    const Result rc = openOwnSession(&request.own_session);
    return R_FAILED(rc) ? rc : reloader_.begin(request);
}

/// Opens a control session with this HEN, for RO.
Result HenServer::openOwnSession(Handle* out_client) {
    for (Handle& available : sessions_) {
        if (available != INVALID_HANDLE) {
            continue;
        }
        const Result rc = svcCreateSession(&available, out_client, 0, 0);
        if (R_FAILED(rc)) {
            available = INVALID_HANDLE;
        }
        return rc;
    }
    return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
}

/// Writes what the last reload did. HEN does not depend on it.
void HenServer::writeReloadFile() const {
    char text[480];
    int length = 0;
    const HenReloadStatus& status = reload_status_;
    if (status.phase == HenReloadPhase_Failed && status.stage == HenReloadStage_ReplaceRo) {
        length = std::snprintf(text, sizeof(text),
            "HEN was reloaded, but the new RO does not answer (result 0x%x). Restart the "
            "console.\n", static_cast<unsigned>(status.result));
    } else if (status.phase == HenReloadPhase_Failed) {
        const char* reason = "";
        if (status.stage == HenReloadStage_CheckRo &&
            status.result != KERNELRESULT(Cancelled)) {
            reason = " The running RO is too old: restart the console once.";
        } else if (status.result == KAIHEN_RESULT_BAD_PLUGIN_FILE) {
            reason = " /kaihen/bin/hen/main is damaged or not fully copied.";
        } else if (status.result == KAIHEN_RESULT_UNKNOWN_COMMAND) {
            reason = " The HEN on the SD card is too old to be reloaded into.";
        } else if (status.result == KAIHEN_RESULT_PLUGIN_BUSY) {
            reason = " A game was started, or a program was still loading.";
        } else if (status.result == KERNELRESULT(Cancelled)) {
            reason = " It was cancelled, or the app that asked for it was closed.";
        }
        length = std::snprintf(text, sizeof(text),
            "Reload failed in step %u (result 0x%x). The old HEN is still running.%s\n",
            static_cast<unsigned>(status.stage), static_cast<unsigned>(status.result), reason);
    } else {
        char unread[80] = "";
        if (R_FAILED(reload_list_result_)) {
            std::snprintf(unread, sizeof(unread), "/kaihen/plugins could not be read (0x%x).\n",
                          static_cast<unsigned>(reload_list_result_));
        }
        length = std::snprintf(text, sizeof(text),
            "HEN was reloaded (%u since the console started, result 0x%x).\n"
            "RO: %s\nPlugins started: %u, failed: %u\n%sLayeredFS: %s\n",
            static_cast<unsigned>(status.reload_count), static_cast<unsigned>(status.result),
            ro_outcome_.new_process ? "replaced" : "not replaced",
            static_cast<unsigned>(status.plugins_started),
            static_cast<unsigned>(status.plugins_failed), unread,
            layeredfs_.status().phase == HenLayeredFsPhase_Ready ? "on" :
                "off, see /kaihen/layeredfs/status.txt");
    }
    if (length <= 0) {
        return;
    }
    const size_t size = static_cast<size_t>(length) < sizeof(text) ? static_cast<size_t>(length)
                                                                    : sizeof(text) - 1;
    SdWriter writer;
    if (R_SUCCEEDED(writer.begin(fs_root_, ReloadFilePath, size)) &&
        R_SUCCEEDED(writer.write(text, size))) {
        writer.finish();
    }
}

//-----------------------------------------------------------------------------
// HEN reloads: the new HEN
//-----------------------------------------------------------------------------

/// A failure leaves the old RO running, and the reload goes on. So does a
/// takeover that is not clean: only the old RO can undo what is left in FS.
void HenServer::beginRoReload() {
    reload_status_.stage = HenReloadStage_ReplaceRo;
    Handle session = INVALID_HANDLE;
    Result rc = openOwnSession(&session);
    if (R_SUCCEEDED(rc)) {
        rc = ro_reloader_.begin(status_.process_id, session, takeover_clean_);
    }
    if (R_FAILED(rc)) {
        ro_outcome_ = {};
        ro_outcome_.result = rc;
        continueTakeover();
    }
}

void HenServer::stepRoReload() {
    // A new RO that was given up on can still answer later.
    const bool was_lost = roLost();
    const bool stuck = !was_lost && ro_reloader_.stuck();
    if (!stuck && !ro_reloader_.takeOutcome(&ro_outcome_)) {
        return;
    }
    if (stuck || ro_outcome_.lost) {
        // Nothing that HEN does works without RO. Programs can still start
        // natively, and the console can be restarted.
        reload_status_.phase = HenReloadPhase_Failed;
        reload_status_.result = stuck ? KERNELRESULT(TimedOut) : ro_outcome_.result;
        writeReloadFile();
        return;
    }
    if (was_lost) {
        reload_status_.phase = HenReloadPhase_Plugins;
        reload_status_.result = ro_outcome_.result;
    }
    continueTakeover();
}

/// Reports RO's replacement, and goes on with LayeredFS and the plugins.
void HenServer::continueTakeover() {
    if (ro_outcome_.new_process) {
        reload_status_.stage = HenReloadStage_None;
    } else if (takeover_clean_) {
        reload_status_.result = ro_outcome_.result;
    } else if (R_SUCCEEDED(reload_status_.result)) {
        // Otherwise the old HEN's failure says why RO was kept.
        reload_status_.result = R_FAILED(ro_outcome_.result) ? ro_outcome_.result
            : MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    startup_plugins_found_ = true;
    takeover_deadline_ = armGetSystemTick() + armNsToTicks(TakeoverNs);
    findReloadPlugins();
}

/// Until the old HEN has exited, this one only answers requests.
Result HenServer::prepareTakeover(const HenReloadBegin& begin) {
    if (begin.version != HenReloadVersion || !begin.old_process || old_hen_process_ ||
        game_.started()) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    old_hen_process_ = begin.old_process;
    return 0;
}

/// The application's session is an ordinary homebrew session from here on.
Result HenServer::adoptReloadClient(Handle session, Handle process) {
    u64 process_id = 0;
    if (!old_hen_process_ || reload_client_process_ ||
        R_FAILED(svcGetProcessId(&process_id, process))) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    homebrew_sessions_[0] = session;
    homebrew_processes_[0] = process;
    reload_client_process_ = process_id;
    return 0;
}

Result HenServer::finishTakeover(const HenReloadFinish& finish) {
    if (!old_hen_process_ || takeover_finished_ || !game_.started()) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    layeredfs_.setCarry(finish.layeredfs);
    reload_status_.reload_count = finish.reload_count;
    reload_status_.result = finish.result;
    takeover_clean_ = finish.layeredfs.state != HenLayeredFsCarryState_Unusable;
    takeover_finished_ = true;
    takeover_deadline_ = armGetSystemTick() + armNsToTicks(TakeoverNs);
    return 0;
}

/// Begins this HEN's work once the old one has exited.
void HenServer::stepTakeover() {
    const u64 now = armGetSystemTick();
    if (!old_hen_process_ || !game_.started() || now < reload_next_check_) {
        return;
    }
    reload_next_check_ = now + armNsToTicks(ReloadPollNs);
    if (game_.processExists(old_hen_process_)) {
        if (!takeover_finished_ || now < takeover_deadline_ ||
            R_FAILED(launcher_.endProcess(old_hen_process_))) {
            return;
        }
    }
    if (!takeover_finished_) {
        // The old HEN ended in the middle. PM may still hold applications
        // for it, and parts of its LayeredFS may be in FS.
        pmdmntClearHook(2);
        HenLayeredFsCarry carry = {};
        carry.state = HenLayeredFsCarryState_Unusable;
        layeredfs_.setCarry(carry);
        reload_status_.reload_count = 1;
    }
    old_hen_process_ = 0;
    reload_status_.phase = HenReloadPhase_Plugins;
    beginRoReload();
}

/// Finds the plugins to start. What could be read is started in any case.
void HenServer::findReloadPlugins() {
    reload_plugins_ = new (std::nothrow) QueuedPlugin[MaxPluginProcesses];
    if (!reload_plugins_) {
        reload_status_.phase = HenReloadPhase_Finished;
        reload_status_.result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        writeReloadFile();
        return;
    }
    for (u32 attempt = 0; attempt < ReadAttempts; attempt++) {
        if (attempt) {
            svcSleepThread(ReadRetryNs);
        }
        reload_list_result_ = listReloadPlugins();
        if (R_SUCCEEDED(reload_list_result_)) {
            break;
        }
    }
    if (R_SUCCEEDED(reload_status_.result)) {
        reload_status_.result = reload_list_result_;
    }
}

/// Lists the plugins to start, the same way the bootstrap does: loose .nso
/// files are moved into their folders, and folders with flags/manual.flag
/// are skipped. A missing plugins folder is not an error.
Result HenServer::listReloadPlugins() {
    reload_plugin_count_ = 0;
    FsFileSystem sd = {};
    Result rc = ounce::openPluginSdCard(fs_root_, &sd);
    if (R_FAILED(rc)) {
        return rc;
    }
    // Static: too large for the stack, and only the main thread calls this.
    static ounce::PluginFolder folders[MaxPluginProcesses];
    u32 count = 0;
    ounce::movePluginsIntoFolders(&sd, nullptr, nullptr);
    rc = ounce::listPluginFolders(&sd, folders, MaxPluginProcesses, &count);
    fsFsClose(&sd);
    // Plugins to start are sorted first.
    for (u32 index = 0; index < count && folders[index].state == ounce::PluginFolderState_Start;
         index++) {
        QueuedPlugin& entry = reload_plugins_[reload_plugin_count_++];
        entry = {};
        std::memcpy(entry.name.name, folders[index].name, sizeof(entry.name.name));
    }
    return rc == PathNotFound ? 0 : rc;
}

/// Removes the plugins whose process has ended from HEN's lists. out_names
/// gets the ones that no action asked to exit.
u32 HenServer::dropEndedPlugins(QueuedPlugin* out_names) {
    u32 count = 0;
    for (u32 index = 0; index < process_count_;) {
        const PluginProcess& process = processes_[index];
        if (!process.process_id || launcher_.processExists(process.process_id)) {
            index++;
            continue;
        }
        const HenPluginName name = process.name;
        if (out_names && !process.closing) {
            out_names[count++].name = name;
        }
        for (u32 listed = 0; listed < plugin_count_; listed++) {
            if (ounce::samePluginName(plugins_[listed].name.name, name.name)) {
                removePlugin(listed);
                break;
            }
        }
        removePluginProcess(name);
    }
    return count;
}

/// Starts the plugins that a failed reload stopped.
void HenServer::restartPlugins() {
    reload_plugins_ = new (std::nothrow) QueuedPlugin[MaxPluginProcesses];
    reload_plugin_count_ = dropEndedPlugins(reload_plugins_);
    reload_plugin_next_ = 0;
    reload_plugin_attempts_ = 0;
    reload_plugin_starting_ = false;
    restarting_plugins_ = reload_plugins_ != nullptr;
}

/// Starts the listed plugins one after the other, once LayeredFS is
/// installed, and then writes the report: hen-reload.txt after a reload,
/// plugin-status.txt at boot (boot_plugins_listed_). restartPlugins()
/// writes no report.
void HenServer::stepReloadPlugins() {
    if (!reload_plugins_ || launcher_.busy() ||
        action_status_.phase == HenPluginActionPhase_Waiting) {
        return;
    }
    const bool boot = boot_plugins_listed_ && !restarting_plugins_;
    // At boot, game arming that has failed never frees the Loader gate again,
    // and no plugin can be started without it (nor by Start in homebrew): the
    // rest are recorded as not started, with game arming's result, at once,
    // rather than tried for minutes.
    const HenGameStatus game = game_.status();
    const bool game_failed = boot && game.phase == HenGamePhase_Fault;
    if (reload_plugin_starting_) {
        reload_plugin_starting_ = false;
        if (action_status_.result == KAIHEN_RESULT_PLUGIN_BUSY && !game_failed &&
            ++reload_plugin_attempts_ < ReloadPluginAttempts) {
            return;
        }
        if (boot) {
            recordBootPluginOutcome(reload_plugins_[reload_plugin_next_].name);
        } else if (restarting_plugins_) {
            // No report counts these.
        } else if (R_FAILED(action_status_.result)) {
            reload_status_.plugins_failed++;
        } else {
            reload_status_.plugins_started++;
        }
        reload_plugin_next_++;
        reload_plugin_attempts_ = 0;
        return;
    }
    // The plugins wait here for LayeredFS, which hands them their sessions on
    // all cores (PluginLauncher::startNewProcess). Each start also waits
    // (stepPluginAction) until the Loader gate is free. LayeredFS's own steps
    // wait while a start has the gate. The two never run at the same time.
    if (!boot && !layeredfs_.settled() && armGetSystemTick() < takeover_deadline_) {
        return;
    }
    if (boot && !game_failed && reload_plugin_next_ < reload_plugin_count_ &&
        !layeredfs_.settled() && armGetSystemTick() < boot_layeredfs_deadline_) {
        return;
    }
    if (game_failed) {
        while (reload_plugin_next_ < reload_plugin_count_) {
            recordBootPlugin(reload_plugins_[reload_plugin_next_++].name.name,
                             "not started: kaiHEN's game arming failed", game.phase, game.result);
        }
        hen::logWrite("hen boot plugins: game arming failed (0x%x); not started",
                      static_cast<unsigned>(game.result));
    }
    if (reload_plugin_next_ < reload_plugin_count_) {
        HenPluginActionRequest request = {};
        request.name = reload_plugins_[reload_plugin_next_].name;
        request.action = HenPluginAction_Start;
        const Result rc = requestPluginAction(request);
        if (R_SUCCEEDED(rc)) {
            reload_plugin_starting_ = true;
        } else {
            if (boot) {
                recordBootPlugin(request.name.name, "failed to start", 0, rc);
            } else if (!restarting_plugins_) {
                reload_status_.plugins_failed++;
            }
            reload_plugin_next_++;
        }
        return;
    }
    delete[] reload_plugins_;
    reload_plugins_ = nullptr;
    if (boot) {
        writeBootPluginStatus();
        return;
    }
    if (restarting_plugins_) {
        restarting_plugins_ = false;
        return;
    }
    reload_status_.phase = HenReloadPhase_Finished;
    writeReloadFile();
}

//-----------------------------------------------------------------------------
// Boot plugins, started by HEN once startup is over
//-----------------------------------------------------------------------------

/// Lists the plugins to start at boot, as the bootstrap did (loose .nso files
/// moved into their folders, flags/manual.flag skipped, load_priority
/// order), records the ones that are not started, and hands the rest to
/// stepReloadPlugins, which starts them one after the other at once. Called
/// once, as soon as game arming runs (right after the bootstrap ends), with no
/// game launch needed.
void HenServer::findBootPlugins() {
    boot_plugins_listed_ = true;
    boot_layeredfs_deadline_ = armGetSystemTick() + armNsToTicks(TakeoverNs);
    boot_status_ = new (std::nothrow) char[PluginStatusCapacity];
    boot_status_size_ = 0;
    reload_plugins_ = new (std::nothrow) QueuedPlugin[MaxPluginProcesses];
    reload_plugin_count_ = 0;
    reload_plugin_next_ = 0;
    reload_plugin_attempts_ = 0;
    reload_plugin_starting_ = false;
    if (!reload_plugins_) {
        hen::logWrite("hen boot plugins: out of memory");
        writeBootPluginStatus();
        return;
    }

    // Static: too large for the stack, and only the main thread calls this.
    static ounce::PluginFolder folders[MaxPluginProcesses];
    u32 count = 0;
    Result rc = 0;
    for (u32 attempt = 0; attempt < ReadAttempts; attempt++) {
        if (attempt) {
            svcSleepThread(ReadRetryNs);
        }
        FsFileSystem sd = {};
        rc = ounce::openPluginSdCard(fs_root_, &sd);
        if (R_FAILED(rc)) {
            continue;
        }
        if (!attempt) {
            ounce::movePluginsIntoFolders(&sd, bootPluginMoveFailed, this);
        }
        count = 0;
        rc = ounce::listPluginFolders(&sd, folders, MaxPluginProcesses, &count);
        fsFsClose(&sd);
        if (R_SUCCEEDED(rc) || rc == PathNotFound) {
            break;
        }
    }
    if (R_FAILED(rc) && rc != PathNotFound) {
        hen::logWrite("hen boot plugins: /kaihen/plugins read 0x%x", static_cast<unsigned>(rc));
    }
    // Whatever was listed is started, even if reading the folder failed partway.
    for (u32 index = 0; index < count; index++) {
        const ounce::PluginFolder& folder = folders[index];
        switch (folder.state) {
        case ounce::PluginFolderState_Start: {
            QueuedPlugin& entry = reload_plugins_[reload_plugin_count_++];
            entry = {};
            std::memcpy(entry.name.name, folder.name, sizeof(entry.name.name));
            entry.name.name[sizeof(entry.name.name) - 1] = '\0';
            break;
        }
        case ounce::PluginFolderState_Manual:
            recordBootPlugin(folder.name, "not started: flags/manual.flag (started by hand only)", 0, 0);
            break;
        case ounce::PluginFolderState_NoExecutable:
            recordBootPlugin(folder.name, "not started: no <name>.nso in its folder", 0, 0);
            break;
        case ounce::PluginFolderState_BadExecutable:
            recordBootPlugin(folder.name, "not started: <name>.nso is incomplete or not an NSO", 0, 0);
            break;
        default:
            recordBootPlugin(folder.name, "not started: the folder name is too long", 0, 0);
            break;
        }
    }
    hen::logWrite("hen boot plugins: %u to start", static_cast<unsigned>(reload_plugin_count_));
    if (!reload_plugin_count_) {
        delete[] reload_plugins_;
        reload_plugins_ = nullptr;
        writeBootPluginStatus();
    }
}

void HenServer::bootPluginMoveFailed(void* context, const char* name, Result rc) {
    static_cast<HenServer*>(context)->recordBootPlugin(
        name, "not started: its .nso could not be moved into its folder", 0, rc);
}

/// Adds "<name>: <text>" to plugin-status.txt, with the stage and result when
/// the result is a failure, in the bootstrap's format.
void HenServer::recordBootPlugin(const char* name, const char* text, u32 stage, Result result) {
    if (!boot_status_ || boot_status_size_ >= ounce::MaxStatusSize) {
        return;
    }
    char* out = boot_status_ + boot_status_size_;
    const size_t room = ounce::MaxStatusSize + 1 - boot_status_size_;
    int length = R_FAILED(result)
        ? std::snprintf(out, room, "%s: %s (stage %08x, result 0x%08x)\n", name, text,
                        static_cast<unsigned>(stage), static_cast<unsigned>(result))
        : std::snprintf(out, room, "%s: %s\n", name, text);
    if (length < 0) {
        return;
    }
    boot_status_size_ += static_cast<size_t>(length) < room ? static_cast<size_t>(length) : room - 1;
}

/// The outcome of the last start, as the bootstrap words it.
void HenServer::recordBootPluginOutcome(const HenPluginName& name) {
    const HenPluginActionStatus& status = action_status_;
    const char* text = "failed to start";
    if (status.process_id) {
        switch (status.outcome) {
        case HenPluginOutcome_Published:
            text = "running; HEN lists its service";
            break;
        case HenPluginOutcome_NotReady:
            text = "running, but not ready after 5 seconds; its service is not listed";
            break;
        case HenPluginOutcome_TooManyServices:
            text = "running; its service is not listed, because HEN lists 16 already";
            break;
        default:
            text = "running";
            break;
        }
    } else if (status.result == KAIHEN_RESULT_PLUGIN_BUSY) {
        text = "not started: a game or program was still being loaded";
    }
    recordBootPlugin(name.name, text, status.process_id ? 0 : status.stage,
                     status.process_id ? 0 : status.result);
    hen::logWrite("hen boot plugin %s: %s (0x%x)", name.name, text,
                  static_cast<unsigned>(status.result));
}

void HenServer::writeBootPluginStatus() {
    const size_t size = boot_status_ ? boot_status_size_ : 0;
    SdWriter writer;
    if (R_SUCCEEDED(writer.begin(fs_root_, PluginStatusPath, size)) &&
        (!size || R_SUCCEEDED(writer.write(boot_status_, size)))) {
        writer.finish();
    }
    delete[] boot_status_;
    boot_status_ = nullptr;
    boot_status_size_ = 0;
}
