#include "ProbeClip.h"

#include <algorithm>
#include <filesystem>

#include <ClipMetadata.h> // camera::ClipFileOf, ReadClipMetadata

namespace stitch {

bool ProbeClip(const std::string &clip_path, ClipProbe &out, std::string &err)
{
    std::string partFile;
    const std::string file = camera::ClipFileOf(clip_path, &err, &partFile);
    if (file.empty())
        return false;
    const auto clip = camera::ReadClipMetadata(file, &err);
    if (!clip)
        return false;
    out.clip_path = file;
    for (const camera::Lens &l : clip->lenses)
        if (l.source.path != file && std::find(out.other_files.begin(), out.other_files.end(),
                                               l.source.path) == out.other_files.end())
            out.other_files.push_back(l.source.path);
    // In ms each part ends where the next starts, as in µs: its length is
    // its end's ms less its start's, not its µs length rounded on its own
    // (a gap of a ms in between would read as a part not found).
    if (clip->parts.size() > 1)
        for (const camera::Part &p : clip->parts)
            out.parts.push_back(
                {p.path, p.startUs / 1000, (p.startUs + p.durationUs) / 1000 - p.startUs / 1000});
    // The part the probed file is one of: its clip file, a lens's own file,
    // or its proxy; else the part whose file ClipFileOf went through (a
    // GoPro chapter's .LRV is only a side file of the take).
    const auto partOf = [&](const std::string &of) -> const camera::Part * {
        const auto same = [&](const std::string &other) {
            std::error_code ec;
            return !other.empty() && std::filesystem::equivalent(other, of, ec);
        };
        for (const camera::Part &p : clip->parts) {
            bool its = same(p.path);
            for (const camera::LensSource &l : p.lenses)
                its = its || same(l.path);
            for (const camera::LensSource &l : p.proxyLenses)
                its = its || same(l.path);
            if (its)
                return &p;
        }
        return nullptr;
    };
    const camera::Part *part = partOf(clip_path);
    if (!part)
        part = partOf(partFile);
    if (part)
        out.file_start_ms = part->startUs / 1000;
    out.width = clip->lensWidth;
    out.height = clip->lensHeight;
    out.fps = clip->fps;
    out.duration_ms = clip->durationMs;
    out.lens_guards = {clip->standardGuard.has_value(), clip->premiumGuard.has_value(),
                       clip->guardSetting};
    out.highlight_ms = clip->highlightMs;
    const bool untested = clip->untestedModel || !clip->untestedMode.empty();
    out.untested_model = untested ? clip->model : std::string();
    out.untested_mode = clip->untestedModel ? std::string() : clip->untestedMode;
    out.camera_stitched = clip->projection == camera::Projection::EquiAngularCube;
    return true;
}

} // namespace stitch
