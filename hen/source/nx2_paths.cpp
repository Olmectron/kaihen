// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) See nx2_paths.hpp.
#include "nx2_paths.hpp"

#include <cstring>

#include "layeredfs_service_catalog.hpp"

namespace Nx2Paths {
namespace {

Config g_config;
/// Large enough for a few dozen paths; a longer file is read up to here.
constexpr size_t MaxFileSize = 8192;
char g_text[MaxFileSize + 1];

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }

/// The trimmed [begin, end) of a line part.
void trim(const char*& begin, const char*& end) {
    while (begin < end && isSpace(*begin)) begin++;
    while (end > begin && isSpace(end[-1])) end--;
}

bool equals(const char* begin, const char* end, const char* word) {
    const size_t length = std::strlen(word);
    if (static_cast<size_t>(end - begin) != length) return false;
    for (size_t i = 0; i < length; i++) {
        char c = begin[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != word[i]) return false;
    }
    return true;
}

/// "a.b.c.d" or "a.b.c.d:port" with a private address (HEN reads from the
/// local network only).
bool parseHost(const char* begin, const char* end, u32* address, u16* port) {
    u32 number[5] = {0, 0, 0, 0, 28380};
    size_t count = 0;
    bool in_number = false;
    for (const char* c = begin; c < end; c++) {
        if (*c >= '0' && *c <= '9') {
            if (!in_number) {
                if (count == 5) return false;
                number[count++] = 0;
                in_number = true;
            }
            number[count - 1] = number[count - 1] * 10 + static_cast<u32>(*c - '0');
            if (number[count - 1] > 65535) return false;
        } else {
            // a dot between the address's numbers, a colon before the port
            if (!in_number || *c != (count < 4 ? '.' : ':') || count == 5) return false;
            in_number = false;
        }
    }
    if (!in_number || count < 4) return false;
    const u32 a = number[0], b = number[1];
    if (a > 255 || b > 255 || number[2] > 255 || number[3] > 255 || !number[4]) return false;
    if (!(a == 10 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31))) return false;
    *address = a << 24 | b << 16 | number[2] << 8 | number[3];
    *port = static_cast<u16>(number[4]);
    return true;
}

/// Copies an SD path: "sdmc:" dropped, it must then start with '/', and
/// "//", "/./" and "/../" are refused.
bool copyPath(const char* begin, const char* end,
              char (&output)[LayeredFs::SdTreePathCapacity], bool* net = nullptr) {
    if (end - begin >= 5 && equals(begin, begin + 5, "sdmc:")) begin += 5;
    // (nx2 fork, experimental) "usb:/..." is a file on a USB drive, kept
    // with its prefix: only the image reads it (usb_image.hpp). With net,
    // "net:/..." is a file on a PC, kept as "usb:/..." too (the resident
    // knows one name for an image that HEN serves) and told in *net.
    size_t prefix = 0;
    if (net) *net = false;
    if (end - begin >= 4 && equals(begin, begin + 4, "usb:")) {
        prefix = 4;
    } else if (net && end - begin >= 4 && equals(begin, begin + 4, "net:")) {
        prefix = 4;
        *net = true;
    }
    const size_t length = static_cast<size_t>(end - begin);
    if (length <= prefix || begin[prefix] != '/' || length >= sizeof(output))
        return false;
    if (prefix) std::memcpy(output, "usb:", 4);
    for (size_t i = prefix; i < length; i++) {
        const char c = begin[i];
        if (c == '\\' || c == ':' || c == '\0') return false;
        if (c == '/' && i + 1 < length && begin[i + 1] == '/') return false;
        if (c == '/' && i + 1 < length && begin[i + 1] == '.') {
            const char next = i + 2 < length ? begin[i + 2] : '/';
            if (next == '/' ||
                (next == '.' && (i + 3 >= length || begin[i + 3] == '/')))
                return false;
        }
    }
    std::memcpy(output + prefix, begin + prefix, length - prefix);
    // A folder named with a trailing '/' is taken without it.
    size_t used = length;
    while (used > 1 && output[used - 1] == '/') used--;
    output[used] = '\0';
    return true;
}

} // namespace

