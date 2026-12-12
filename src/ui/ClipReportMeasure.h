#pragma once

#include <ClipReport.h>

#include <atomic>
#include <functional>
#include <string>

// What a clip report adds when the owner asks for more than the files can
// tell (ClipReport.h): the app's own measurements, as numbers, and a few
// small pictures. Both read the clip's frames, so they take the graphics
// card and seconds to a minute; run them off the GUI thread. No Qt: the
// command line's --measure and --pictures use them before Qt starts.

namespace reportx {

// What a step is doing, for a progress line ("Measuring the seam…").
using Stage = std::function<void(const std::string &what)>;

// Adds "measurements": the seam fit (offset between the lenses before and
// after, the correction), the lens colour, the clip's video <-> IMU sync
// fine-tune and the IMU axis map measured from the picture (the last two
// only in a build with OpenCV), each with how sure it is or why it gave
// nothing. The clip's own lens-guard setting decides the stitch's profile.
// Nothing for a report whose clip no reader read.
void AddMeasurements(camera::ClipReport &report, const std::atomic<bool> *cancel = nullptr,
                     const Stage &stage = {});

// Adds "pictures": the camera's own preview, and at a quarter, half and
// three quarters of the clip both lenses as recorded and the stitched
// sphere, ~1024 px wide JPEGs (ClipReport::pictures), named in the report.
void AddPictures(camera::ClipReport &report, const std::atomic<bool> *cancel = nullptr,
                 const Stage &stage = {});

} // namespace reportx
