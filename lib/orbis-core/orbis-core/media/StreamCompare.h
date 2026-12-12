// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <string>
#include <vector>

// How two video streams' coding differs, field by field: what a recording
// split into parts must keep the same for one decoder to go on from one
// part into the next (LensDemuxer), and what a clip report shows for each
// part of a take. Part of orbiscore_media (needs FFmpeg).

struct AVFrame;
struct AVStream;

namespace orbiscore {

struct StreamDifference {
    std::string field; // "codec", "size", "pixel format", "time base", "codec header"
    std::string first; // the first stream's value, readable
    std::string other; // the other's
};

// Every field in which `other` is coded unlike `first`: codec, size, pixel
// format, time base and the codec header (its size, or else the first byte
// that differs, with both bytes). Empty when they match.
std::vector<StreamDifference> CompareLensStreams(const AVStream *first, const AVStream *other);
// The same for a decoded picture (size and pixel format) against the first
// photo of a series, as its stream describes it.
std::vector<StreamDifference> ComparePicture(int firstWidth, int firstHeight, int firstFormat,
                                             const AVFrame *other);

// "size 3840x3840 against 2880x2880; codec header ..." for an error message.
std::string DescribeDifferences(const std::vector<StreamDifference> &diffs);

} // namespace orbiscore
