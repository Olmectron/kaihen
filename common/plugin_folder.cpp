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

#include <cstring>
#include "../libkaihen/include/kaihen/protocol.h"
#include "plugin_folder.hpp"
#include "result.hpp"

static_assert(ounce::PluginNameSize == HEN_PLUGIN_NAME_SIZE);

namespace ounce {
namespace {

constexpr Result BadInput = MAKERESULT(Module_Libnx, LibnxError_BadInput);
constexpr char PluginRoot[] = "/kaihen/plugins";

/// IFileSystemProxy command 18, OpenSdCardFileSystem.
constexpr u32 FsProxyCommand_OpenSdCardFileSystem = 18;

/// Builds an SD card path from parts. fits becomes false if a part overflows.
struct PluginPath {
    char text[FS_MAX_PATH] = {};
    size_t length = 0;
    bool fits = true;

    PluginPath& add(const char* part) {
        const size_t size = std::strlen(part);
        if (length + size >= sizeof(text)) {
            fits = false;
        } else {
            std::memcpy(text + length, part, size + 1);
            length += size;
        }
        return *this;
    }
};

bool isFile(FsFileSystem* sd, const char* path) {
    FsDirEntryType type = FsDirEntryType_Dir;
    return R_SUCCEEDED(fsFsGetEntryType(sd, path, &type)) && type == FsDirEntryType_File;
}

/// Whether /kaihen/plugins/<name>/flags/manual.flag exists: the user's choice
/// not to start the plugin at boot or on a HEN reload. It is a file of its own,
/// so a plugin update that replaces toolbox.json keeps it.
bool hasManualFlag(FsFileSystem* sd, const char* name) {
    PluginPath path;
    path.add(PluginRoot).add("/").add(name).add("/flags/manual.flag");
    return path.fits && isFile(sd, path.text);
}

/// Reads /kaihen/plugins/<name>/toolbox.json, or returns the defaults.
PluginToolbox readToolbox(FsFileSystem* sd, const char* name) {
    PluginToolbox toolbox;
    PluginPath path;
    path.add(PluginRoot).add("/").add(name).add("/toolbox.json");
    FsFile file = {};
    if (!path.fits || R_FAILED(fsFsOpenFile(sd, path.text, FsOpenMode_Read, &file)))
        return toolbox;
    char text[MaxToolboxSize];
    s64 size = 0;
    u64 count = 0;
    if (R_SUCCEEDED(fsFileGetSize(&file, &size)) && size > 0 &&
        static_cast<u64>(size) <= sizeof(text) &&
        R_SUCCEEDED(fsFileRead(&file, 0, text, static_cast<u64>(size), FsReadOption_None,
                               &count)) &&
        count == static_cast<u64>(size))
        parsePluginToolbox(text, count, &toolbox);
    fsFileClose(&file);
    return toolbox;
}

/// Whether the file is a complete NSO. A truncated copy, or a file that is not
/// an NSO, is never packaged or launched.
bool isCompleteExecutable(FsFileSystem* sd, const char* path) {
    FsFile file = {};
    if (R_FAILED(fsFsOpenFile(sd, path, FsOpenMode_Read, &file)))
        return false;
    u8 header[NsoHeaderSize];
    s64 size = 0;
    u64 count = 0;
    const bool complete = R_SUCCEEDED(fsFileGetSize(&file, &size)) && size >= 0 &&
        R_SUCCEEDED(fsFileRead(&file, 0, header, sizeof(header), FsReadOption_None,
                               &count)) &&
        count == sizeof(header) && isCompleteNso(header, static_cast<u64>(size));
    fsFileClose(&file);
    return complete;
}

/// Checks /kaihen/plugins/<name> for a complete <name>.nso, reads its
/// toolbox.json and looks for flags/manual.flag.
PluginFolder inspectFolder(FsFileSystem* sd, const char* name) {
    PluginFolder folder = {};
    folder.load_priority = PluginToolbox{}.load_priority;
    const size_t length = std::strlen(name);
    if (length >= PluginNameSize) {
        std::memcpy(folder.name, name, PluginNameSize - 1);
        folder.state = PluginFolderState_NameTooLong;
        return folder;
    }
    std::memcpy(folder.name, name, length);

    char executable[FS_MAX_PATH];
    if (!pluginFilePath(executable, sizeof(executable), "", name, ".nso") ||
        !isFile(sd, executable)) {
        folder.state = PluginFolderState_NoExecutable;
        return folder;
    }
    if (!isCompleteExecutable(sd, executable)) {
        folder.state = PluginFolderState_BadExecutable;
        return folder;
    }
    folder.load_priority = readPluginToolbox(sd, name).load_priority;
    folder.state = hasManualFlag(sd, name) ? PluginFolderState_Manual
                                           : PluginFolderState_Start;
    return folder;
}

} // namespace

/// Reads /kaihen/plugins/<name>/toolbox.json, or returns the defaults.
PluginToolbox readPluginToolbox(FsFileSystem* sd, const char* name) {
    return readToolbox(sd, name);
}

Result openPluginSdCard(Handle fs_root, FsFileSystem* out) {
    Service root = {};
    serviceCreate(&root, fs_root);
    root.own_handle = false;
    R_TRY(serviceDispatch(&root, FsProxyCommand_OpenSdCardFileSystem,
        .out_num_objects = 1,
        .out_objects = &out->s,
    ));
    // Files and directories opened on a domain share its session. Without a
    // domain, each one has a session of its own.
    serviceConvertToDomain(&out->s);
    return 0;
}

Result movePluginIntoFolder(FsFileSystem* sd, const char* name) {
    PluginPath folder;
    folder.add(PluginRoot).add("/").add(name);
    PluginPath source;
    source.add(folder.text).add(".nso");
    PluginPath target;
    target.add(folder.text).add("/").add(name).add(".nso");
    if (!name[0] || !folder.fits || !source.fits || !target.fits)
        return BadInput;
    if (!isFile(sd, source.text))
        return 0;

    FsDirEntryType type = FsDirEntryType_File;
    Result rc = fsFsGetEntryType(sd, folder.text, &type);
    if (R_FAILED(rc)) {
        rc = fsFsCreateDirectory(sd, folder.text);
    } else if (type != FsDirEntryType_Dir) {
        // A file already uses the folder's name.
        rc = BadInput;
    } else if (R_SUCCEEDED(fsFsGetEntryType(sd, target.text, &type))) {
        rc = type == FsDirEntryType_File ? fsFsDeleteFile(sd, target.text) : BadInput;
    }
    if (R_SUCCEEDED(rc))
        rc = fsFsRenameFile(sd, source.text, target.text);
    const Result commit = fsFsCommit(sd);
    return R_FAILED(rc) ? rc : commit;
}

void movePluginsIntoFolders(FsFileSystem* sd, PluginMoveFailed failed, void* context) {
    // Collect the names first so the folder is not modified while it is
    // being read. Names that do not fit in the buffer go in a later round.
    constexpr u32 MaxRounds = 8;
    for (u32 round = 0; round < MaxRounds; round++) {
        FsDir directory = {};
        if (R_FAILED(fsFsOpenDirectory(sd, PluginRoot, FsDirOpenMode_ReadFiles, &directory)))
            return;
        char names[1024];
        size_t used = 0;
        bool more = false;
        FsDirectoryEntry entry = {};
        for (;;) {
            s64 count = 0;
            if (R_FAILED(fsDirRead(&directory, &count, 1, &entry)) || count != 1)
                break;
            const size_t stem = nsoStemLength(entry.name);
            if (entry.type != FsDirEntryType_File || !stem || isHiddenPluginEntry(entry.name))
                continue;
            entry.name[stem] = '\0';
            // An old LayeredFS plugin is left in place and never started.
            if (samePluginName(entry.name, "layeredfs"))
                continue;
            if (used + stem + 1 > sizeof(names)) {
                more = true;
                continue;
            }
            std::memcpy(names + used, entry.name, stem + 1);
            used += stem + 1;
        }
        fsDirClose(&directory);

        u32 moved = 0;
        for (size_t at = 0; at < used; at += std::strlen(names + at) + 1) {
            const Result rc = movePluginIntoFolder(sd, names + at);
            if (R_SUCCEEDED(rc))
                moved++;
            else if (failed)
                failed(context, names + at, rc);
        }
        if (!more || !moved)
            return;
    }
}

Result listPluginFolders(FsFileSystem* sd, PluginFolder* list, u32 capacity, u32* count) {
    *count = 0;
    FsDir directory = {};
    Result rc = fsFsOpenDirectory(sd, PluginRoot, FsDirOpenMode_ReadDirs, &directory);
    if (R_FAILED(rc))
        return rc;
    FsDirectoryEntry entry = {};
    for (;;) {
        s64 read = 0;
        rc = fsDirRead(&directory, &read, 1, &entry);
        if (R_FAILED(rc) || read != 1)
            break;
        // LayeredFS is built into HEN. An older copy must not install a
        // second set of hooks.
        if (entry.type != FsDirEntryType_Dir || isHiddenPluginEntry(entry.name) ||
            samePluginName(entry.name, "layeredfs"))
            continue;
        insertPluginFolder(list, count, capacity, inspectFolder(sd, entry.name));
    }
    fsDirClose(&directory);
    return rc;
}

} // namespace ounce
