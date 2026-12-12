// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The box tree of an MP4 (ISO-BMFF) file, for describing a file the app may
// not know: every box's type, place and size, the container boxes descended
// into (the sample descriptions' codec boxes included), and the bytes of the
// small leaf boxes. Reads the headers only, never the media data. No FFmpeg.

namespace orbiscore {

struct Mp4BoxEntry {
    // The four type bytes as they are (Apple's '\xa9xyz' keeps its byte).
    std::string type;
    int depth = 0;      // 0 for a top-level box
    int64_t offset = 0; // of the box's header, from the file's start
    int64_t size = 0;   // the whole box, header included
    // The payload of a leaf box no larger than the walk's `maxContent`;
    // empty otherwise.
    std::vector<uint8_t> content;
    // More boxes of this type follow under the same parent and were left
    // out of the list (their sizes summed in `size`): 0 for a listed box.
    int64_t moreOfType = 0;
};

struct Mp4BoxTree {
    std::vector<Mp4BoxEntry> boxes; // in file order, parents before children
    int64_t fileSize = 0;
    // Where the top-level boxes stop: the file's size, or the start of
    // bytes that don't read as a box (a camera's trailer after the media).
    int64_t boxesEnd = 0;
    // The listing stopped at `maxBoxes`; the rest of the file is unlisted.
    bool truncated = false;
};

// The tree of `path`; nullopt when it can't be read or doesn't start with a
// box. At most `maxBoxes` entries; past `maxSiblings` boxes of one type
// under one parent the rest are counted, not listed.
std::optional<Mp4BoxTree> ReadMp4BoxTree(const std::string &path, size_t maxBoxes = 600,
                                         size_t maxSiblings = 16, size_t maxContent = 256);

} // namespace orbiscore
