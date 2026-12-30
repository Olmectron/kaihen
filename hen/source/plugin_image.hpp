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
// Checks of plugin files, without libnx calls, so that they build in host
// tests.
#include <cstddef>
#include <cstring>
#include <switch/types.h>
#include "../../common/plugin_toolbox.hpp"

namespace ounce {

constexpr size_t NsoHeaderSize = 0x100;

/// Whether the file has an NSO header and is long enough for the three
/// segments that the header describes.
inline bool isCompleteNso(const u8 header[NsoHeaderSize], u64 file_size) {
    if (file_size < NsoHeaderSize || std::memcmp(header, "NSO0", 4)) return false;
    for (u32 segment = 0; segment < 3; segment++) {
        u32 offset = 0;
        u32 stored_size = 0;
        std::memcpy(&offset, header + 0x10 + segment * 0x10, sizeof(offset));
        std::memcpy(&stored_size, header + 0x60 + segment * 4, sizeof(stored_size));
        if (u64(offset) + stored_size > file_size) return false;
    }
    return true;
}

/// Whether two plugin names mean the same file: the SD card's file system
/// ignores case.
inline bool samePluginName(const char* a, const char* b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
    while (*a && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return lower(*a) == lower(*b);
}

/// Whether a HenGameModuleFolder's path is one that LayeredFS can use:
/// absolute, terminated, without a slash at its end or an empty, "." or ".."
/// part.
template <size_t Size>
bool isGameModuleFolder(const char (&path)[Size]) {
    const size_t length = strnlen(path, sizeof(path));
    if (length < 2 || length == sizeof(path) || path[0] != '/' || path[length - 1] == '/')
        return false;
    for (size_t index = 0; index < length; index++) {
        const char c = path[index];
        if (static_cast<unsigned char>(c) < 0x20 || c == ':' || c == '\\') return false;
        if (c != '/') continue;
        const char* const part = path + index + 1;
        const size_t part_length = std::strcspn(part, "/");
        if (!part_length || (part[0] == '.' && (part_length == 1 ||
                                                (part_length == 2 && part[1] == '.'))))
            return false;
    }
    return true;
}

/// Case-insensitive comparison, matching the SD card's file system. Used to
/// order plugins that share a load_priority.
inline int comparePluginNames(const char* a, const char* b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
    while (*a && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return static_cast<unsigned char>(lower(*a)) - static_cast<unsigned char>(lower(*b));
}

//-----------------------------------------------------------------------------
// Plugin folders: /kaihen/plugins/<name>/<name>.nso
//-----------------------------------------------------------------------------

/// Plugin name buffer size including the NUL. Equals HEN_PLUGIN_NAME_SIZE.
constexpr size_t PluginNameSize = 64;

/// Entries the loader skips without opening: hidden files and folders
/// (macOS "._name", ".DS_Store") and the "__MACOSX" folder from macOS zips.
inline bool isHiddenPluginEntry(const char* name) {
    return name[0] == '.' || samePluginName(name, "__MACOSX");
}

/// Length of <name> in "<name>.nso" (extension matched case-insensitively),
/// or 0 if the name does not end in .nso.
inline size_t nsoStemLength(const char* name) {
    const size_t length = std::strlen(name);
    if (length <= 4) return 0;
    const char* suffix = name + length - 4;
    return samePluginName(suffix, ".nso") ? length - 4 : 0;
}

/// Writes "<prefix>/kaihen/plugins/<name>/<name><extension>". Returns false,
/// with out set to an empty string, if the path does not fit.
inline bool pluginFilePath(char* out, size_t capacity, const char* prefix, const char* name,
                           const char* extension) {
    const char* const parts[] = {prefix, "/kaihen/plugins/", name, "/", name, extension};
    size_t length = 0;
    for (const char* part : parts) {
        const size_t size = std::strlen(part);
        if (length + size >= capacity) {
            if (capacity) out[0] = '\0';
            return false;
        }
        std::memcpy(out + length, part, size);
        length += size;
    }
    out[length] = '\0';
    return true;
}

/// Whether a plugin folder is started, and if not, why.
enum PluginFolderState : u8 {
    PluginFolderState_Start,        ///< Started at boot and by a HEN reload.
    PluginFolderState_Manual,       ///< The folder has flags/manual.flag: started only by hand.
    PluginFolderState_NoExecutable, ///< The folder has no <name>.nso.
    PluginFolderState_BadExecutable, ///< <name>.nso is incomplete or not an NSO.
    PluginFolderState_NameTooLong,  ///< The name has PluginNameSize characters or more.
};

struct PluginFolder {
    /// Truncated to PluginNameSize - 1 characters for NameTooLong.
    char name[PluginNameSize];
    s32 load_priority;
    PluginFolderState state;
};

/// Start order: plugins to start first, then by load_priority, then by name.
inline bool startsBefore(const PluginFolder& a, const PluginFolder& b) {
    const bool a_starts = a.state == PluginFolderState_Start;
    const bool b_starts = b.state == PluginFolderState_Start;
    if (a_starts != b_starts) return a_starts;
    if (a.load_priority != b.load_priority) return a.load_priority < b.load_priority;
    return comparePluginNames(a.name, b.name) < 0;
}

/// Inserts into a list kept in start order. When the list is full, the entry
/// that would start last is dropped.
inline void insertPluginFolder(PluginFolder* list, u32* count, u32 capacity,
                               const PluginFolder& folder) {
    u32 at = *count;
    while (at && startsBefore(folder, list[at - 1])) at--;
    if (at >= capacity) return;
    u32 last = *count < capacity ? *count : capacity - 1;
    for (; last > at; last--) list[last] = list[last - 1];
    list[at] = folder;
    if (*count < capacity) (*count)++;
}

/// As many plugins as the bootstrap lists in plugin-status.txt, and the size
/// that it cuts the file off at.
constexpr size_t MaxStatusPlugins = 32;
constexpr size_t MaxStatusSize = 4095;

/// Whether plugin-status.txt lists every plugin that the bootstrap started.
/// At either limit some may be missing.
inline bool isCompletePluginStatus(const char* text, size_t size) {
    size_t lines = 0;
    for (size_t index = 0; index < size; index++) lines += text[index] == '\n';
    return size < MaxStatusSize && lines < MaxStatusPlugins;
}

/// Reads the next "<name>: running..." line of plugin-status.txt, which the
/// bootstrap writes in the order it started the plugins. Lines of plugins
/// that were not started are skipped. Returns false at the end.
inline bool nextStartedPlugin(const char** cursor, const char* end, char* name, size_t capacity) {
    constexpr char Mark[] = ": running";
    constexpr size_t MarkLength = sizeof(Mark) - 1;
    while (*cursor < end) {
        const char* line = *cursor;
        const char* line_end = line;
        while (line_end < end && *line_end != '\n') line_end++;
        *cursor = line_end < end ? line_end + 1 : end;
        for (const char* mark = line; mark + MarkLength <= line_end; mark++) {
            if (std::memcmp(mark, Mark, MarkLength)) continue;
            const size_t length = static_cast<size_t>(mark - line);
            if (!length || length >= capacity) break;
            std::memcpy(name, line, length);
            name[length] = '\0';
            return true;
        }
    }
    return false;
}

} // namespace ounce
