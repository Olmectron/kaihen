// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) The ranges of a "whole RomFS" view: see README.md, "Whole RomFS".
#include "romfs_whole.hpp"

namespace LayeredFs {

std::size_t mapToWholeImage(std::uint64_t start, std::uint64_t end,
                            std::uint64_t whole_size, const char* whole_path,
                            OverlayRangeSpec* output) {
    std::size_t count = 0;
    if (!whole_size) return 0;
    while (start < end) {
        const bool inside = start < whole_size;
        const std::uint64_t limit = inside ? whole_size : start + whole_size;
        const std::uint64_t stop = end < limit ? end : limit;
        if (output) {
            OverlayRangeSpec& range = output[count];
            range = {};
            range.offset = start;
            range.size = static_cast<std::size_t>(stop - start);
            range.directory = whole_path;
            range.file_offset = inside ? start : 0;
        }
        count++;
        start = stop;
    }
    return count;
}

std::size_t wholeRomfsRanges(const OverlayRangeSpec* composed,
                             std::size_t composed_count,
                             std::uint64_t virtual_size,
                             std::uint64_t whole_size, const char* whole_path,
                             OverlayRangeSpec* output) {
    std::size_t count = 0;
    std::uint64_t cursor = 0;
    for (std::size_t index = 0; index < composed_count; index++) {
        const OverlayRangeSpec& range = composed[index];
        if (range.offset > cursor)
            count += mapToWholeImage(cursor, range.offset, whole_size,
                                     whole_path,
                                     output ? output + count : nullptr);
        if (output) {
            OverlayRangeSpec& copy = output[count];
            copy = range;
            if (!copy.bytes && !copy.file_object && !copy.directory) {
                copy.directory = whole_path;
                copy.file_offset = copy.original_offset;
                copy.original_offset = 0;
            }
        }
        count++;
        cursor = range.offset + range.size;
    }
    if (virtual_size > cursor)
        count += mapToWholeImage(cursor, virtual_size, whole_size, whole_path,
                                 output ? output + count : nullptr);
    return count;
}

} // namespace LayeredFs
