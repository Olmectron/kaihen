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

#include "codefs_mount.hpp"

#include <cassert>
#include <cstring>
#include <string>
#include <vector>

using namespace LayeredFs;

namespace {

int native_fs = 1;
int sd_fs = 2;
uint8_t policy[0x100] = {};
/// The main.npdm in the exefs folder, when not empty.
std::vector<uint8_t> loose_policy;
constexpr char LoosePolicyPath[] =
    "/kaihen/contents/0400000000016000/exefs/main.npdm";
bool loose_folder_exists = true;
bool patch_folder_exists = false;
char observed_loose_path[CodeFsModPathCapacity] = {};

struct FakeDirectory {
    const CodeFsFileSpec* files;
    size_t count;
    size_t cursor;
    bool open;
    bool directories;
};

const CodeFsFileSpec native_files[] = {
    {"main", 100}, {"main.npdm", sizeof(policy)}, {"sdk", 300},
};
const CodeFsFileSpec default_loose_files[] = {
    {"main", 200}, {"main.npdm", 99}, {"extra", 400},
};
const CodeFsFileSpec* loose_files = default_loose_files;
size_t loose_file_count = 3;
/// A PFS0 at the title's exefs.nsp, when not empty.
std::vector<uint8_t> package;
constexpr char PackagePath[] = "/kaihen/contents/0400000000016000/exefs.nsp";
FakeDirectory native_directory = {};
FakeDirectory loose_directory = {};
const CodeFsFileSpec patch_sets[] = {{"first", 0}};
const CodeFsFileSpec patch_files[] = {{"12ab.ips", 16}};
FakeDirectory patch_root = {};
FakeDirectory patch_set = {};

/// nx-hbloader on SD, when present.
bool loader_exists = true;
int loader_file = 3;
constexpr int64_t LoaderSize = 0x12000;
/// kaiHEN's attach module on SD, when present.
bool module_exists = true;
int module_file = 4;
constexpr int64_t ModuleSize = 0x1000;
/// The files of the modules' folders on SD, by path: a module's size, or another file's text.
struct PluginFile {
    std::string path;
    int64_t size;
    std::vector<uint8_t> text;
};
std::vector<PluginFile> plugin_files;
FakeDirectory plugin_directory = {};
std::vector<CodeFsFileSpec> plugin_listing;
/// A module whose file is not an NSO.
constexpr char BrokenModule[] = "/SaltySD/plugins/broken.nso";

bool isModulePath(const char* path) {
    return std::strncmp(path, "/SaltySD/", 9) == 0 || std::strncmp(path, "/kaihen/plugins/", 16) == 0;
}

std::vector<uint8_t> textBytes(const char* text) {
    return {text, text + std::strlen(text)};
}

/// kaiHEN's creport on SD, when present.
bool creport_exists = true;
int creport_file = 6;
constexpr int64_t CreportSize = 0x8000;

/// The native policy, nx-hbloader, the attach module, kaiHEN's creport, the
/// loose policy or the package on SD.
uint32_t openFile(void* fs, CodeFsFileOutput* out, const char* path,
                  uint32_t mode) {
    assert(mode == 1);
    if (fs == &native_fs) {
        assert(std::strcmp(path, "/main.npdm") == 0);
        *out->value = policy;
        return 0;
    }
    if (fs == &sd_fs && std::strcmp(path, HomebrewLoaderPath) == 0) {
        if (!loader_exists) return 0x202;
        *out->value = &loader_file;
        return 0;
    }
    if (fs == &sd_fs && std::strcmp(path, AttachModulePath) == 0) {
        if (!module_exists) return 0x202;
        *out->value = &module_file;
        return 0;
    }
    if (fs == &sd_fs && std::strcmp(path, CreportPath) == 0) {
        if (!creport_exists) return 0x202;
        *out->value = &creport_file;
        return 0;
    }
    assert(fs == &sd_fs);
    if (isModulePath(path)) {
        for (auto& file : plugin_files) {
            if (file.path == path) {
                *out->value = &file;
                return 0;
            }
        }
        return 0x202;
    }
    if (std::strcmp(path, LoosePolicyPath) == 0) {
        if (loose_policy.empty()) return 0x202;
        *out->value = &loose_policy;
        return 0;
    }
    // Another title's package, as a Switch 1 ID's folder has, is absent.
    if (std::strcmp(path, PackagePath) != 0 || package.empty()) return 0x202;
    *out->value = &package;
    return 0;
}

/// The plugin's file that an open file is, or null.
const PluginFile* openPlugin(void* file) {
    for (auto& plugin : plugin_files)
        if (file == &plugin) return &plugin;
    return nullptr;
}

const uint8_t* fileBytes(void* file, size_t* length) {
    if (file == policy) {
        *length = sizeof(policy);
        return policy;
    }
    if (const PluginFile* plugin = openPlugin(file)) {
        *length = plugin->text.size();
        return plugin->text.data();
    }
    assert(file == &package || file == &loose_policy);
    const auto& bytes = *static_cast<std::vector<uint8_t>*>(file);
    *length = bytes.size();
    return bytes.data();
}

uint32_t readFile(void* file, uint64_t* count, int64_t offset,
                  const CodeFsFileBuffer* buffer, int64_t size, uint32_t) {
    assert(offset >= 0 && size >= 0);
    const PluginFile* plugin = openPlugin(file);
    if (file == &module_file || (plugin && plugin->text.empty())) {
        assert(offset == 0 && size == 4);
        const bool broken = plugin && plugin->path == BrokenModule;
        std::memcpy(buffer->data, broken ? "NRO0" : "NSO0", 4);
        *count = 4;
        return 0;
    }
    size_t length = 0;
    const uint8_t* bytes = fileBytes(file, &length);
    if (static_cast<uint64_t>(offset) + size > length) return 1;
    std::memcpy(buffer->data, bytes + offset, size);
    *count = size;
    return 0;
}

uint32_t sizeFile(void* file, int64_t* out) {
    if (file == &loader_file) {
        *out = LoaderSize;
        return 0;
    }
    if (file == &module_file) {
        *out = ModuleSize;
        return 0;
    }
    const PluginFile* plugin = openPlugin(file);
    if (plugin && plugin->text.empty()) {
        *out = plugin->size;
        return 0;
    }
    if (file == &creport_file) {
        *out = CreportSize;
        return 0;
    }
    size_t length = 0;
    fileBytes(file, &length);
    *out = length;
    return 0;
}

void releaseFile(void* file) {
    if (file == &loader_file || file == &module_file || file == &creport_file ||
        openPlugin(file)) return;
    size_t length = 0;
    fileBytes(file, &length);
}

/// A PFS0 holding the named members, each size bytes long.
std::vector<uint8_t> buildPackage(const std::vector<CodeFsFileSpec>& members) {
    std::vector<char> strings;
    std::vector<uint8_t> bytes(0x10 + members.size() * 0x18);
    const uint32_t magic = 0x30534650;
    const uint32_t count = static_cast<uint32_t>(members.size());
    std::memcpy(bytes.data(), &magic, 4);
    std::memcpy(bytes.data() + 4, &count, 4);
    uint64_t data_offset = 0;
    for (size_t index = 0; index < members.size(); index++) {
        const uint32_t string_offset = static_cast<uint32_t>(strings.size());
        strings.insert(strings.end(), members[index].name,
                       members[index].name + std::strlen(members[index].name) + 1);
        uint8_t* entry = bytes.data() + 0x10 + index * 0x18;
        std::memcpy(entry, &data_offset, 8);
        std::memcpy(entry + 8, &members[index].size, 8);
        std::memcpy(entry + 0x10, &string_offset, 4);
        data_offset += members[index].size;
    }
    const uint32_t string_size = static_cast<uint32_t>(strings.size());
    std::memcpy(bytes.data() + 8, &string_size, 4);
    bytes.insert(bytes.end(), strings.begin(), strings.end());
    bytes.resize(bytes.size() + data_offset, 0xee);
    return bytes;
}

uint32_t openDirectory(void* fs, CodeFsDirectoryOutput* out,
                       const char* path, uint32_t mode) {
    FakeDirectory* directory = nullptr;
    if (fs == &sd_fs && isModulePath(path)) {
        // Only files: the games' own folders are not among them.
        assert(mode == 2);
        const std::string prefix = std::string(path) + "/";
        plugin_listing.clear();
        for (const auto& file : plugin_files) {
            if (file.path.compare(0, prefix.size(), prefix) == 0 &&
                file.path.find('/', prefix.size()) == std::string::npos)
                plugin_listing.push_back({file.path.c_str() + prefix.size(),
                                          static_cast<uint64_t>(file.size)});
        }
        if (plugin_listing.empty()) return 0x202;
        plugin_directory = {plugin_listing.data(), plugin_listing.size(), 0, true, false};
        *out->value = &plugin_directory;
        return 0;
    }
    assert(mode == 3);
    if (fs == &native_fs) {
        assert(std::strcmp(path, "/") == 0);
        directory = &native_directory;
        *directory = {native_files, 3, 0, true, false};
    } else {
        assert(fs == &sd_fs);
        // Patches and mods are read only from kaiHEN's own SD folders.
        assert(std::strncmp(path, "/kaihen/", 8) == 0);
        if (std::strcmp(path, "/kaihen/exefs_patches") == 0 &&
            patch_folder_exists) {
            directory = &patch_root;
            *directory = {patch_sets, 1, 0, true, true};
        } else if (std::strcmp(path, "/kaihen/exefs_patches/first") == 0 &&
                   patch_folder_exists) {
            directory = &patch_set;
            *directory = {patch_files, 1, 0, true, false};
        } else if (std::strcmp(path, "/kaihen/exefs_patches") == 0) {
            return 0x202;
        } else {
            std::strcpy(observed_loose_path, path);
            if (!loose_folder_exists) return 0x202;
            directory = &loose_directory;
            *directory = {loose_files, loose_file_count, 0, true, false};
        }
    }
    *out->value = directory;
    return 0;
}

uint32_t readDirectory(void* object, uint64_t* count,
                       const CodeFsDirectoryBuffer* buffer) {
    auto* directory = static_cast<FakeDirectory*>(object);
    assert(directory->open && buffer->capacity >= sizeof(CodeFsDirectoryEntry));
    *count = 0;
    if (directory->cursor == directory->count) return 0;
    auto* entry = static_cast<CodeFsDirectoryEntry*>(buffer->data);
    *entry = {};
    const CodeFsFileSpec& file = directory->files[directory->cursor++];
    std::strcpy(entry->name, file.name);
    entry->type = directory->directories ? 0 : 1;
    entry->file_size = file.size;
    *count = 1;
    return 0;
}

void releaseDirectory(void* object) {
    auto* directory = static_cast<FakeDirectory*>(object);
    assert(directory->open);
    directory->open = false;
}

/// kaiHEN's attach module: a 64-bit game gets a view with it even
/// without mods, in the first subsdk slot after the mod's modules.
void testAttachModule(const CodeFsFileMethods& file_methods,
                      const CodeFsDirectoryMethods& directory_methods,
                      uint64_t program_id) {
    static CodeFsMountWorkspace workspace;
    loose_folder_exists = false;
    patch_folder_exists = false;
    package.clear();
    policy[0xc] = 1;
    std::memcpy(policy + 0x90, &program_id, sizeof(program_id));

    auto result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                     directory_methods, &workspace, true);
    assert(result.status == CodeFsMountStatus::Ready && workspace.view_count == 4);
    const auto* module = findCodeFsViewEntry(workspace.view, workspace.view_count,
                                             "/subsdk0");
    assert(module && module->source == CodeFsSource::Module && module->size == ModuleSize);
    assert(workspace.module_count == 1 &&
           std::strcmp(workspace.module_paths[0], AttachModulePath) == 0);
    assert(findCodeFsViewEntry(workspace.view, workspace.view_count, "/main")->source ==
           CodeFsSource::Native);

