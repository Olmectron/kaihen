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
// A plugin's toolbox.json, as HEN and the bootstrap read it.
#include <cstddef>
#include <cstdint>

namespace ounce {

/// Settings from a plugin's optional toolbox.json. Missing keys and keys with
/// the wrong type keep their defaults. A file that is not a single JSON
/// object, or is larger than MaxToolboxSize, uses all defaults.
/// Whether a plugin starts at boot is not one of them: that is the user's
/// flags/manual.flag (plugin_folder.cpp), which a plugin update that replaces
/// toolbox.json can't undo.
struct PluginToolbox {
    /// Marks a static module for sysmodule managers. Parsed, but not used by
    /// kaiHEN.
    bool requires_reboot = false;
    /// Lower values start first. Ties are ordered by name.
    int32_t load_priority = 50;
};

constexpr size_t MaxToolboxSize = 1024;

namespace toolbox {

struct Cursor {
    const char* at;
    const char* end;
};

inline void skipSpace(Cursor& cursor) {
    while (cursor.at < cursor.end &&
           (*cursor.at == ' ' || *cursor.at == '\t' || *cursor.at == '\n' || *cursor.at == '\r'))
        cursor.at++;
}

inline bool take(Cursor& cursor, char c) {
    skipSpace(cursor);
    if (cursor.at == cursor.end || *cursor.at != c) return false;
    cursor.at++;
    return true;
}

/// Reads a string and returns its raw text. Escape sequences are not
/// decoded; none of the keys kaiHEN reads contain them.
inline bool readString(Cursor& cursor, const char** out, size_t* length) {
    if (!take(cursor, '"')) return false;
    const char* start = cursor.at;
    while (cursor.at < cursor.end) {
        const char c = *cursor.at;
        if (c == '"') {
            *out = start;
            *length = static_cast<size_t>(cursor.at - start);
            cursor.at++;
            return true;
        }
        if (static_cast<unsigned char>(c) < 0x20) return false;
        if (c == '\\' && cursor.end - cursor.at < 2) return false;
        cursor.at += c == '\\' ? 2 : 1;
    }
    return false;
}

inline bool isWordChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        c == '+' || c == '-' || c == '.';
}

/// Reads a bare token: a number, true, false or null.
inline bool readWord(Cursor& cursor, const char** out, size_t* length) {
    skipSpace(cursor);
    const char* start = cursor.at;
    while (cursor.at < cursor.end && isWordChar(*cursor.at)) cursor.at++;
    *out = start;
    *length = static_cast<size_t>(cursor.at - start);
    return *length != 0;
}

/// Skips a nested object or array.
inline bool skipNested(Cursor& cursor) {
    uint32_t depth = 0;
    while (cursor.at < cursor.end) {
        const char c = *cursor.at;
        if (c == '"') {
            const char* text;
            size_t length;
            if (!readString(cursor, &text, &length)) return false;
            continue;
        }
        cursor.at++;
        if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            if (--depth == 0) return true;
        }
    }
    return false;
}

inline bool sameText(const char* text, size_t length, const char* expected) {
    size_t index = 0;
    while (index < length && expected[index] && text[index] == expected[index]) index++;
    return index == length && !expected[index];
}

inline bool readBool(const char* word, size_t length, bool* out) {
    if (sameText(word, length, "true")) {
        *out = true;
        return true;
    }
    if (sameText(word, length, "false")) {
        *out = false;
        return true;
    }
    return false;
}

/// Parses an integer, clamped to the int32_t range.
inline bool readInteger(const char* word, size_t length, int32_t* out) {
    const bool negative = length && word[0] == '-';
    size_t index = negative ? 1 : 0;
    if (index == length) return false;
    int64_t value = 0;
    for (; index < length; index++) {
        if (word[index] < '0' || word[index] > '9') return false;
        if (value <= 0x7FFFFFFF) value = value * 10 + (word[index] - '0');
    }
    if (value > 0x7FFFFFFF) value = 0x7FFFFFFF;
    *out = static_cast<int32_t>(negative ? -value : value);
    return true;
}

} // namespace toolbox

/// Parses toolbox.json into *out. On malformed input, returns false and
/// leaves *out at the defaults.
inline bool parsePluginToolbox(const char* text, size_t size, PluginToolbox* out) {
    using namespace toolbox;
    *out = {};
    PluginToolbox read;
    Cursor cursor = {text, text + size};
    // Skip a UTF-8 byte order mark, which some Windows editors add.
    if (size >= 3 && sameText(text, 3, "\xEF\xBB\xBF")) cursor.at += 3;
    if (!take(cursor, '{')) return false;
    if (!take(cursor, '}')) {
        for (;;) {
            const char* key;
            size_t key_length;
            if (!readString(cursor, &key, &key_length) || !take(cursor, ':')) return false;
            skipSpace(cursor);
            if (cursor.at == cursor.end) return false;
            if (*cursor.at == '"') {
                const char* value;
                size_t length;
                if (!readString(cursor, &value, &length)) return false;
            } else if (*cursor.at == '{' || *cursor.at == '[') {
                if (!skipNested(cursor)) return false;
            } else {
                const char* word;
                size_t length;
                if (!readWord(cursor, &word, &length)) return false;
                if (sameText(key, key_length, "requires_reboot"))
                    readBool(word, length, &read.requires_reboot);
                else if (sameText(key, key_length, "load_priority"))
                    readInteger(word, length, &read.load_priority);
            }
            if (take(cursor, '}')) break;
            if (!take(cursor, ',')) return false;
        }
    }
    skipSpace(cursor);
    if (cursor.at != cursor.end) return false;
    *out = read;
    return true;
}

} // namespace ounce
