#pragma once

#include "ClipMetadata.h"

#include <orbis-core/media/FisheyeDemux.h> // orbiscore::InsvStreamInfo

#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// A camera family's reader: knows its files and fills the common clip
// description (ClipMetadata.h). One per family, picked by asking each in turn;
// the per-model differences within a family are its own data.

namespace camera {

class CameraReader {
public:
    virtual ~CameraReader() = default;

    // The family, as a clip report names it ("Insta360").
    virtual const char *name() const = 0;

    enum class Result {
        NotMine, // not this family's file: the next reader is asked
        Read,
        Failed, // this family's file, but unusable (`err` says why)
    };

    // Fills `out` from the file at `out.path`, whose video streams are
    // `streams` (in file order; `out`'s stream facts are already set from
    // them).
    virtual Result read(const std::vector<orbiscore::InsvStreamInfo> &streams, ClipMetadata &out,
                        std::string &err) const = 0;

    // The clip's motion; `progress` follows a read long enough to show
    // (ReadClipImu).
    virtual std::optional<orbiscore::ImuTrack> readImu(const ClipMetadata &clip,
                                                       const ReadProgress &progress) const = 0;
    // The GPS track lined up with the video; nullopt when the clip has none
    // or the file doesn't say how it lines up.
    virtual std::optional<orbiscore::GpsTrack> readGps(const ClipMetadata &clip) const = 0;
    // Both, for ReadClipTelemetry: the motion (none when !clip.hasMotion)
    // handed to `imuReady` as soon as it's read -- whoever stabilizes the
    // clip needn't wait for the rest -- then, if that returns true, the GPS.
    // `progress` follows the motion's read, as readImu's. By default
    // readImu() and readGps(); a family whose two come from the same pass
    // over the file reads it once.
    using ImuReady = std::function<bool(std::optional<orbiscore::ImuTrack> &&imu)>;
    virtual std::optional<orbiscore::GpsTrack> readTelemetry(const ClipMetadata &clip,
                                                             const ReadProgress &progress,
                                                             const ImuReady &imuReady) const;
    // By its name (or, renamed, the name the file holds): the clip file
    // `path` would belong to if it is another file of a take (a lens's own
    // file, the camera's proxy); nullopt for any other file. ClipFileOf
    // checks the answer.
    virtual std::optional<std::string> clipFileFor(const std::string &path) const = 0;
    // The camera's own preview from the file, without decoding the video
    // (the media pool asks for many at once): stored ready (the X5), or made
    // from the lens pictures the file keeps (the ONE X2: a small stitch,
    // tens of ms). nullopt when it isn't this family's or has none.
    virtual std::optional<Thumbnail> readThumbnail(const std::string &path) const = 0;

    // For a clip report (ClipReport.h): what the family's own metadata in
    // `files` holds, decoded as far as it goes without knowing every field
    // -- the record or key list, a schema-less dump of what isn't known --
    // and what a split take's joins look like by it. `clip` is what read()
    // made of the first file, null when it refused it. Positions, altitudes
    // and the serial are left out or hashed here, by the family's own
    // knowledge of where they are (ReportPrivacy).
    virtual nlohmann::ordered_json report(const ClipMetadata *clip,
                                          const std::vector<std::string> &files) const;
};

// Every camera family's reader, in the order they are asked.
const std::vector<const CameraReader *> &CameraReaders();

// A clip read afresh, past the cache, for a report on it: the reader that
// took it (also when it refused the file) and the video streams it was
// read with. `clip` is null when no reader read it: `error` says why, and
// `unknownVideo` is set when it is a video no reader claims.
struct ClipRead {
    std::shared_ptr<const ClipMetadata> clip;
    const CameraReader *reader = nullptr;
    std::string error;
    bool unknownVideo = false;
    std::vector<orbiscore::InsvStreamInfo> streams;
};
ClipRead ReadClipFresh(const std::string &path);

} // namespace camera