    // Without the setting, without the file, or for a 32-bit game, a game
    // without mods keeps its native CodeFS.
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace, false);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    module_exists = false;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace, true);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    module_exists = true;
    policy[0xc] = 0;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace, true);
    assert(result.status == CodeFsMountStatus::NativeOnly && !workspace.module_count);
    policy[0xc] = 1;

    // A Switch 1 game, which runs with its 01 ID, gets it too.
    const uint64_t switch1_id = 0x0100000000016001ull;
    std::memcpy(policy + 0x90, &switch1_id, sizeof(switch1_id));
    result = prepareCodeFsMount(&native_fs, &sd_fs, switch1_id, file_methods,
                                directory_methods, &workspace, true);
    assert(result.status == CodeFsMountStatus::Ready && workspace.view_count == 4);
    assert(workspace.module_count == 1 &&
           std::strcmp(workspace.module_paths[0], AttachModulePath) == 0);
    policy[0xc] = 0;
    result = prepareCodeFsMount(&native_fs, &sd_fs, switch1_id, file_methods,
                                directory_methods, &workspace, true);
    assert(result.status == CodeFsMountStatus::NativeOnly && !workspace.module_count);
    policy[0xc] = 1;
    std::memcpy(policy + 0x90, &program_id, sizeof(program_id));

    // With a mod's module, kaiHEN's takes the next slot.
    const CodeFsFileSpec mod_module[] = {{"subsdk9", 500}};
    loose_folder_exists = true;
    loose_files = mod_module;
    loose_file_count = 1;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace, true);
    assert(result.status == CodeFsMountStatus::Ready && workspace.view_count == 5);
    const auto* mod = findCodeFsViewEntry(workspace.view, workspace.view_count, "/subsdk0");
    assert(mod && mod->source == CodeFsSource::Loose && mod->size == 500);
    module = findCodeFsViewEntry(workspace.view, workspace.view_count, "/subsdk1");
    assert(module && module->source == CodeFsSource::Module);
}

