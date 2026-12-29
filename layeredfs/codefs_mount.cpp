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

#include "signed_policy.hpp"

#include "program_id.hpp"

namespace LayeredFs {
namespace {

constexpr char Hex[] = "0123456789abcdef";
constexpr char PathPrefix[] = "/kaihen/contents/";
constexpr char PathSuffix[] = "/exefs";
constexpr char PatchRoot[] = "/kaihen/exefs_patches";

struct PatchVisitorContext {
    CodeFsMountWorkspace* workspace;
};

bool isPatchName(const char* relative_path) {
    if (!relative_path || relative_path[0] != '/') return false;
    const char* filename = nullptr;
    for (const char* cursor = relative_path + 1; *cursor; cursor++) {
        if (*cursor == '/') {
            if (filename) return false;
            filename = cursor + 1;
        }
    }
    if (!filename || filename == relative_path + 1) return false;

    size_t length = 0;
    while (length <= 70 && filename[length]) length++;
    size_t extension = 0;
    if (length >= 6 && filename[length - 6] == '.' &&
        filename[length - 5] == 'i' && filename[length - 4] == 'p' &&
        filename[length - 3] == 's' && filename[length - 2] == '3' &&
        filename[length - 1] == '2') extension = 6;
    else if (length >= 4 && filename[length - 4] == '.' &&
             filename[length - 3] == 'i' && filename[length - 2] == 'p' &&
             filename[length - 1] == 's') extension = 4;
    const size_t digits = length - extension;
    if (!extension || digits < 2 || digits > 64 || (digits & 1))
        return false;
    for (size_t index = 0; index < digits; index++) {
        const char ch = filename[index];
        if (!((ch >= '0' && ch <= '9') ||
              (ch >= 'a' && ch <= 'f') ||
              (ch >= 'A' && ch <= 'F'))) return false;
    }
    return true;
}

bool recordPatch(void* context, const char* full_path,
                 const char* relative_path, uint64_t size) {
    if (!isPatchName(relative_path)) return true;
    auto& workspace = *static_cast<PatchVisitorContext*>(context)->workspace;
    if (workspace.patch_count == CodeFsMaxPatches) return false;
    CodeFsPatchFile& patch = workspace.patches[workspace.patch_count];
    size_t index = 0;
    while (index < sizeof(patch.path) && full_path[index]) {
        patch.path[index] = full_path[index];
        index++;
    }
    if (index == sizeof(patch.path)) return false;
    patch.path[index] = '\0';
    patch.size = size;
    workspace.patch_count++;
    return true;
}

void scanPatchRoot(void* sd_filesystem,
                   const CodeFsDirectoryMethods& methods,
                   CodeFsMountWorkspace* workspace) {
    PatchVisitorContext visitor = {workspace};
    const SdTreeScanResult scan = scanSdTree(
        sd_filesystem, PatchRoot, methods, &workspace->directory_entry,
        workspace->patch_scan_path, CodeFsMaxPatches * 4,
        recordPatch, &visitor);
    // A missing patch root is ordinary. A malformed or unreadable root
    // contributes no patches; the native CodeFS remains available.
    if (scan.status != SdTreeScanStatus::Success) workspace->patch_count = 0;
}

/// Writes the ID that a program's folders on SD have, "0400000000016000", and
/// a terminating zero. A game's is its program ID with the last three digits
/// cleared, as contentsFolderId in storage_bindings.cpp has it. A system
/// program's is its whole program ID.
void formatFolderId(char* out, uint64_t program_id) {
    const uint64_t base_id = isApplicationProgramId(program_id)
        ? program_id & ~0xfffull : program_id;
    for (int shift = 60; shift >= 0; shift -= 4) *out++ = Hex[(base_id >> shift) & 0xf];
    *out = '\0';
}

bool formatLoosePath(char (&path)[CodeFsModPathCapacity], uint64_t program_id) {
    if (!isCodeFsProgramId(program_id)) return false;
    size_t position = 0;
    for (size_t index = 0; PathPrefix[index]; index++) {
        path[position++] = PathPrefix[index];
    }
    formatFolderId(path + position, program_id);
    position += 16;
    for (size_t index = 0; PathSuffix[index]; index++) {
        path[position++] = PathSuffix[index];
    }
    path[position] = '\0';
    return true;
}

void makeSpecs(const CodeFsScannedFile* files, size_t count,
               CodeFsFileSpec* specs) {
    for (size_t index = 0; index < count; index++) {
        specs[index] = {files[index].name, files[index].size};
    }
}

/// The package path: the exefs folder's path followed by ".nsp".
bool formatPackagePath(const char (&loose_path)[CodeFsModPathCapacity],
                       char (&path)[CodeFsModPathCapacity]) {
    constexpr char Suffix[] = ".nsp";
    size_t position = 0;
    for (; loose_path[position]; position++) {
        path[position] = loose_path[position];
    }
    if (position + sizeof(Suffix) > CodeFsModPathCapacity) return false;
    for (size_t index = 0; index < sizeof(Suffix); index++) {
        path[position + index] = Suffix[index];
    }
    return true;
}

/// Splits the exefs folder's files into loose files and stubs. A stub's name
/// is cut in place to the name it hides ("subsdk9.stub" to "subsdk9").
void splitStubs(CodeFsMountWorkspace* workspace, size_t* loose_count,
                size_t* stub_count) {
    constexpr char Suffix[] = ".stub";
    constexpr size_t SuffixLength = sizeof(Suffix) - 1;
    *loose_count = 0;
    *stub_count = 0;
    for (size_t index = 0; index < workspace->loose_count; index++) {
        CodeFsScannedFile& file = workspace->loose_files[index];
        size_t length = 0;
        while (file.name[length]) length++;
        bool stub = length > SuffixLength;
        for (size_t position = 0; stub && position < SuffixLength; position++) {
            stub = file.name[length - SuffixLength + position] ==
                   Suffix[position];
        }
        if (stub) {
            file.name[length - SuffixLength] = '\0';
            workspace->stub_names[(*stub_count)++] = file.name;
        } else {
            workspace->loose_specs[(*loose_count)++] = {file.name, file.size};
        }
    }
}

/// True when the exefs folder has a main.npdm with the native ACID and ACI0.
bool hasLoosePolicy(void* native_filesystem, void* sd_filesystem,
                    const CodeFsFileMethods& methods,
                    const CodeFsMountWorkspace* workspace,
                    size_t loose_count) {
    constexpr char Name[] = "main.npdm";
    bool found = false;
    for (size_t index = 0; index < loose_count && !found; index++) {
        const char* name = workspace->loose_specs[index].name;
        size_t position = 0;
        while (position < sizeof(Name) && name[position] == Name[position] &&
               name[position])
            position++;
        found = position == sizeof(Name) - 1 && !name[position];
    }
    if (!found) return false;
    char path[CodeFsModPathCapacity + sizeof(Name) + 1];
    size_t used = 0;
    for (; used < CodeFsModPathCapacity - 1 && workspace->loose_path[used];
         used++)
        path[used] = workspace->loose_path[used];
    path[used++] = '/';
    for (size_t index = 0; index < sizeof(Name); index++)
        path[used++] = Name[index];
    return sameSignedCodeFsPolicy(native_filesystem, sd_filesystem, path,
                                  methods);
}

void makePackageSpecs(CodeFsMountWorkspace* workspace) {
    for (size_t index = 0; index < workspace->package_count; index++) {
        const CodeFsPackageFile& file = workspace->package_files[index];
        workspace->package_specs[index] = {file.name, file.size};
    }
}

void resetWorkspace(CodeFsMountWorkspace* workspace) {
    workspace->view_count = 0;
    workspace->loose_count = 0;
    workspace->package_count = 0;
    workspace->has_package = false;
    workspace->patch_count = 0;
    workspace->native_count = 0;
    workspace->program_id = 0;
    workspace->rtld_path[0] = '\0';
    workspace->module_count = 0;
}

/// The size of a file on SD, or false when it cannot be opened.
bool sdFileSize(void* sd_filesystem, const CodeFsFileMethods& methods,
                const char* path, uint64_t* size) {
    void* file = nullptr;
    CodeFsFileOutput output = {&file};
    if (methods.open(sd_filesystem, &output, path, 1) || !file)
        return false;
    int64_t signed_size = 0;
    const bool sized = !methods.get_size(file, &signed_size) && signed_size > 0;
    methods.release(file);
    *size = static_cast<uint64_t>(signed_size);
    return sized;
}

/// Lists a module on SD for the view, if the file is an NSO: Loader fails the
/// game's launch on anything else.
void listModule(void* sd_filesystem, const CodeFsFileMethods& methods,
                CodeFsMountWorkspace* workspace) {
    const size_t index = workspace->module_count;
    void* file = nullptr;
    CodeFsFileOutput output = {&file};
    if (methods.open(sd_filesystem, &output, workspace->module_paths[index], 1) || !file)
        return;
    constexpr uint32_t NsoMagic = 0x304f534e; // "NSO0"
    uint32_t magic = 0;
    uint64_t count = 0;
    int64_t size = 0;
    const CodeFsFileBuffer buffer = {&magic, sizeof(magic)};
    if (!methods.get_size(file, &size) && size > 0x100 &&
        !methods.read(file, &count, 0, &buffer, sizeof(magic), 0) &&
        count == sizeof(magic) && magic == NsoMagic) {
        workspace->module_sizes[index] = static_cast<uint64_t>(size);
        workspace->module_count = index + 1;
    }
    methods.release(file);
}

/// Joins the parts to path. False when it does not fit.
template <size_t Count>
bool joinPath(char (&path)[CodeFsModulePathCapacity], const char* const (&parts)[Count]) {
    size_t used = 0;
    for (const char* part : parts) {
        for (; *part; part++) {
            if (used == CodeFsModulePathCapacity - 1) return false;
            path[used++] = *part;
        }
    }
    path[used] = '\0';
    return true;
}

/// What a folder's exceptions.txt says of a game.
enum class ModuleException {
    None,
    NoPlugins, ///< Only core.nso.
    NoModules,
};

/// Finds a game's lines in an exceptions.txt, which is read in pieces.
class ExceptionReader {
  public:
    explicit ExceptionReader(uint64_t program_id) : base_id_(program_id & ~0xfffull) {}