void parse(const char* text, size_t size, Config* config) {
    enum class Section { None, Romfs, Saves, Other } section = Section::None;
    const char* at = text;
    const char* const stop = text + size;
    while (at < stop) {
        const char* line_end = at;
        while (line_end < stop && *line_end != '\n') line_end++;
        const char* begin = at;
        const char* end = line_end;
        at = line_end < stop ? line_end + 1 : stop;
        // A comment runs to the end of the line; paths can't hold ';' or '#'.
        for (const char* c = begin; c < end; c++) {
            if (*c == ';' || *c == '#') {
                end = c;
                break;
            }
        }
        trim(begin, end);
        if (begin == end) continue;
        if (*begin == '[') {
            if (end[-1] != ']') {
                config->ignored++;
                section = Section::Other;
                continue;
            }
            const char* name = begin + 1;
            const char* name_end = end - 1;
            trim(name, name_end);
            section = equals(name, name_end, "romfs") ? Section::Romfs
                : equals(name, name_end, "saves")     ? Section::Saves
                                                      : Section::Other;
            continue;
        }
        const char* equal = begin;
        while (equal < end && *equal != '=') equal++;
        if (equal == end) {
            config->ignored++;
            continue;
        }
        const char* key = begin;
        const char* key_end = equal;
        const char* value = equal + 1;
        const char* value_end = end;
        trim(key, key_end);
        trim(value, value_end);

        bool understood = false;
        if (section == Section::Romfs) {
            if (equals(key, key_end, "image")) {
                understood = copyPath(value, value_end, config->image,
                                      &config->image_net);
            } else if (equals(key, key_end, "net_host")) {
                // (experimental) the PC that serves image = net:/...
                understood = parseHost(value, value_end, &config->net_address,
                                       &config->net_port);
            } else if (equals(key, key_end, "layer")) {
                understood = copyPath(value, value_end, config->layer);
            } else if (equals(key, key_end, "replace")) {
                understood = value_end - value == 1 &&
                             (*value == '0' || *value == '1');
                if (understood) config->replace = *value == '1';
            } else if (equals(key, key_end, "usb_urb") ||
                       equals(key, key_end, "usb_urbs")) {
                // (experimental) a decimal number
                u32 number = 0;
                understood = value < value_end && value_end - value <= 6;
                for (const char* c = value; understood && c < value_end; c++) {
                    if (*c < '0' || *c > '9') understood = false;
                    else number = number * 10 + static_cast<u32>(*c - '0');
                }
                if (understood) {
                    if (key_end - key == 7) config->usb_urb = number;
                    else config->usb_urbs = number;
                }
            } else if (equals(key, key_end, "dir")) {
                understood = config->dir_count < MaxDirs &&
                    copyPath(value, value_end,
                             config->dirs[config->dir_count]);
                if (understood) config->dir_count++;
            }
        } else if (section == Section::Saves) {
            if (equals(key, key_end, "dir"))
                understood = copyPath(value, value_end, config->saves);
        } else if (section == Section::Other) {
            understood = true; // another tool's section
        }
        if (!understood) config->ignored++;
    }
}

void load(FsFileSystem* sd, u64 program_id) {
    g_config = {};
    g_config.program_id = program_id;
    char path[LayeredFs::SdTreePathCapacity] = {};
    // ".../<id>/romfs" -> ".../<id>/nx2.ini"
    if (!sd || !formatLayeredFsRomfsRoot(program_id, path)) return;
    const size_t length = std::strlen(path);
    constexpr char Name[] = "nx2.ini";
    if (length < 5 || length - 5 + sizeof(Name) > sizeof(path)) return;
    std::memcpy(path + length - 5, Name, sizeof(Name));

    FsFile file = {};
    if (R_FAILED(fsFsOpenFile(sd, path, FsOpenMode_Read, &file))) return;
    u64 read = 0;
    const Result result =
        fsFileRead(&file, 0, g_text, MaxFileSize, FsReadOption_None, &read);
    fsFileClose(&file);
    if (R_FAILED(result) || read > MaxFileSize) return;
    g_text[read] = '\0';
    g_config.present = true;
    parse(g_text, static_cast<size_t>(read), &g_config);
}

const Config* forTitle(u64 program_id) {
    return g_config.present && g_config.program_id == program_id
        ? &g_config : nullptr;
}

const Config& last() { return g_config; }

} // namespace Nx2Paths