/// The modules of the folders that plugins asked for: a game gets them after
/// kaiHEN's, each folder's core.nso first.
void testPluginModules(const CodeFsFileMethods& file_methods,
                      const CodeFsDirectoryMethods& directory_methods,
                      uint64_t program_id) {
    static CodeFsMountWorkspace workspace;
    static CodeFsModuleFolders folders = {};
    loose_folder_exists = false;
    policy[0xc] = 1;
    std::memcpy(policy + 0x90, &program_id, sizeof(program_id));
    const auto prepare = [&](uint64_t id, bool add_module) {
        std::memcpy(policy + 0x90, &id, sizeof(id));
        return prepareCodeFsMount(&native_fs, &sd_fs, id, file_methods, directory_methods,
                                  &workspace, add_module, &folders).status;
    };
    const auto isModule = [&](const char* name, uint64_t size, const std::string& path) {
        const auto* entry = findCodeFsViewEntry(workspace.view, workspace.view_count, name);
        return entry && entry->source == CodeFsSource::Module && entry->size == size &&
               workspace.module_paths[entry->source_index] == path;
    };

    // The core, then plugins/ by name, then the game's own folder. Left out:
    // hidden files, other files, a file that is not an NSO, another game's
    // folder, a name that is too long, and SaltyNX's own files.
    const std::string salty = "/SaltySD/";
    const std::string long_name(80, 'l');
    const std::string too_long(200, 't');
    plugin_files = {
        {salty + "saltynx_core.elf", 0x9000, {}}, {salty + "core.nso", 0x2000, {}},
        {salty + "plugins/stats.nso", 0x3000, {}}, {salty + "plugins/._stats.nso", 0x1000, {}},
        {salty + "plugins/stats.elf", 0x1000, {}}, {BrokenModule, 0x1000, {}},
        {salty + "plugins/Cheats.NSO", 0x4000, {}}, {salty + "plugins/" + too_long + ".nso", 0x1000, {}},
        {salty + "plugins/" + long_name + ".nso", 0x5000, {}},
        {salty + "plugins/0400000000016000/game.nso", 0x6000, {}},
        {salty + "plugins/0400000000017000/other.nso", 0x1000, {}},
        {"/kaihen/plugins/quiet/core.nso", 0x1000, {}},
    };
    // Without a folder, kaiHEN's module alone.
    assert(prepare(program_id, true) == CodeFsMountStatus::Ready && workspace.module_count == 1);
    folders.count = 1;
    std::strcpy(folders.paths[0], "/SaltySD");
    assert(prepare(program_id, true) == CodeFsMountStatus::Ready);
    assert(workspace.module_count == 6 && workspace.view_count == 9);
    assert(isModule("/subsdk0", ModuleSize, AttachModulePath));
    assert(isModule("/subsdk1", 0x2000, salty + "core.nso"));
    assert(isModule("/subsdk2", 0x4000, salty + "plugins/Cheats.NSO"));
    assert(isModule("/subsdk3", 0x5000, salty + "plugins/" + long_name + ".nso"));
    assert(isModule("/subsdk4", 0x3000, salty + "plugins/stats.nso"));
    assert(isModule("/subsdk5", 0x6000, salty + "plugins/0400000000016000/game.nso"));

    // A Switch 1 game gets them too; a second folder's come after.
    folders.count = 2;
    std::strcpy(folders.paths[1], "/kaihen/plugins/quiet");
    assert(prepare(0x0100000000016001ull, true) == CodeFsMountStatus::Ready);
    assert(workspace.module_count == 6 &&
           isModule("/subsdk5", 0x1000, "/kaihen/plugins/quiet/core.nso"));
    folders.count = 1;

    // They load without kaiHEN's module too, but not without the setting or
    // in a 32-bit game.
    module_exists = false;
    assert(prepare(program_id, true) == CodeFsMountStatus::Ready);
    assert(workspace.module_count == 5 && isModule("/subsdk0", 0x2000, salty + "core.nso"));
    module_exists = true;
    assert(prepare(program_id, false) == CodeFsMountStatus::NativeOnly);
    policy[0xc] = 0;
    assert(prepare(program_id, true) == CodeFsMountStatus::NativeOnly && !workspace.module_count);
    policy[0xc] = 1;

    // exceptions.txt: the core alone, or nothing. Longer than one piece, with
    // notes, Windows line ends and no line end at its end.
    const auto modulesWith = [&](const std::string& text) {
        plugin_files.push_back({salty + "exceptions.txt", 0, textBytes(text.c_str())});
        assert(prepare(program_id, true) == CodeFsMountStatus::Ready);
        plugin_files.pop_back();
        return workspace.module_count;
    };
    std::string others = "\xEF\xBB\xBF" "0100000000001000 Another\r\nX0100000000002000\r\n# 0400000000016000\r\n";
    while (others.size() < 3000) others += "X01000000000030FF A game\r\n";
    assert(modulesWith(others) == 6);
    assert(modulesWith(others + "0400000000016000 This one") == 2);
    assert(isModule("/subsdk1", 0x2000, salty + "core.nso"));
    assert(modulesWith(others + "x0400000000016ABC\n") == 1);
    assert(modulesWith("0400000000016000\nX0400000000016000\n") == 1);
    assert(modulesWith("X0400000000016000\n0400000000016000\n") == 1);
    assert(modulesWith("040000000001600\nXX0400000000016000\n 0400000000016000\n") == 6);

    // More than the free slots: the last ones are left out, and the mod keeps
    // its own.
    plugin_files = {{salty + "core.nso", 0x2000, {}}};
    for (int index = 0; index < 12; index++)
        plugin_files.push_back({salty + "plugins/plugin" + static_cast<char>('a' + index) + ".nso",
                                0x1000, {}});
    const CodeFsFileSpec mod_module[] = {{"subsdk9", 500}};
    loose_folder_exists = true;
    loose_files = mod_module;
    loose_file_count = 1;
    assert(prepare(program_id, true) == CodeFsMountStatus::Ready);
    assert(workspace.module_count == 9 && workspace.view_count == 13);
    assert(findCodeFsViewEntry(workspace.view, workspace.view_count, "/subsdk0")->source ==
           CodeFsSource::Loose);
    assert(isModule("/subsdk1", ModuleSize, AttachModulePath));
    assert(isModule("/subsdk2", 0x2000, salty + "core.nso"));
    assert(isModule("/subsdk9", 0x1000, salty + "plugins/pluging.nso"));
    plugin_files.clear();
}