    ModuleException result() const { return result_; }

    void take(char c) {
        if (c == '\n' || c == '\r') {
            id_ = 0;
            digits_ = 0;
            has_x_ = false;
            ignored_ = false;
            return;
        }
        if (ignored_) return;
        const uint8_t byte = static_cast<uint8_t>(c);
        if (!digits_ && !has_x_) {
            if (c == 'X' || c == 'x') {
                has_x_ = true;
                return;
            }
            if (byte == 0xef || byte == 0xbb || byte == 0xbf) return; // a byte order mark
        }
        uint32_t digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a') + 10;
        else if (c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A') + 10;
        else {
            ignored_ = true;
            return;
        }
        id_ = id_ << 4 | digit;
        if (++digits_ < 16) return;
        ignored_ = true; // the rest of the line is the user's own note
        if ((id_ & ~0xfffull) != base_id_) return;
        if (has_x_) result_ = ModuleException::NoModules;
        else if (result_ == ModuleException::None) result_ = ModuleException::NoPlugins;
    }

  private:
    uint64_t base_id_;
    uint64_t id_ = 0;
    uint32_t digits_ = 0;
    bool has_x_ = false;
    bool ignored_ = false;
    ModuleException result_ = ModuleException::None;
};

/// A file that is missing or can't be read leaves no game out.
ModuleException readModuleException(void* sd_filesystem, const CodeFsFileMethods& methods,
                                    const char* path, uint64_t program_id,
                                    char (&text)[CodeFsTextCapacity]) {
    void* file = nullptr;
    CodeFsFileOutput output = {&file};
    if (methods.open(sd_filesystem, &output, path, 1) || !file)
        return ModuleException::None;
    ExceptionReader reader(program_id);
    const CodeFsFileBuffer buffer = {text, sizeof(text)};
    int64_t size = 0;
    if (methods.get_size(file, &size)) size = 0;
    for (int64_t offset = 0; offset < size;) {
        const int64_t wanted = size - offset < static_cast<int64_t>(sizeof(text))
            ? size - offset : static_cast<int64_t>(sizeof(text));
        uint64_t count = 0;
        if (methods.read(file, &count, offset, &buffer, wanted, 0) ||
            !count || count > static_cast<uint64_t>(wanted)) break;
        for (uint64_t index = 0; index < count; index++) reader.take(text[index]);
        offset += static_cast<int64_t>(count);
    }
    methods.release(file);
    return reader.result();
}

bool nameBefore(const char* left, const char* right) {
    while (*left && *left == *right) left++, right++;
    return static_cast<uint8_t>(*left) < static_cast<uint8_t>(*right);
}

/// Whether a file of a plugins/ folder is a module: <name>.nso, and
/// not a hidden file such as macOS's.
bool isModuleName(const char* name) {
    size_t length = 0;
    while (name[length]) length++;
    return name[0] != '.' && length > 4 && name[length - 4] == '.' &&
           (name[length - 3] | 0x20) == 'n' && (name[length - 2] | 0x20) == 's' &&
           (name[length - 1] | 0x20) == 'o';
}

/// Lists the modules in <folder>/plugins<subfolder> by name. Uses native_files,
/// which the native scan fills later.
void listPluginFolder(void* sd_filesystem, const CodeFsFileMethods& file_methods,
                      const CodeFsDirectoryMethods& directory_methods,
                      CodeFsMountWorkspace* workspace, const char* folder,
                      const char* subfolder) {
    if (workspace->module_count == CodeFsMaxModules ||
        !joinPath(workspace->module_paths[workspace->module_count],
                  {folder, "/plugins", subfolder}))
        return;
    CodeFsScannedFile* const files = workspace->native_files;
    size_t count = 0;
    scanCodeFsDirectory(sd_filesystem, workspace->module_paths[workspace->module_count],
                        directory_methods, &workspace->directory_entry, files,
                        CodeFsMaxFiles, &count, true);
    const char* last = "";
    while (workspace->module_count < CodeFsMaxModules) {
        const char* next = nullptr;
        for (size_t index = 0; index < count; index++) {
            const char* const name = files[index].name;
            if (isModuleName(name) && nameBefore(last, name) &&
                (!next || nameBefore(name, next)))
                next = name;
        }
        if (!next) return;
        last = next;
        if (joinPath(workspace->module_paths[workspace->module_count],
                     {folder, "/plugins", subfolder, "/", next}))
            listModule(sd_filesystem, file_methods, workspace);
    }
}

/// Lists kaiHEN's attach module, then those of the folders.
void listModules(void* sd_filesystem, const CodeFsFileMethods& file_methods,
                 const CodeFsDirectoryMethods& directory_methods,
                 CodeFsMountWorkspace* workspace, const CodeFsModuleFolders* folders,
                 uint64_t program_id) {
    for (size_t index = 0; index < sizeof(AttachModulePath); index++)
        workspace->module_paths[0][index] = AttachModulePath[index];
    listModule(sd_filesystem, file_methods, workspace);

    char game_folder[18] = {'/'};
    formatFolderId(game_folder + 1, program_id);
    for (size_t index = 0; folders && index < folders->count &&
         index < CodeFsMaxModuleFolders; index++) {
        const char* const folder = folders->paths[index];
        if (workspace->module_count == CodeFsMaxModules) return;
        char (&path)[CodeFsModulePathCapacity] =
            workspace->module_paths[workspace->module_count];
        if (!joinPath(path, {folder, "/exceptions.txt"})) continue;
        const ModuleException exception = readModuleException(
            sd_filesystem, file_methods, path, program_id, workspace->text);
        if (exception == ModuleException::NoModules) continue;
        if (joinPath(path, {folder, "/core.nso"}))
            listModule(sd_filesystem, file_methods, workspace);
        if (exception == ModuleException::NoPlugins) continue;
        listPluginFolder(sd_filesystem, file_methods, directory_methods, workspace, folder, "");
        listPluginFolder(sd_filesystem, file_methods, directory_methods, workspace, folder,
                         game_folder);
    }
}

} // namespace

CodeFsMountResult prepareCodeFsHomebrewMount(
    void* native_filesystem, void* sd_filesystem,
    uint64_t requested_program_id, const CodeFsFileMethods& file_methods,
    const CodeFsDirectoryMethods& directory_methods,
    CodeFsMountWorkspace* workspace) {
    const CodeFsScanResult no_scan = {CodeFsScanStatus::InvalidInput, 0};
    if (!native_filesystem || !sd_filesystem || !workspace) {
        return {CodeFsMountStatus::InvalidInput,
                CodeFsIdentityStatus::InvalidInput, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    resetWorkspace(workspace);

    const CodeFsIdentityResult identity = readCodeFsIdentity(
        native_filesystem, file_methods);
    if (identity.status != CodeFsIdentityStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    if (identity.program_id != requested_program_id) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::RequestedProgramMismatch, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    uint64_t loader_size = 0;
    if (!identity.is_64bit ||
        !sdFileSize(sd_filesystem, file_methods, HomebrewLoaderPath, &loader_size)) {
        return {CodeFsMountStatus::NativeOnly, identity.status, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    workspace->program_id = identity.program_id;

    size_t native_count = 0;
    const CodeFsScanResult native_scan = scanCodeFsDirectory(
        native_filesystem, "/", directory_methods,
        &workspace->directory_entry, workspace->native_files,
        CodeFsMaxFiles, &native_count);
    if (native_scan.status != CodeFsScanStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                CodeFsViewResult::InvalidInput};
    }

    // One loose file, rtld, opened from rtld_path (codefs_runtime.cpp).
    workspace->loose_specs[0] = {"rtld", loader_size};
    size_t position = 0;
    for (; HomebrewLoaderPath[position]; position++)
        workspace->rtld_path[position] = HomebrewLoaderPath[position];
    workspace->rtld_path[position] = '\0';
    makeSpecs(workspace->native_files, native_count, workspace->native_specs);
    const CodeFsViewSources sources = {
        workspace->native_specs, native_count,
        nullptr, 0, false,
        workspace->loose_specs, 1,
        nullptr, 0,
    };
    size_t view_count = 0;
    const CodeFsViewResult view_result = buildCodeFsView(
        sources, workspace->view, CodeFsMaxFiles, &view_count);
    if (view_result != CodeFsViewResult::Success) {
        workspace->rtld_path[0] = '\0';
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                view_result};
    }
    workspace->native_count = native_count;
    workspace->view_count = view_count;
    return {CodeFsMountStatus::Ready, identity.status, native_scan,
            view_result};
}

CodeFsMountResult prepareCodeFsMount(void* native_filesystem,
                                     void* sd_filesystem,
                                     uint64_t requested_program_id,
                                     const CodeFsFileMethods& file_methods,
                                     const CodeFsDirectoryMethods& directory_methods,
                                     CodeFsMountWorkspace* workspace,
                                     bool add_module,
                                     const CodeFsModuleFolders* folders,
                                     bool serve_creport) {
    const CodeFsScanResult no_scan = {CodeFsScanStatus::InvalidInput, 0};
    if (!native_filesystem || !sd_filesystem || !workspace) {
        return {CodeFsMountStatus::InvalidInput,
                CodeFsIdentityStatus::InvalidInput, no_scan,
                CodeFsViewResult::InvalidInput};
    }

    resetWorkspace(workspace);
    if (!formatLoosePath(workspace->loose_path, requested_program_id) ||
        !formatPackagePath(workspace->loose_path, workspace->package_path)) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::NotChecked, no_scan,
                CodeFsViewResult::InvalidInput};
    }

    // The requested ID is only a path candidate. We read the signed policy
    // and compare its ID before publishing any replacement.
    scanPatchRoot(sd_filesystem, directory_methods, workspace);
    size_t loose_count = 0;
    const CodeFsScanResult loose_scan = scanCodeFsDirectory(
        sd_filesystem, workspace->loose_path, directory_methods,
        &workspace->directory_entry, workspace->loose_files,
        CodeFsMaxFiles, &loose_count);
    if (loose_scan.status != CodeFsScanStatus::Success) loose_count = 0;
    // A malformed package is ignored, as an absent one is.
    size_t package_count = 0;
    workspace->has_package = readCodeFsPackage(
        sd_filesystem, workspace->package_path, file_methods,
        workspace->package_files, CodeFsMaxFiles, &package_count) ==
        CodeFsPackageStatus::Success;
    const bool has_mods = loose_count || workspace->has_package || workspace->patch_count;
    // Only games get modules, not the system programs that also have a view.
    if (add_module && isApplicationProgramId(requested_program_id))
        listModules(sd_filesystem, file_methods, directory_methods, workspace,
                    folders, requested_program_id);
    uint64_t rtld_size = 0;
    const bool rtld = serve_creport &&
        requested_program_id == CreportProgramId &&
        sdFileSize(sd_filesystem, file_methods, CreportPath, &rtld_size);
    if (!has_mods && !workspace->module_count && !rtld) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::NotChecked, loose_scan,
                CodeFsViewResult::InvalidInput};
    }

