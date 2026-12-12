#pragma once

#include "ClipMetadata.h" // ReadProgress

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

// A clip report: what a camera's owner can attach to an issue instead of the
// clips themselves, so support for a camera or a fix for a file that won't
// open can start before any footage changes hands. One JSON object, one
// section per part: the app and its system, the take's files, each file's
// container (box tree, streams, codec headers), the camera family's own
// metadata decoded without knowing every field, what the reader made of the
// clip and what it said while reading it, the motion and GPS data's
// statistics, and how a split take's parts compare. Steps that need the GPU
// add the app's measurements and, if the owner wants, a few small pictures
// (ClipReportMeasure.h).
//
// Nothing is sent anywhere. No folder names, no GPS positions or altitudes
// (also values in unknown fields that look like a position), the serial
// number hashed; the report says so at its top (kClipReportPrivacy).
//
// No Qt, no Vulkan: the command line makes one before anything starts.

namespace camera {

// The report's format; scripts reading reports check it. Raised when a
// field changes meaning or goes; new fields don't raise it. 2: the clip's
// `guard_fitted` (true / false) became `guard_setting` (bare, fitted,
// standard, premium).
constexpr int kClipReportFormat = 2;

// What the report holds and leaves out, for its top and for the dialog.
extern const char *const kClipReportPrivacy[];

struct ClipReport {
    nlohmann::ordered_json json;
    // The recording's clip file, when a reader read it: what later steps
    // measure and take pictures of. Empty otherwise.
    std::string clipPath;
    // Pictures the owner asked for, saved beside the report as
    // "<report name>-<name>"; the report's "pictures" section lists them.
    struct Picture {
        std::string name; // "thumbnail.jpg"
        std::string what; // "the camera's own preview"
        int width = 0;
        int height = 0;
        std::vector<uint8_t> jpeg;
    };
    std::vector<Picture> pictures;
    // Text that mustn't appear in the report: the serial numbers met and
    // the folders of the files. Sections added later (measurements) go
    // through scrub() too.
    std::vector<std::string> serials;
    std::vector<std::string> folders;

    // Takes the serials and folders out of every string in `json`.
    void scrub();
    // As the file holds it: pretty-printed JSON with a final newline.
    std::string text() const;
};

// The report on the take `paths` names: its first file's take (another file
// of a take -- a lens's file, a proxy -- names the take's clip file), and
// any further file given, whether it belongs to the take or not. A file no
// reader accepts still gets its container and what can be seen of it.
// `diagnostics`: the app's own lines (Help > About's, or on the command
// line the GPU list). `progress` follows the long reads (the motion data);
// returning false stops the report, which then lacks those sections.
ClipReport MakeClipReport(const std::vector<std::string> &paths,
                          const std::vector<std::string> &diagnostics,
                          const ReadProgress &progress = {});

} // namespace camera