/// creport is a system program. Its exefs folder is named after its whole
/// program ID, and its view does not get the attach module.
void testSystemProgram(const CodeFsFileMethods& file_methods,
                       const CodeFsDirectoryMethods& directory_methods) {
    static CodeFsMountWorkspace workspace;
    const uint64_t creport = 0x0400000000000036ull;
    const CodeFsFileSpec rtld[] = {{"rtld", 0x3000}};
    loose_folder_exists = true;
    patch_folder_exists = false;
    loose_files = rtld;
    loose_file_count = 1;
    package.clear();
    policy[0xc] = 1;
    std::memcpy(policy + 0x90, &creport, sizeof(creport));

    const auto result = prepareCodeFsMount(&native_fs, &sd_fs, creport,
                                           file_methods, directory_methods,
                                           &workspace, true);
    assert(result.status == CodeFsMountStatus::Ready);
    assert(std::strcmp(observed_loose_path,
                       "/kaihen/contents/0400000000000036/exefs") == 0);
    assert(workspace.view_count == 4 && !workspace.module_count);
    const auto* entry = findCodeFsViewEntry(workspace.view, workspace.view_count,
                                            "/rtld");
    assert(entry && entry->source == CodeFsSource::Loose && entry->size == 0x3000);
    assert(!findCodeFsViewEntry(workspace.view, workspace.view_count, "/subsdk0"));
}