    const CodeFsIdentityResult identity = readCodeFsIdentity(
        native_filesystem, file_methods);
    if (identity.status != CodeFsIdentityStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, loose_scan,
                CodeFsViewResult::InvalidInput};
    }
    if (identity.program_id != requested_program_id) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::RequestedProgramMismatch,
                loose_scan, CodeFsViewResult::InvalidInput};
    }
    workspace->program_id = identity.program_id;

    size_t native_count = 0;
    const CodeFsScanResult native_scan = scanCodeFsDirectory(
        native_filesystem, "/", directory_methods,
        &workspace->directory_entry, workspace->native_files,
        CodeFsMaxFiles, &native_count);
    if (native_scan.status != CodeFsScanStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                CodeFsViewResult::InvalidInput};
    }

    workspace->loose_count = loose_count;
    workspace->package_count = workspace->has_package ? package_count : 0;
    size_t loose_file_count = 0;
    size_t stub_count = 0;
    splitStubs(workspace, &loose_file_count, &stub_count);
    makePackageSpecs(workspace);
    makeSpecs(workspace->native_files, native_count, workspace->native_specs);
    const CodeFsViewSources sources = {
        workspace->native_specs, native_count,
        workspace->package_specs, workspace->package_count,
        workspace->has_package,
        workspace->loose_specs, loose_file_count,
        workspace->stub_names, stub_count,
        hasLoosePolicy(native_filesystem, sd_filesystem, file_methods,
                       workspace, loose_file_count),
    };
    size_t view_count = 0;
    const CodeFsViewResult view_result = buildCodeFsView(
        sources, workspace->view, CodeFsMaxFiles, &view_count);
    if (view_result != CodeFsViewResult::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                view_result};
    }

    // The modules are 64-bit code: a 32-bit game keeps its own modules.
    if (!identity.is_64bit) workspace->module_count = 0;
    size_t added = 0;
    while (added < workspace->module_count &&
           addCodeFsModule(workspace->view, CodeFsMaxFiles, &view_count,
                           workspace->module_sizes[added],
                           static_cast<uint32_t>(added)))
        added++;
    workspace->module_count = added;
    // kaiHEN's creport is creport's rtld unless a mod brings its own.
    const bool rtld_added = rtld && view_count < CodeFsMaxFiles &&
        !findCodeFsViewEntry(workspace->view, view_count, "/rtld");
    if (rtld_added) {
        CodeFsViewEntry& entry = workspace->view[view_count++];
        constexpr char Name[] = "rtld";
        for (size_t index = 0; index < sizeof(Name); index++)
            entry.name[index] = Name[index];
        entry.size = rtld_size;
        entry.source = CodeFsSource::Module;
        entry.source_index = 0;
        // creport is not a game, so its rtld is its only module.
        for (size_t index = 0; index < sizeof(CreportPath); index++)
            workspace->module_paths[0][index] = CreportPath[index];
        workspace->module_count = 1;
    } else if (!added && !has_mods) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                view_result};
    }

    workspace->native_count = native_count;
    workspace->view_count = view_count;
    return {CodeFsMountStatus::Ready, identity.status, native_scan,
            view_result};
}

} // namespace LayeredFs
