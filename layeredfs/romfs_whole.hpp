// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) The ranges of a "whole RomFS" view: see README.md, "Whole RomFS".
#pragma once

#include <cstddef>
#include <cstdint>

#include "resident_package.hpp"

namespace LayeredFs {

/// Counts, or writes when output is not null, the ranges that map [start, end)
/// of a view to the whole image (whole_size bytes, read from the SD file
/// whole_path). Inside the image a byte comes from the same offset. Past its
/// end (alignment padding between the files a composition appends, or the tail
/// kept when the installed RomFS is larger than the image) it comes from the
/// image's start, in chunks no longer than the image: those bytes belong to no
/// file, so what they hold does not matter, and every SD read stays inside the
/// file. whole_size must not be zero.
std::size_t mapToWholeImage(std::uint64_t start, std::uint64_t end,
                            std::uint64_t whole_size, const char* whole_path,
                            OverlayRangeSpec* output);

/// Counts, or writes when output is not null, every range of a whole-RomFS
/// view: a composition's ranges in order (composed_count of them, sorted and
/// apart, as RomfsComposition gives them, already named by their files), each
/// one that would read the installed RomFS (no bytes, file or directory)
/// pointed at the whole image at its original offset, and every gap before,
/// between and after them mapped to the whole image by mapToWholeImage. The
/// ranges then cover [0, virtual_size) with no gap, so no byte of the view is
/// read from the installed RomFS. composed may be null when composed_count is
/// zero: the view is then the image alone.
std::size_t wholeRomfsRanges(const OverlayRangeSpec* composed,
                             std::size_t composed_count,
                             std::uint64_t virtual_size,
                             std::uint64_t whole_size, const char* whole_path,
                             OverlayRangeSpec* output);

} // namespace LayeredFs