/// kaiHEN's creport: creport's view gets it as its rtld even without mods. A
/// mod's own rtld takes its place.
void testCreport(const CodeFsFileMethods& file_methods,
                 const CodeFsDirectoryMethods& directory_methods) {
    static CodeFsMountWorkspace workspace;
    loose_folder_exists = false;
    patch_folder_exists = false;
    package.clear();
    std::memcpy(policy + 0x90, &CreportProgramId, sizeof(CreportProgramId));

    auto result = prepareCodeFsMount(&native_fs, &sd_fs, CreportProgramId,
                                     file_methods, directory_methods,
                                     &workspace, false, nullptr, true);
    assert(result.status == CodeFsMountStatus::Ready && workspace.view_count == 4);
    const auto* rtld = findCodeFsViewEntry(workspace.view, workspace.view_count,
                                           "/rtld");
    assert(rtld && rtld->source == CodeFsSource::Module &&
           rtld->size == CreportSize);
    assert(std::strcmp(workspace.module_paths[0], CreportPath) == 0);

    const CodeFsFileSpec mod_rtld[] = {{"rtld", 0x3000}};
    loose_folder_exists = true;
    loose_files = mod_rtld;
    loose_file_count = 1;
    result = prepareCodeFsMount(&native_fs, &sd_fs, CreportProgramId,
                                file_methods, directory_methods, &workspace,
                                false, nullptr, true);
    assert(result.status == CodeFsMountStatus::Ready && workspace.view_count == 4);
    rtld = findCodeFsViewEntry(workspace.view, workspace.view_count, "/rtld");
    assert(rtld && rtld->source == CodeFsSource::Loose && !workspace.module_count);

    // Without the setting or the file, creport keeps its native CodeFS.
    // Another system program never gets kaiHEN's creport.
    loose_folder_exists = false;
    result = prepareCodeFsMount(&native_fs, &sd_fs, CreportProgramId,
                                file_methods, directory_methods, &workspace,
                                false, nullptr, false);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    creport_exists = false;
    result = prepareCodeFsMount(&native_fs, &sd_fs, CreportProgramId,
                                file_methods, directory_methods, &workspace,
                                false, nullptr, true);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    creport_exists = true;
    const uint64_t applet = 0x010000000000100dull;
    std::memcpy(policy + 0x90, &applet, sizeof(applet));
    result = prepareCodeFsMount(&native_fs, &sd_fs, applet, file_methods,
                                directory_methods, &workspace, false, nullptr, true);
    assert(result.status == CodeFsMountStatus::NativeOnly);
}

} // namespace

