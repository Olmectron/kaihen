// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) Host check of a whole-RomFS view (README.md, "Whole RomFS").
//
//   romfs-whole-test <whole.bin> <layer.bin|-> <installed size> <view.bin>
//                    [<RomFS path>=<host file> ...]
//
// Composes the second image and the loose files over the whole image as HEN
// does (hen/source/layeredfs_snapshot.cpp, buildWholeSnapshot): the same
// inputs as gatherInputs, the same renaming as nameRangeFiles, and the ranges
// of wholeRomfsRanges. It then checks what the resident would need of them:
// sorted, apart and covering the whole view; none left to read the installed
// RomFS; every one inside the file it reads. Last, it reads every byte of the
// view from its ranges into <view.bin>, which romfs_whole_test.py lists and
// compares file by file with what it laid.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "romfs_compose.hpp"
#include "romfs_list.hpp"
#include "romfs_whole.hpp"

namespace {

using Bytes = std::vector<std::uint8_t>;

bool load(const char* path, Bytes* out) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    out->resize(static_cast<std::size_t>(size));
    const bool ok = !size ||
        std::fread(out->data(), 1, out->size(), file) == out->size();
    std::fclose(file);
    return ok;
}

int readBytes(void* context, std::uint64_t offset, void* output,
              std::size_t size) {
    const Bytes& bytes = *static_cast<const Bytes*>(context);
    if (offset > bytes.size() || size > bytes.size() - offset) return 1;
    std::memcpy(output, bytes.data() + offset, size);
    return 0;
}

struct Listed {
    std::string path;
    std::uint64_t offset;
    std::uint64_t size;
};

bool visit(void* context, const char* path, std::uint64_t offset,
           std::uint64_t size) {
    static_cast<std::vector<Listed>*>(context)->push_back({path, offset, size});
    return true;
}

struct Loose {
    std::string path;
    Bytes bytes;
};

