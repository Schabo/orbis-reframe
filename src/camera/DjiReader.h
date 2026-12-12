#pragma once

#include "CameraReader.h"

// DJI's 360 cameras' .OSV files (docs/formats/dji-360.md): an MP4 with each
// lens as a video stream of its own, the master lens's first on the Avata
// 360, and the metadata -- the lens calibration, the colour mode, the
// drone's GPS -- as protobuf samples in a `djmd` data track, one per frame.
// Beside the clip the camera writes a .LRF proxy (both lenses side by side,
// a quarter of the metadata) and a .SRT; the reader needs neither. What
// differs per product is orbis-core's table (orbiscore::DjiModel); only the
// Avata 360 is in it so far.

namespace camera {

class DjiReader : public CameraReader {
public:
    const char *name() const override { return "DJI"; }
    Result read(const std::vector<orbiscore::InsvStreamInfo> &streams, ClipMetadata &out,
                std::string &err) const override;
    std::optional<orbiscore::ImuTrack> readImu(const ClipMetadata &clip,
                                               const ReadProgress &progress) const override;
    std::optional<orbiscore::GpsTrack> readGps(const ClipMetadata &clip) const override;
    std::optional<orbiscore::GpsTrack> readTelemetry(const ClipMetadata &clip,
                                                     const ReadProgress &progress,
                                                     const ImuReady &imuReady) const override;
    std::optional<Thumbnail> readThumbnail(const std::string &path) const override;
    std::optional<std::string> clipFileFor(const std::string &path) const override;
    nlohmann::ordered_json report(const ClipMetadata *clip,
                                  const std::vector<std::string> &files) const override;
};

} // namespace camera