int main() {
    std::memcpy(policy, "META", 4);
    policy[0x70] = 0x80;
    std::memcpy(policy + 0x80, "ACI0", 4);
    const uint64_t program_id = 0x0400000000016001ull;
    std::memcpy(policy + 0x90, &program_id, sizeof(program_id));
    const CodeFsFileMethods file_methods = {
        openFile, readFile, sizeFile, releaseFile,
    };
    const CodeFsDirectoryMethods directory_methods = {
        openDirectory, readDirectory, releaseDirectory,
    };
    static CodeFsMountWorkspace workspace;

    auto result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                     directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::Ready);
    assert(workspace.program_id == program_id);
    assert(std::strcmp(observed_loose_path,
                       "/kaihen/contents/0400000000016000/exefs") == 0);
    assert(workspace.view_count == 4 && workspace.loose_count == 3 &&
           workspace.native_count == 3);
    const CodeFsViewEntry* main = findCodeFsViewEntry(
        workspace.view, workspace.view_count, "/main");
    const CodeFsViewEntry* npdm = findCodeFsViewEntry(
        workspace.view, workspace.view_count, "/main.npdm");
    const auto* extra = findCodeFsViewEntry(workspace.view,
                                            workspace.view_count, "/extra");
    assert(main && main->size == 200 && main->source == CodeFsSource::Loose &&
           main->source_index == 0);
    assert(npdm && npdm->size == sizeof(policy) &&
           npdm->source == CodeFsSource::Native);
    assert(extra && extra->size == 400 &&
           extra->source == CodeFsSource::Loose && extra->source_index == 2);
    assert(!native_directory.open && !loose_directory.open);
    assert(!workspace.has_package);

    // A main.npdm in the exefs folder is used when its ACID and ACI0 are
    // the game's own.
    policy[0x74] = 0x20;
    policy[0x78] = 0xa0;
    policy[0x7c] = 0x60;
    std::memset(policy + 0xa0, 0x5a, 0x60);
    loose_policy.assign(0x140, 0);
    std::memcpy(loose_policy.data(), policy, 0x80);
    loose_policy[0x0e] = 0x7f;
    loose_policy[0x70] = 0xe0;
    loose_policy[0x78] = 0x80;
    std::memcpy(loose_policy.data() + 0x80, policy + 0xa0, 0x60);
    std::memcpy(loose_policy.data() + 0xe0, policy + 0x80, 0x20);
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::Ready);
    npdm = findCodeFsViewEntry(workspace.view, workspace.view_count,
                               "/main.npdm");
    assert(npdm && npdm->size == 99 && npdm->source == CodeFsSource::Loose &&
           npdm->source_index == 1);

    loose_policy[0x85] ^= 1;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    npdm = findCodeFsViewEntry(workspace.view, workspace.view_count,
                               "/main.npdm");
    assert(result.status == CodeFsMountStatus::Ready && npdm &&
           npdm->source == CodeFsSource::Native);
    loose_policy[0x85] ^= 1;

    // Neither with another program ID, nor with any other byte of ACI0.
    for (const size_t changed : {size_t{0xf0}, size_t{0xff}}) {
        loose_policy[changed] ^= 1;
        result = prepareCodeFsMount(&native_fs, &sd_fs, program_id,
                                    file_methods, directory_methods,
                                    &workspace);
        npdm = findCodeFsViewEntry(workspace.view, workspace.view_count,
                                   "/main.npdm");
        assert(result.status == CodeFsMountStatus::Ready && npdm &&
               npdm->source == CodeFsSource::Native);
        loose_policy[changed] ^= 1;
    }
    loose_policy.clear();

    // A stub hides a native module.
    const CodeFsFileSpec stubbed[] = {{"sdk.stub", 0}};
    loose_files = stubbed;
    loose_file_count = 1;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::Ready);
    assert(workspace.view_count == 2 &&
           !findCodeFsViewEntry(workspace.view, workspace.view_count, "/sdk"));

    // A package replaces the native files but the policy; loose files and
    // stubs still apply over it.
    package = buildPackage({{"main", 500}, {"main.npdm", 8}, {"subsdk9", 60},
                            {"subsdk8", 30}});
    const CodeFsFileSpec over_package[] = {{"main", 210}, {"subsdk8.stub", 0}};
    loose_files = over_package;
    loose_file_count = 2;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::Ready);
    assert(workspace.has_package && workspace.package_count == 4 &&
           std::strcmp(workspace.package_path, PackagePath) == 0);
    assert(workspace.view_count == 3);
    main = findCodeFsViewEntry(workspace.view, workspace.view_count, "/main");
    assert(main && main->source == CodeFsSource::Loose && main->size == 210);
    // The package's subsdk9 takes the first free module slot, subsdk0; its
    // member keeps its own name.
    const auto* module = findCodeFsViewEntry(workspace.view,
                                             workspace.view_count, "/subsdk0");
    assert(module && module->source == CodeFsSource::Package &&
           module->size == 60);
    const CodeFsPackageFile& member =
        workspace.package_files[module->source_index];
    assert(std::strcmp(member.name, "subsdk9") == 0 && member.size == 60);
    assert(!findCodeFsViewEntry(workspace.view, workspace.view_count,
                                "/subsdk9"));
    npdm = findCodeFsViewEntry(workspace.view, workspace.view_count,
                               "/main.npdm");
    assert(npdm && npdm->source == CodeFsSource::Native);
    assert(!findCodeFsViewEntry(workspace.view, workspace.view_count, "/sdk"));
    assert(!findCodeFsViewEntry(workspace.view, workspace.view_count,
                                "/subsdk8"));

    // A package alone is enough for a view.
    loose_folder_exists = false;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::Ready);
    assert(workspace.view_count == 4);
    package.clear();
    loose_folder_exists = true;
    loose_files = default_loose_files;
    loose_file_count = 3;

    loose_folder_exists = false;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    assert(result.scan.fs_result == 0x202);
    assert(result.identity_status == CodeFsIdentityStatus::NotChecked);
    assert(workspace.view_count == 0);
    assert(workspace.native_count == 0);

    patch_folder_exists = true;
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::Ready);
    assert(workspace.patch_count == 1 && workspace.loose_count == 0);
    assert(std::strcmp(workspace.patches[0].path,
                       "/kaihen/exefs_patches/first/12ab.ips") == 0);
    assert(workspace.patches[0].size == 16);
    assert(workspace.view_count == 3);
    assert(!patch_root.open && !patch_set.open);

    patch_folder_exists = false;
    loose_folder_exists = true;
    const uint64_t other_native_id = 0x0400000000017001ull;
    std::memcpy(policy + 0x90, &other_native_id, sizeof(other_native_id));
    result = prepareCodeFsMount(&native_fs, &sd_fs, program_id, file_methods,
                                directory_methods, &workspace);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    assert(result.identity_status ==
           CodeFsIdentityStatus::RequestedProgramMismatch);
    assert(workspace.view_count == 0);

    // An R launch of a 64-bit Switch 1 game: the native ExeFS with
    // nx-hbloader as rtld, and none of the game's mods.
    const uint64_t switch1_id = 0x010056b015fe8000ull;
    std::memcpy(policy + 0x90, &switch1_id, sizeof(switch1_id));
    policy[0xc] = 1;
    loose_folder_exists = true;
    result = prepareCodeFsHomebrewMount(&native_fs, &sd_fs, switch1_id,
                                        file_methods, directory_methods,
                                        &workspace);
    assert(result.status == CodeFsMountStatus::Ready);
    assert(workspace.program_id == switch1_id);
    assert(std::strcmp(workspace.rtld_path, HomebrewLoaderPath) == 0);
    assert(workspace.view_count == 4 && workspace.native_count == 3);
    assert(workspace.loose_count == 0 && workspace.patch_count == 0 &&
           !workspace.has_package);
    const CodeFsViewEntry* rtld = findCodeFsViewEntry(
        workspace.view, workspace.view_count, "/rtld");
    assert(rtld && rtld->size == LoaderSize &&
           rtld->source == CodeFsSource::Loose);
    const CodeFsViewEntry* native_main = findCodeFsViewEntry(
        workspace.view, workspace.view_count, "/main");
    assert(native_main && native_main->source == CodeFsSource::Native &&
           native_main->size == 100);

    // A 32-bit game cannot run nx-hbloader: it starts normally.
    policy[0xc] = 0;
    result = prepareCodeFsHomebrewMount(&native_fs, &sd_fs, switch1_id,
                                        file_methods, directory_methods,
                                        &workspace);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    assert(workspace.view_count == 0 && workspace.rtld_path[0] == '\0');

    // Without nx-hbloader on SD the game starts normally too.
    policy[0xc] = 1;
    loader_exists = false;
    result = prepareCodeFsHomebrewMount(&native_fs, &sd_fs, switch1_id,
                                        file_methods, directory_methods,
                                        &workspace);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    assert(workspace.view_count == 0);

    // The policy must name the program being mounted.
    loader_exists = true;
    result = prepareCodeFsHomebrewMount(&native_fs, &sd_fs, program_id,
                                        file_methods, directory_methods,
                                        &workspace);
    assert(result.status == CodeFsMountStatus::NativeOnly);
    assert(result.identity_status ==
           CodeFsIdentityStatus::RequestedProgramMismatch);

    testAttachModule(file_methods, directory_methods, program_id);
    testPluginModules(file_methods, directory_methods, program_id);
    testSystemProgram(file_methods, directory_methods);
    testCreport(file_methods, directory_methods);
}