int fail(const char* what, std::size_t index = 0) {
    std::fprintf(stderr, "FAIL: %s (range %zu)\n", what, index);
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: %s <whole.bin> <layer.bin|-> "
                     "<installed size> <view.bin> [path=file ...]\n", argv[0]);
        return 2;
    }
    Bytes whole, layer;
    if (!load(argv[1], &whole) || whole.empty()) return fail("whole image");
    const bool has_layer = std::strcmp(argv[2], "-") != 0;
    if (has_layer && !load(argv[2], &layer)) return fail("layer image");
    const std::uint64_t installed = std::strtoull(argv[3], nullptr, 0);
    std::vector<Loose> loose;
    for (int index = 5; index < argc; index++) {
        const char* split = std::strchr(argv[index], '=');
        if (!split) return fail("loose argument");
        Loose file = {std::string(argv[index],
                                  static_cast<std::size_t>(split - argv[index])),
                      {}};
        if (!load(split + 1, &file.bytes)) return fail("loose file");
        loose.push_back(std::move(file));
    }

    // The second image's files, as romfs_list gives them to HEN's catalog.
    std::vector<Listed> listed;
    if (has_layer) {
        const RomfsReader reader = {&layer, layer.size(), readBytes};
        const LayeredFs::RomfsListResult result =
            LayeredFs::listRomfsFiles(reader, visit, &listed);
        if (result.status != LayeredFs::RomfsListStatus::Success)
            return fail("listing the layer");
    }

    // The inputs, as gatherInputs makes them: the loose files (each its index
    // plus one), then each layer file that no loose file shadows (the layer's
    // identifier, after every loose one).
    const std::uint64_t layer_source = loose.size() + 1;
    std::vector<LayeredFs::ComposeInput> inputs;
    for (std::size_t index = 0; index < loose.size(); index++)
        inputs.push_back({loose[index].path.c_str(), loose[index].bytes.size(),
                          loose[index].bytes.empty() ? 0 : index + 1});
    for (const Listed& file : listed) {
        const bool shadowed = std::any_of(
            loose.begin(), loose.end(),
            [&](const Loose& l) { return l.path == file.path; });
        if (!shadowed)
            inputs.push_back({file.path.c_str(), file.size,
                              file.size ? layer_source : 0, file.offset});
    }

    // Composed over the whole image, then named as nameRangeFiles names them;
    // the composition's memory stands for the view's cache file.
    static const char WholeFile[] = "whole", LayerFile[] = "layer",
                      LooseFolder[] = "romfs", CacheFile[] = "cache";
    LayeredFs::RomfsComposition composition;
    const LayeredFs::OverlayRangeSpec* composed = nullptr;
    std::size_t composed_count = 0;
    std::uint64_t virtual_size = whole.size();
    if (!inputs.empty()) {
        const RomfsReader base = {&whole, whole.size(), readBytes};
        const LayeredFs::ComposeResult result =
            composition.compose(base, inputs.data(), inputs.size());
        if (result.status != LayeredFs::ComposeStatus::Ready) {
            std::fprintf(stderr, "FAIL: compose status %d, input %zu\n",
                         static_cast<int>(result.status), result.input_index);
            return 1;
        }
        LayeredFs::OverlayRangeSpec* ranges = composition.ranges();
        for (std::size_t index = 0; index < composition.rangeCount(); index++) {
            LayeredFs::OverlayRangeSpec& range = ranges[index];
            if (range.bytes) {
                range.directory = CacheFile;
                range.file_offset =
                    static_cast<std::uint64_t>(range.bytes - composition.memory());
                range.bytes = nullptr;
            } else if (range.file_object == layer_source) {
                range.directory = LayerFile;
                range.file_object = 0;
            } else if (range.file_object) {
                range.directory = LooseFolder;
                range.name = loose[range.file_object - 1].path.c_str();
                range.file_object = 0;
            }
        }
        composed = ranges;
        composed_count = composition.rangeCount();
        virtual_size = composition.virtualSize();
    }
    if (virtual_size < installed) virtual_size = installed;

    const std::size_t count = LayeredFs::wholeRomfsRanges(
        composed, composed_count, virtual_size, whole.size(), WholeFile,
        nullptr);
    std::vector<LayeredFs::OverlayRangeSpec> ranges(count);
    if (LayeredFs::wholeRomfsRanges(composed, composed_count, virtual_size,
                                    whole.size(), WholeFile,
                                    ranges.data()) != count)
        return fail("the two passes counted differently");

    // What the resident needs of them, and every byte of the view.
    const Bytes cache(composition.memory(),
                      composition.memory() + composition.memorySize());
    Bytes view(static_cast<std::size_t>(virtual_size));
    std::uint64_t cursor = 0;
    std::size_t by_kind[4] = {};
    for (std::size_t index = 0; index < count; index++) {
        const LayeredFs::OverlayRangeSpec& range = ranges[index];
        if (range.offset != cursor) return fail("a gap or an overlap", index);
        if (!range.size) return fail("an empty range", index);
        if (range.bytes || range.file_object || !range.directory)
            return fail("a range left to the installed RomFS", index);
        const Bytes* source = nullptr;
        if (range.directory == WholeFile) {
            source = &whole;
            by_kind[0]++;
        } else if (range.directory == LayerFile) {
            source = &layer;
            by_kind[1]++;
        } else if (range.directory == CacheFile) {
            source = &cache;
            by_kind[3]++;
        } else if (range.directory == LooseFolder) {
            by_kind[2]++;
            for (const Loose& file : loose)
                if (range.name && file.path == range.name) source = &file.bytes;
        }
        if (!source) return fail("a range of no known file", index);
        if (range.file_offset > source->size() ||
            range.size > source->size() - range.file_offset)
            return fail("a range past the end of its file", index);
        std::memcpy(view.data() + range.offset,
                    source->data() + range.file_offset, range.size);
        cursor += range.size;
    }
    if (cursor != virtual_size) return fail("the view is not covered", count);

    FILE* out = std::fopen(argv[4], "wb");
    if (!out || std::fwrite(view.data(), 1, view.size(), out) != view.size())
        return fail("writing the view");
    std::fclose(out);
    std::printf("view %llu bytes (whole image %zu), %zu inputs, %zu ranges: "
                "%zu whole, %zu layer, %zu loose, %zu cache\n",
                static_cast<unsigned long long>(virtual_size), whole.size(),
                inputs.size(), count, by_kind[0], by_kind[1], by_kind[2],
                by_kind[3]);
    return 0;
}
