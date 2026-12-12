#include "ClipAxisMap.h"

#include "NativeStitchSource.h"

#include <ClipMetadata.h>
#include <orbis-core/stab/ImageTurnTracker.h>
#include <orbis-core/stitch/LensModel.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace stitch {

ClipAxisMapResult MeasureClipAxisMap(const std::string &clipPath, int64_t trimInMs,
                                     int64_t trimOutMs, const std::atomic<bool> *cancel,
                                     PreviewStitchConfig::LensGuard lensGuard,
                                     const LensCalibration *calibration)
{
    ClipAxisMapResult out;
    const auto fail = [&out](MeasureFailure why, std::string message) {
        out.failure = why;
        out.message = std::move(message);
        return out;
    };
    std::string err;
    orbiscore::CameraCalibration calib;
    orbiscore::StitchParams params;
    if (const MeasureFailure why =
            PrepareClipMeasurement(clipPath, lensGuard, calibration, calib, params, err);
        why != MeasureFailure::None)
        return fail(why, err);
    const auto imu = camera::ReadClipImu(clipPath);
    if (!imu || imu->samples.empty())
        return fail(MeasureFailure::NoGyro, "no gyro samples");
    out.readerAxisMap = imu->axisMap;

    NativeStitchSource src;
    PreviewStitchConfig cfg;
    cfg.width = 1024;
    cfg.height = 512;
    cfg.lensGuard = lensGuard;
    if (calibration)
        cfg.lensCalibration = *calibration;
    if (!src.Open(clipPath, cfg))
        return fail(MeasureFailure::Unreadable, src.GetLastError());

    // The whole range up to half a minute; a longer clip in six 5 s windows
    // spread over it.
    constexpr int64_t kAllMs = 30000, kWindowMs = 5000;
    const int64_t span = std::max<int64_t>(0, trimOutMs - trimInMs);
    std::vector<std::pair<int64_t, int64_t>> windows;
    if (span <= kAllMs) {
        windows.push_back({trimInMs, trimOutMs});
    } else {
        for (int k = 0; k < 6; ++k) {
            const int64_t mid = trimInMs + span * (2 * k + 1) / 12;
            windows.push_back({mid - kWindowMs / 2, mid + kWindowMs / 2});
        }
    }
    orbiscore::ImageTurnTracker tracker;
    std::vector<uint8_t> gray;
    for (const auto &[from, to] : windows) {
        if (!src.SeekTo(from))
            return fail(MeasureFailure::Unreadable, src.GetLastError());
        tracker.beginWindow();
        for (;;) {
            if (cancel && cancel->load())
                return fail(MeasureFailure::Cancelled, "cancelled");
            const Frame f = src.ReadFrame();
            if (f.rgba.empty() || f.timestamp_ms > to)
                break;
            gray.resize(static_cast<size_t>(f.width) * f.height);
            const uint8_t *p = f.rgba.data();
            for (size_t i = 0; i < gray.size(); ++i, p += 4)
                gray[i] = static_cast<uint8_t>((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8);
            tracker.addFrame(gray.data(), f.width, f.height, f.timestamp_us * 1e-6);
        }
    }
    static_cast<orbiscore::AxisMapFitResult &>(out) =
        orbiscore::FitImuAxisMap(*imu, tracker.turns());
    if (!out.ok && out.failure == MeasureFailure::None)
        out.failure = MeasureFailure::TooLittleDetail;
    return out;
}

} // namespace stitch
