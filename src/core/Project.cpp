#include "Project.h"

#include "LensCalibrationJson.h"
#include "TitleClock.h"

#include "MediaPool.h"
#include "Timeline.h"

#include <limits>
#include <cmath>
#include <cstdio>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QSaveFile>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <functional>
#include <stdexcept>
#include <vector>

using nlohmann::json;

namespace {

// Store a source path relative to the project directory when it sits inside
// it, absolute otherwise -- so a project folder stays portable but a clip
// elsewhere on disk still resolves.
QString storedPath(const QString &sourcePath, const QDir &projectDir)
{
    const QString abs = QFileInfo(sourcePath).absoluteFilePath();
    const QString rel = projectDir.relativeFilePath(abs);
    if (!rel.startsWith(QStringLiteral("../")) && !QDir::isAbsolutePath(rel))
        return rel;
    return abs;
}

QString resolvedPath(const QString &stored, const QDir &projectDir)
{
    if (QDir::isAbsolutePath(stored))
        return QDir::cleanPath(stored);
    return QDir::cleanPath(projectDir.absoluteFilePath(stored));
}

const char *lensGuardName(stitch::PreviewStitchConfig::LensGuard g)
{
    return g == stitch::PreviewStitchConfig::LensGuard::None       ? "none"
           : g == stitch::PreviewStitchConfig::LensGuard::Standard ? "standard"
                                                                   : "premium";
}

// The list `key` of `j`, empty when there's none. Anything else in its place
// is a damaged file, not an empty list: thrown, so the project isn't opened
// with what the list held left out, and saved like that.
const json &listAt(const json &j, const char *key)
{
    static const json kNone = json::array();
    const auto it = j.find(key);
    if (it == j.end())
        return kNone;
    if (!it->is_array())
        throw std::runtime_error(std::string("\"") + key + "\" is not a list");
    return *it;
}

// The place in a list that `v` names, -1 when it can't be one.
int placeFromJson(const json &v)
{
    constexpr int kMost = 1'000'000;
    if (!v.is_number_integer() || v < 0 || v > kMost)
        return -1;
    return v.get<int>();
}

// The audio stream `key` of `j`; -1: none given.
int audioStreamFromJson(const json &j, const char *key, int fallback)
{
    constexpr int kMost = 255; // far more than any file has
    const auto it = j.find(key);
    if (it == j.end())
        return fallback;
    if (!it->is_number_integer() || *it < -1 || *it > kMost)
        throw std::runtime_error(std::string("\"") + key + "\" is not an audio stream");
    return it->get<int>();
}

// An unknown or missing name leaves `g` as it is.
void lensGuardFromJson(const json &j, stitch::PreviewStitchConfig::LensGuard &g)
{
    const std::string guard = j.value("lensGuard", std::string());
    if (guard == "none")
        g = stitch::PreviewStitchConfig::LensGuard::None;
    else if (guard == "standard")
        g = stitch::PreviewStitchConfig::LensGuard::Standard;
    else if (guard == "premium")
        g = stitch::PreviewStitchConfig::LensGuard::Premium;
}

json previewStitchToJson(const stitch::PreviewStitchConfig &c)
{
    return json{
        {"width", c.width},
        {"height", c.height},
        {"lensGuard", lensGuardName(c.lensGuard)},
        {"depthSeam", c.depthSeam()},
    };
}

stitch::PreviewStitchConfig previewStitchFromJson(const json &j)
{
    stitch::PreviewStitchConfig c; // defaults for any missing field
    c.method = Project::kOlderFileStitchMethod;
    if (!j.is_object())
        return c;
    c.width = j.value("width", c.width);
    c.height = j.value("height", c.height);
    lensGuardFromJson(j, c.lensGuard);
    c.method = j.value("depthSeam", c.depthSeam()) ? stitch::PreviewStitchConfig::Method::DepthSeam
                                                   : stitch::PreviewStitchConfig::Method::FixedSeam;
    return c;
}

// A file's stitch settings (SourceStitch), as a clip's "stitch" and a media
// item's have them: the lens guard and whether the old stitcher's seam is
// depth-aware, always; the new stitcher's method and seam flags while it's
// picked or either flag is off (so that switching back after a reopen finds
// them as they were), sets `newStitcher`; a calibration of its own sets
// `calibrated`. A flat clip's are the first two only.
json sourceStitchToJson(const SourceStitch &s, bool flat, bool &newStitcher, bool &calibrated)
{
    json j{{"lensGuard", lensGuardName(s.lensGuard)},
           {"depthSeam", s.stitchMethod == stitch::PreviewStitchConfig::Method::DepthSeam}};
    const bool isNew = s.stitchMethod == stitch::PreviewStitchConfig::Method::New;
    if (!flat && (isNew || !s.seamColourBlend || !s.seamFlow)) {
        if (isNew)
            j["method"] = "new";
        j["seamColourBlend"] = s.seamColourBlend;
        j["seamFlow"] = s.seamFlow;
        newStitcher = true;
    }
    if (s.lensCalibration && !flat) {
        j["calibration"] = lenscal::ToJson(*s.lensCalibration);
        calibrated = true;
    }
    return j;
}

// sourceStitchToJson's, read into `s`, which holds what a file without them
// gives (an older project's: its own guard and method for every clip).
void sourceStitchFromJson(const json &js, SourceStitch &s)
{
    if (!js.is_object())
        return;
    lensGuardFromJson(js, s.lensGuard);
    s.stitchMethod =
        js.value("depthSeam", s.stitchMethod == stitch::PreviewStitchConfig::Method::DepthSeam)
            ? stitch::PreviewStitchConfig::Method::DepthSeam
            : stitch::PreviewStitchConfig::Method::FixedSeam;
    if (js.value("method", std::string()) == "new")
        s.stitchMethod = stitch::PreviewStitchConfig::Method::New;
    s.seamColourBlend = js.value("seamColourBlend", true);
    s.seamFlow = js.value("seamFlow", true);
    if (js.contains("calibration"))
        s.lensCalibration = lenscal::FromJson(js.at("calibration"));
}

// A source's measured seam fine-tune. "method" says which estimator measured
// it; one from an older estimator (no "method": lens-1 rotation only) isn't
// read back, so the clip is measured again.
json seamAdjustToJson(const orbiscore::SeamCorrection &c, int lensGuard)
{
    return json{
        {"deg", {c.lens1RotDeg[0], c.lens1RotDeg[1], c.lens1RotDeg[2]}},
        {"centre", {c.lens1Centre[0], c.lens1Centre[1]}},
        {"scale", c.radialScale},
        {"lensGuard", lensGuard},
        {"method", orbiscore::kSeamCorrectionMethod},
    };
}

bool seamAdjustFromJson(const json &j, orbiscore::SeamCorrection &c, int &lensGuard)
{
    if (!j.is_object() || j.value("method", 1) != orbiscore::kSeamCorrectionMethod ||
        !j.contains("deg") || !j.at("deg").is_array() || j.at("deg").size() != 3 ||
        !j.contains("centre") || !j.at("centre").is_array() || j.at("centre").size() != 2 ||
        !j.contains("scale") || !j.at("scale").is_number() || !j.contains("lensGuard") ||
        !j.at("lensGuard").is_number_integer())
        return false;
    for (int k = 0; k < 3; ++k)
        c.lens1RotDeg[k] = j.at("deg")[k].get<double>();
    for (int k = 0; k < 2; ++k)
        c.lens1Centre[k] = j.at("centre")[k].get<double>();
    c.radialScale = j.at("scale").get<double>();
    lensGuard = j.at("lensGuard").get<int>();
    return true;
}

// A source's measured lens colour, likewise with the estimator's "method".
json lensColourToJson(const orbiscore::LensColour &c, int lensGuard)
{
    return json{
        {"logRatio", {c.logRatio[0], c.logRatio[1], c.logRatio[2]}},
        {"slope", {c.slope[0], c.slope[1], c.slope[2]}},
        {"spread", c.spread},
        {"lensGuard", lensGuard},
        {"method", orbiscore::kLensColourMethod},
    };
}

bool lensColourFromJson(const json &j, orbiscore::LensColour &c, int &lensGuard)
{
    auto triple = [&j](const char *key) {
        return j.contains(key) && j.at(key).is_array() && j.at(key).size() == 3 &&
               j.at(key)[0].is_number() && j.at(key)[1].is_number() && j.at(key)[2].is_number();
    };
    if (!j.is_object() || j.value("method", 0) != orbiscore::kLensColourMethod ||
        !triple("logRatio") || !triple("slope") || !j.contains("spread") ||
        !j.at("spread").is_number() || !j.contains("lensGuard") ||
        !j.at("lensGuard").is_number_integer())
        return false;
    for (int k = 0; k < 3; ++k) {
        c.logRatio[k] = j.at("logRatio")[k].get<double>();
        c.slope[k] = j.at("slope")[k].get<double>();
    }
    c.spread = j.at("spread").get<double>();
    lensGuard = j.at("lensGuard").get<int>();
    return true;
}

json stabilizationToJson(const orbiscore::StabConfig &c)
{
    json j{
        {"mode", orbiscore::stabModeToString(c.mode)},
        {"windowYawSec", c.windowYawSec},
        {"windowPitchSec", c.windowPitchSec},
        {"windowRollSec", c.windowRollSec},
        {"horizonLockAmount", c.horizonLockAmount},
        {"horizonGain", c.horizonGain},
        {"accelLowPassHz", c.accelLowPassHz},
        {"pitchOffsetRad", c.pitchOffsetRad},
        {"rollOffsetRad", c.rollOffsetRad},
        {"autoLevel", c.autoLevel},
    };
    if (c.lockDirection) {
        j["lockDirection"] = true;
        j["directionSec"] = c.directionSec;
    }
    return j;
}

json outputToJson(const OutputSettings &o)
{
    const char *aspect = o.aspect == OutputSettings::Aspect::Portrait9x16 ? "9:16"
                         : o.aspect == OutputSettings::Aspect::Square1x1  ? "1:1"
                         : o.aspect == OutputSettings::Aspect::Classic4x3 ? "4:3"
                                                                          : "16:9";
    json j{{"aspect", aspect}, {"width", o.width}, {"height", o.height}, {"fps", o.fps}};
    if (o.tenBit)
        j["bitDepth"] = 10;
    return j;
}

OutputSettings outputFromJson(const json &j)
{
    OutputSettings o; // defaults for any missing field
    if (!j.is_object())
        return o;
    const std::string aspect = j.value("aspect", std::string("16:9"));
    if (aspect == "9:16")
        o.aspect = OutputSettings::Aspect::Portrait9x16;
    else if (aspect == "1:1")
        o.aspect = OutputSettings::Aspect::Square1x1;
    else if (aspect == "4:3")
        o.aspect = OutputSettings::Aspect::Classic4x3;
    const auto def = OutputSettings::presets(o.aspect)[OutputSettings::defaultPresetIndex()];
    o.width = j.value("width", def.w);
    o.height = j.value("height", def.h);
    if (o.width < 16 || o.height < 16) { // nonsense -> the aspect's default size
        o.width = def.w;
        o.height = def.h;
    }
    o.fps = std::max(0.0, j.value("fps", 0.0));
    o.tenBit = j.value("bitDepth", 8) == 10;
    return o;
}

orbiscore::StabConfig stabilizationFromJson(const json &j)
{
    orbiscore::StabConfig c; // defaults for any missing field
    if (!j.is_object())
        return c;
    c.mode = orbiscore::stabModeFromString(j.value("mode", std::string("off")));
    c.windowYawSec = j.value("windowYawSec", c.windowYawSec);
    c.windowPitchSec = j.value("windowPitchSec", c.windowPitchSec);
    c.windowRollSec = j.value("windowRollSec", c.windowRollSec);
    c.horizonLockAmount = j.value("horizonLockAmount", c.horizonLockAmount);
    c.horizonGain = j.value("horizonGain", c.horizonGain);
    c.accelLowPassHz = j.value("accelLowPassHz", c.accelLowPassHz);
    c.pitchOffsetRad = j.value("pitchOffsetRad", c.pitchOffsetRad);
    c.rollOffsetRad = j.value("rollOffsetRad", c.rollOffsetRad);
    c.autoLevel = j.value("autoLevel", c.autoLevel); // absent (older files) => on
    c.lockDirection = j.value("lockDirection", c.lockDirection);
    c.directionSec = j.value("directionSec", c.directionSec);
    return c;
}

json reframeToJson(const ReframeTrack &track)
{
    json keys = json::array();
    for (const ReframeKey &k : track.keys()) {
        json jk{{"tMs", static_cast<qint64>(k.timeMs)},
                {"yaw", k.pose.yaw},
                {"pitch", k.pose.pitch},
                {"roll", k.pose.roll},
                {"diag", k.pose.fov}};
        if (!k.pose.distortionIsAuto())
            jk["distortion"] = k.pose.distortion;
        if (k.pose.panini > 0.0f)
            jk["panini"] = k.pose.panini;
        if (k.pose.fisheye > 0.0f)
            jk["fisheye"] = k.pose.fisheye;
        if (k.ease != keytrack::Ease::Linear)
            jk["ease"] = keytrack::easeName(k.ease);
        if (k.group > 0)
            jk["group"] = k.group;
        keys.push_back(std::move(jk));
    }
    json out{{"keys", std::move(keys)}};
    json groups = json::array();
    for (int id : track.groupIds()) {
        const QList<OffsetKey> &offsetKeys = track.groupOffsetKeys(id);
        if (offsetKeys.isEmpty())
            continue;
        json jk = json::array();
        for (const OffsetKey &k : offsetKeys) {
            json j{
                {"tMs", static_cast<qint64>(k.timeMs)},
                {"yaw", k.offset.yaw},
                {"pitch", k.offset.pitch},
                {"roll", k.offset.roll},
                {"zoom", k.offset.zoom},
            };
            if (k.ease != keytrack::Ease::Linear)
                j["ease"] = keytrack::easeName(k.ease);
            jk.push_back(std::move(j));
        }
        groups.push_back({{"id", id}, {"keys", std::move(jk)}});
    }
    if (!groups.empty())
        out["groups"] = std::move(groups);
    return out;
}

// A track's group offset keys ("groups" in its JSON); empty when it has none.
QMap<int, QList<OffsetKey>> reframeGroupsFromJson(const json &j)
{
    QMap<int, QList<OffsetKey>> groups;
    if (!j.is_object() || !j.contains("groups") || !j.at("groups").is_array())
        return groups;
    for (const json &jg : j.at("groups")) {
        const int id = jg.value("id", 0);
        if (id <= 0 || !jg.contains("keys") || !jg.at("keys").is_array())
            continue;
        QList<OffsetKey> keys;
        for (const json &jk : jg.at("keys")) {
            OffsetKey k;
            k.timeMs = jk.value("tMs", qint64(0));
            k.offset.yaw = jk.value("yaw", 0.0f);
            k.offset.pitch = jk.value("pitch", 0.0f);
            k.offset.roll = jk.value("roll", 0.0f);
            k.offset.zoom = jk.value("zoom", 1.0f);
            k.ease = keytrack::easeFromName(jk.value("ease", std::string()));
            keys.push_back(k);
        }
        if (!keys.isEmpty())
            groups[id] = keys;
    }
    return groups;
}

// `version` is the file's; before kWideViewFormatVersion a key held the
// vertical angle of a rectilinear view of `aspect` (the output's, or its
// pane's): it takes the diagonal that frames the same corners, and the
// automatic distortion.
std::vector<ReframeKey> reframeKeysFromJson(const json &j, int version, double aspect)
{
    std::vector<ReframeKey> keys;
    if (!j.is_object() || !j.contains("keys") || !j.at("keys").is_array())
        return keys;
    for (const json &jk : j.at("keys")) {
        ReframeKey k;
        k.timeMs = jk.value("tMs", qint64(0));
        k.pose.yaw = jk.value("yaw", 0.0f);
        k.pose.pitch = jk.value("pitch", 0.0f);
        k.pose.roll = jk.value("roll", 0.0f);
        if (version >= Project::kWideViewFormatVersion) {
            k.pose.fov = jk.value("diag", k.pose.fov);
            if (jk.contains("distortion"))
                k.pose.distortion =
                    std::clamp(jk.value("distortion", 0.0f), 0.0f, view::kMaxDistortion);
            k.pose.panini = std::clamp(jk.value("panini", 0.0f), 0.0f, 1.0f);
            k.pose.fisheye = std::clamp(jk.value("fisheye", 0.0f), 0.0f, view::kMaxFisheye);
        } else {
            k.pose.fov = view::fovFor<double>(jk.value("fovY", 1.309f), 0.0, aspect);
        }
        k.ease = keytrack::easeFromName(jk.value("ease", std::string()));
        k.group = jk.value("group", 0);
        keys.push_back(k);
    }
    return keys;
}

json colorGradeToJson(const ColorGrade &g, const QDir *projectDir)
{
    json j{
        {"exposureEv", g.exposureEv},
        {"contrast", g.contrast},
        {"saturation", g.saturation},
        {"temperature", g.temperature},
    };
    if (!g.lut.isEmpty()) {
        j["lut"] = (projectDir ? storedPath(g.lut, *projectDir) : g.lut).toStdString();
        j["lutStrength"] = g.lutStrength;
    }
    return j;
}

ColorGrade colorGradeFromJson(const json &j, const QDir *projectDir)
{
    ColorGrade g; // defaults for any missing field
    if (!j.is_object())
        return g;
    g.exposureEv = j.value("exposureEv", g.exposureEv);
    g.contrast = j.value("contrast", g.contrast);
    g.saturation = j.value("saturation", g.saturation);
    g.temperature = j.value("temperature", g.temperature);
    const QString lut = QString::fromStdString(j.value("lut", std::string()));
    if (!lut.isEmpty()) {
        g.lut = projectDir ? resolvedPath(lut, *projectDir) : lut;
        g.lutStrength = j.value("lutStrength", g.lutStrength);
    }
    return g;
}

// "effects": {"look": {"on": true, "preset": "bw", "strength": 100},
// "sharpen": {"on": true, "amount": 50, "radius": 100, "threshold": 2},
// "vignette": {"on": true, "amount": -30, "size": 50, "softness": 50},
// "grain": {"on": true, "amount": 25, "size": 100, "colour": 0}} -- a key
// per effect on the clip (fx::ClipEffects), written only when the clip has
// one. A look is a built-in one ("preset") or a .cube file ("lut", stored
// relative to the project like media). A key this build doesn't know (an
// effect of a later version) is left out with a message.
json effectsToJson(const fx::ClipEffects &e, const QDir *projectDir)
{
    json j = json::object();
    if (e.look) {
        json l{{"on", e.look->on}, {"strength", e.look->strength}};
        if (!e.look->lut.empty()) {
            const QString lut = QString::fromStdString(e.look->lut);
            l["lut"] = (projectDir ? storedPath(lut, *projectDir) : lut).toStdString();
        } else {
            l["preset"] = e.look->preset;
        }
        j[fx::kLook] = l;
    }
    if (e.sharpen)
        j[fx::kSharpen] = {{"on", e.sharpen->on},
                           {"amount", e.sharpen->amount},
                           {"radius", e.sharpen->radius},
                           {"threshold", e.sharpen->threshold}};
    if (e.vignette)
        j[fx::kVignette] = {{"on", e.vignette->on},
                            {"amount", e.vignette->amount},
                            {"size", e.vignette->size},
                            {"softness", e.vignette->softness}};
    if (e.grain)
        j[fx::kGrain] = {{"on", e.grain->on},
                         {"amount", e.grain->amount},
                         {"size", e.grain->size},
                         {"colour", e.grain->colour}};
    return j;
}

fx::ClipEffects effectsFromJson(const json &j, const QDir *projectDir)
{
    fx::ClipEffects e;
    if (!j.is_object())
        return e;
    for (const auto &[key, value] : j.items()) {
        if (key == fx::kLook && value.is_object()) {
            fx::Look l;
            l.on = value.value("on", l.on);
            l.strength = value.value("strength", l.strength);
            const QString lut = QString::fromStdString(value.value("lut", std::string()));
            if (!lut.isEmpty()) {
                l.lut = (projectDir ? resolvedPath(lut, *projectDir) : lut).toStdString();
                l.preset.clear();
            } else {
                // A later version's built-in look stays as it is, so saving
                // doesn't lose it; it isn't drawn (ClipItem::renderGrade).
                l.preset = value.value("preset", l.preset);
            }
            e.look = l;
        } else if (key == fx::kSharpen && value.is_object()) {
            fx::Sharpen s;
            s.on = value.value("on", s.on);
            s.amount = value.value("amount", s.amount);
            s.radius = value.value("radius", s.radius);
            s.threshold = value.value("threshold", s.threshold);
            e.sharpen = s;
        } else if (key == fx::kVignette && value.is_object()) {
            fx::Vignette v; // defaults for any missing field
            v.on = value.value("on", v.on);
            v.amount = value.value("amount", v.amount);
            v.size = value.value("size", v.size);
            v.softness = value.value("softness", v.softness);
            e.vignette = v;
        } else if (key == fx::kGrain && value.is_object()) {
            fx::Grain g;
            g.on = value.value("on", g.on);
            g.amount = value.value("amount", g.amount);
            g.size = value.value("size", g.size);
            g.colour = value.value("colour", g.colour);
            e.grain = g;
        } else {
            std::fprintf(stderr, "[project] clip effect \"%s\" not known; left out\n", key.c_str());
        }
    }
    e.clamp();
    return e;
}

// "noise": {"mode": "wind" | "windGeneral" | "hiss" | "voice" |
// "voiceAmbience", "strength": 0.7} -- written only when on. "wind" is the
// motorcycle one (it came first).
json noiseToJson(const orbiscore::NoiseReduction &n)
{
    const char *mode = "wind";
    switch (n.mode) {
    case orbiscore::NoiseMode::Wind:
        mode = "windGeneral";
        break;
    case orbiscore::NoiseMode::Hiss:
        mode = "hiss";
        break;
    case orbiscore::NoiseMode::Voice:
        mode = "voice";
        break;
    case orbiscore::NoiseMode::VoiceAmbience:
        mode = "voiceAmbience";
        break;
    default:
        break;
    }
    return json{{"mode", mode}, {"strength", n.strength}};
}

orbiscore::NoiseReduction noiseFromJson(const json &j)
{
    orbiscore::NoiseReduction n; // off unless a known mode is given
    if (!j.is_object())
        return n;
    const std::string mode = j.value("mode", std::string());
    if (mode == "wind")
        n.mode = orbiscore::NoiseMode::MotorcycleWind;
    else if (mode == "windGeneral")
        n.mode = orbiscore::NoiseMode::Wind;
    else if (mode == "hiss")
        n.mode = orbiscore::NoiseMode::Hiss;
    else if (mode == "voice")
        n.mode = orbiscore::NoiseMode::Voice;
    else if (mode == "voiceAmbience")
        n.mode = orbiscore::NoiseMode::VoiceAmbience;
    n.strength = std::clamp(j.value("strength", n.strength), 0.0f, 1.0f);
    return n;
}

json blurRemovalsToJson(const std::vector<privacy::BlurRemoval> &removals)
{
    json arr = json::array();
    for (const privacy::BlurRemoval &r : removals) {
        json path = json::array();
        for (const privacy::BlurRemoval::Point &p : r.path)
            path.push_back({p.tMs, p.dir[0], p.dir[1], p.dir[2]});
        arr.push_back(json{{"fromMs", r.fromMs},
                           {"toMs", r.toMs},
                           {"wholeTrack", r.wholeTrack},
                           {"path", std::move(path)}});
    }
    return arr;
}

// Corner coordinates in millionths (unit vectors: ~0.00006 deg), as
// integers -- a followed plate is a region per frame, and full floats made
// a 20 s plate ~150 KB of project.
json blurAdditionsToJson(const std::vector<privacy::BlurAddition> &additions)
{
    json arr = json::array();
    for (const privacy::BlurAddition &a : additions) {
        json frames = json::array();
        for (const privacy::BlurAddition::Frame &f : a.frames) {
            json jf = json::array({f.tMs, f.kind});
            for (int k = 0; k < 4; ++k)
                for (int i = 0; i < 3; ++i)
                    jf.push_back(std::lround(f.corner[k][i] * 1e6));
            frames.push_back(std::move(jf));
        }
        const char *timing = a.timing == privacy::StitchTiming::Uncorrected ? "uncorrected"
                             : a.timing == privacy::StitchTiming::NoGyro    ? "noGyro"
                                                                            : "corrected";
        arr.push_back(json{{"frames", std::move(frames)}, {"timing", timing}});
    }
    return arr;
}

// Each is a region the user wants hidden, and nothing else in the project
// says it's gone: one that can't be read is an error, never left out.
std::vector<privacy::BlurAddition> blurAdditionsFromJson(const json &list)
{
    const auto damaged = [] {
        return std::runtime_error("a privacy blur put on by hand is damaged (\"added\")");
    };
    std::vector<privacy::BlurAddition> out;
    for (const json &ja : list) {
        if (!ja.is_object() || !ja.contains("frames") || !ja.at("frames").is_array())
            throw damaged();
        privacy::BlurAddition a;
        if (const auto t = ja.find("timing"); t != ja.end() && t->is_string())
            a.timing = *t == "uncorrected" ? privacy::StitchTiming::Uncorrected
                       : *t == "noGyro"    ? privacy::StitchTiming::NoGyro
                                           : privacy::StitchTiming::Corrected;
        for (const json &jf : ja.at("frames")) {
            if (!jf.is_array() || jf.size() != 14 ||
                !std::all_of(jf.begin(), jf.end(), [](const json &v) { return v.is_number(); }))
                throw damaged();
            privacy::BlurAddition::Frame f;
            f.tMs = jf[0].get<int64_t>();
            f.kind = static_cast<uint8_t>(std::clamp(jf[1].get<int>(), 0, 3));
            for (int k = 0; k < 4; ++k)
                for (int i = 0; i < 3; ++i)
                    f.corner[k][i] = static_cast<float>(jf[2 + k * 3 + i].get<double>() * 1e-6);
            if (a.frames.empty() || f.tMs > a.frames.back().tMs)
                a.frames.push_back(f);
        }
        if (!a.frames.empty())
            out.push_back(std::move(a));
    }
    return out;
}

// Malformed entries are skipped (a removal that matches nothing is harmless,
// a dropped one only brings a blur back).
std::vector<privacy::BlurRemoval> blurRemovalsFromJson(const json &j)
{
    std::vector<privacy::BlurRemoval> out;
    if (!j.is_array())
        return out;
    for (const json &jr : j) {
        if (!jr.is_object() || !jr.contains("path") || !jr.at("path").is_array())
            continue;
        privacy::BlurRemoval r;
        r.fromMs = jr.value("fromMs", int64_t(0));
        r.toMs = jr.value("toMs", int64_t(0));
        r.wholeTrack = jr.value("wholeTrack", true);
        for (const json &jp : jr.at("path")) {
            if (!jp.is_array() || jp.size() != 4 || !jp[0].is_number() || !jp[1].is_number() ||
                !jp[2].is_number() || !jp[3].is_number())
                continue;
            privacy::BlurRemoval::Point p;
            p.tMs = jp[0].get<int64_t>();
            for (int k = 0; k < 3; ++k)
                p.dir[k] = jp[k + 1].get<float>();
            r.path.push_back(p);
        }
        if (!r.path.empty())
            out.push_back(std::move(r));
    }
    return out;
}

// Parsed form of one main-track clip, before it's committed to the Timeline
// -- so a malformed file can be rejected without half-destroying the current
// model: the clip, and the sound a project from before version 10 has on it
// (convertClipSound).
struct ParsedClip {
    ClipItem clip;
    double audioGainDb = 0.0;
    bool audioMuted = false;
    int audioTrack = 0;
    orbiscore::NoiseReduction noise;
};

json marksToJson(const QList<qint64> &marks)
{
    json j = json::array();
    for (const qint64 ms : marks)
        j.push_back(ms);
    return j;
}

// Sorted, without duplicates; anything but a number is skipped.
QList<qint64> marksFromJson(const json &j)
{
    QList<qint64> out;
    if (j.is_array())
        for (const json &v : j)
            if (v.is_number())
                out.push_back(v.get<qint64>());
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// `linkedIndex`: the main-track index of the clip it's linked to, -1 if
// none -- ids don't survive a save, indices do.
json trackClipToJson(const TrackClip &c, const QDir *projectDir, int linkedIndex)
{
    const std::string source =
        (projectDir ? storedPath(c.sourcePath, *projectDir) : c.sourcePath).toStdString();
    json j{
        {"source", source},
        {"stream", c.stream},
        {"sourceDurationMs", static_cast<qint64>(c.sourceDurationMs)},
        {"startMs", static_cast<qint64>(c.startMs)},
        {"trimInMs", static_cast<qint64>(c.trimInMs)},
        {"trimOutMs", static_cast<qint64>(c.trimOutMs)},
        {"speed", c.speed},
        {"gainDb", c.gainDb},
        {"muted", c.muted},
        {"fadeInMs", static_cast<qint64>(c.fadeInMs)},
        {"fadeOutMs", static_cast<qint64>(c.fadeOutMs)},
    };
    if (c.noise.mode != orbiscore::NoiseMode::Off)
        j["noise"] = noiseToJson(c.noise);
    if (linkedIndex >= 0) {
        j["linkedClip"] = linkedIndex;
        j["syncOffsetMs"] = static_cast<qint64>(c.syncOffsetMs);
    }
    return j;
}

TrackClip trackClipFromJson(const json &j, const QDir *projectDir)
{
    TrackClip c;
    const QString stored = QString::fromStdString(j.value("source", std::string()));
    c.sourcePath = projectDir ? resolvedPath(stored, *projectDir) : stored;
    c.stream = audioStreamFromJson(j, "stream", -1);
    c.sourceDurationMs = j.value("sourceDurationMs", qint64(0));
    c.startMs = j.value("startMs", qint64(0));
    c.trimInMs = j.value("trimInMs", qint64(0));
    c.trimOutMs = j.value("trimOutMs", c.sourceDurationMs);
    c.speed = j.value("speed", 1.0);
    c.gainDb = j.value("gainDb", 0.0);
    c.muted = j.value("muted", false);
    c.fadeInMs = j.value("fadeInMs", qint64(0));
    c.fadeOutMs = j.value("fadeOutMs", qint64(0));
    if (j.contains("noise"))
        c.noise = noiseFromJson(j.at("noise"));
    c.mediaMissing = !QFileInfo::exists(c.sourcePath);
    // The linked main-track clip's index + 1 for now (0 = none); applyDocument
    // maps it to that clip's new id.
    c.linkedClipId = placeFromJson(j.value("linkedClip", json())) + 1;
    c.syncOffsetMs = j.value("syncOffsetMs", qint64(0));
    return c;
}

json lookToJson(const inset::Look &l)
{
    return json{
        {"centerX", l.centerX}, {"centerY", l.centerY}, {"width", l.width}, {"opacity", l.opacity}};
}

inset::Look lookFromJson(const json &j)
{
    inset::Look l;
    l.centerX = j.value("centerX", l.centerX);
    l.centerY = j.value("centerY", l.centerY);
    l.width = j.value("width", l.width);
    l.opacity = j.value("opacity", l.opacity);
    return l;
}

// A video-track clip: the track-clip fields plus its size and inset.
json colorToJson(uint32_t rgb)
{
    return QStringLiteral("#%1").arg(rgb & 0xffffff, 6, 16, QLatin1Char('0')).toStdString();
}

// "#rrggbb" -> rgb; `fallback` if it isn't one.
uint32_t colorFromJson(const json &j, const char *key, uint32_t fallback)
{
    const QString col = QString::fromStdString(j.value(key, std::string()));
    bool ok = false;
    const uint rgb = col.startsWith(QLatin1Char('#')) ? col.mid(1).toUInt(&ok, 16) : 0;
    return ok ? (rgb & 0xffffff) : fallback;
}

// Only what differs from a plain title (title::Style's defaults) is written:
// a plain one reads in every build since version 12.
json titleToJson(const title::Style &t)
{
    json j{{"text", t.text.toStdString()},
           {"font", t.font.toStdString()},
           {"bold", t.bold},
           {"italic", t.italic},
           {"color", colorToJson(t.rgb)}};
    const title::Style plain;
    if (t.align != plain.align)
        j["align"] = t.align == title::Align::Left ? "left" : "right";
    if (t.lineSpacing != plain.lineSpacing)
        j["lineSpacing"] = t.lineSpacing;
    if (t.letterSpacing != plain.letterSpacing)
        j["letterSpacing"] = t.letterSpacing;
    // Kept while switched off too, so switching on again brings them back.
    if (t.outline != plain.outline)
        j["outline"] = {{"on", t.outline.on},
                        {"width", t.outline.width},
                        {"color", colorToJson(t.outline.rgb)}};
    if (t.shadow != plain.shadow)
        j["shadow"] = {{"on", t.shadow.on},
                       {"color", colorToJson(t.shadow.rgb)},
                       {"opacity", t.shadow.opacity},
                       {"distance", t.shadow.distance},
                       {"blur", t.shadow.blur}};
    if (t.box != plain.box)
        j["box"] = {{"on", t.box.on},
                    {"color", colorToJson(t.box.rgb)},
                    {"opacity", t.box.opacity},
                    {"padding", t.box.padding},
                    {"cornerRadius", t.box.cornerRadius}};
    if (t.hours != plain.hours)
        j["hours"] = t.hours == title::Hours::H24 ? "24" : "12";
    if (t.units.speed != plain.units.speed)
        j["speedUnit"] = "mph";
    if (t.units.altitude != plain.units.altitude)
        j["altitudeUnit"] = "ft";
    return j;
}

// A gauge's whole style: what it reads, its scale, units and colours.
json gaugeToJson(const gauge::Style &g)
{
    static const char *const kinds[] = {"dial", "bar", "tape", "lean", "g", "route"};
    json j{{"kind", kinds[static_cast<int>(g.kind)]},
           {"reads", g.reads == gauge::Reads::Altitude ? "altitude" : "speed"},
           {"min", g.min},
           {"max", g.max},
           {"accent", colorToJson(g.accent)},
           {"face", colorToJson(g.face)},
           {"faceOpacity", g.faceOpacity},
           {"textColor", colorToJson(g.text)},
           {"font", g.font.toStdString()}};
    if (g.units.speed == title::SpeedUnit::Mph)
        j["speedUnit"] = "mph";
    if (g.units.altitude == title::AltitudeUnit::Feet)
        j["altitudeUnit"] = "ft";
    if (g.kind == gauge::Kind::Route) {
        j["view"] = g.routeView == gauge::RouteView::Trip ? "trip" : "ahead";
        j["aheadS"] = g.aheadS;
    }
    return j;
}

gauge::Style gaugeFromJson(const json &j)
{
    gauge::Style g;
    const std::string kind = j.value("kind", std::string());
    g.kind = kind == "bar"     ? gauge::Kind::Bar
             : kind == "tape"  ? gauge::Kind::Tape
             : kind == "lean"  ? gauge::Kind::Lean
             : kind == "g"     ? gauge::Kind::GForce
             : kind == "route" ? gauge::Kind::Route
                               : gauge::Kind::Dial;
    g.reads = j.value("reads", std::string()) == "altitude" ? gauge::Reads::Altitude
                                                            : gauge::Reads::Speed;
    g.units.speed = j.value("speedUnit", std::string()) == "mph" ? title::SpeedUnit::Mph
                                                                 : title::SpeedUnit::Kmh;
    g.units.altitude = j.value("altitudeUnit", std::string()) == "ft" ? title::AltitudeUnit::Feet
                                                                      : title::AltitudeUnit::Metres;
    g.routeView =
        j.value("view", std::string()) == "trip" ? gauge::RouteView::Trip : gauge::RouteView::Ahead;
    g.aheadS = j.value("aheadS", g.aheadS);
    g.min = j.value("min", g.min);
    g.max = j.value("max", g.max);
    g.accent = colorFromJson(j, "accent", g.accent);
    g.face = colorFromJson(j, "face", g.face);
    g.faceOpacity = j.value("faceOpacity", g.faceOpacity);
    g.text = colorFromJson(j, "textColor", g.text);
    g.font = QString::fromStdString(j.value("font", g.font.toStdString()));
    return g.clamped();
}

// Is the title drawn other than a plain one (kTitleLookFormatVersion)? An
// outline, shadow or box that's off isn't drawn: an older build shows it
// right.
bool styledTitle(const title::Style &t)
{
    const title::Style plain;
    return t.align != plain.align || t.lineSpacing != plain.lineSpacing ||
           t.letterSpacing != plain.letterSpacing || t.outline.on || t.shadow.on || t.box.on;
}

// `version` is the file's: before kClockFormatVersion a brace was just a
// brace, and is escaped so it stays one (title::escapeBraces).
title::Style titleFromJson(const json &j, int version)
{
    title::Style t;
    t.text = QString::fromStdString(j.value("text", std::string()));
    if (version < Project::kClockFormatVersion)
        t.text = title::escapeBraces(t.text);
    t.font = QString::fromStdString(j.value("font", t.font.toStdString()));
    t.bold = j.value("bold", t.bold);
    t.italic = j.value("italic", t.italic);
    t.rgb = colorFromJson(j, "color", t.rgb);
    const std::string align = j.value("align", std::string());
    t.align = align == "left"    ? title::Align::Left
              : align == "right" ? title::Align::Right
                                 : title::Align::Centre;
    t.lineSpacing = j.value("lineSpacing", t.lineSpacing);
    t.letterSpacing = j.value("letterSpacing", t.letterSpacing);
    const std::string hours = j.value("hours", std::string());
    t.hours = hours == "24"   ? title::Hours::H24
              : hours == "12" ? title::Hours::H12
                              : title::Hours::System;
    t.units.speed = j.value("speedUnit", std::string()) == "mph" ? title::SpeedUnit::Mph
                                                                 : title::SpeedUnit::Kmh;
    t.units.altitude = j.value("altitudeUnit", std::string()) == "ft" ? title::AltitudeUnit::Feet
                                                                      : title::AltitudeUnit::Metres;
    if (j.contains("outline") && j.at("outline").is_object()) {
        const json &o = j.at("outline");
        t.outline.on = o.value("on", true);
        t.outline.width = o.value("width", t.outline.width);
        t.outline.rgb = colorFromJson(o, "color", t.outline.rgb);
    }
    if (j.contains("shadow") && j.at("shadow").is_object()) {
        const json &o = j.at("shadow");
        t.shadow.on = o.value("on", true);
        t.shadow.rgb = colorFromJson(o, "color", t.shadow.rgb);
        t.shadow.opacity = o.value("opacity", t.shadow.opacity);
        t.shadow.distance = o.value("distance", t.shadow.distance);
        t.shadow.blur = o.value("blur", t.shadow.blur);
    }
    if (j.contains("box") && j.at("box").is_object()) {
        const json &o = j.at("box");
        t.box.on = o.value("on", true);
        t.box.rgb = colorFromJson(o, "color", t.box.rgb);
        t.box.opacity = o.value("opacity", t.box.opacity);
        t.box.padding = o.value("padding", t.box.padding);
        t.box.cornerRadius = o.value("cornerRadius", t.box.cornerRadius);
    }
    return t.clamped();
}

// How a clip comes on and goes off: only the parts it has.
json motionToJson(const inset::Motion &m)
{
    const auto part = [](const inset::Motion::Part &p) {
        json j{{"kind", p.kind == inset::Motion::Kind::Pop    ? "pop"
                        : p.kind == inset::Motion::Kind::Type ? "type"
                                                              : "slide"},
               {"ms", static_cast<qint64>(p.ms)}};
        if (p.kind == inset::Motion::Kind::Slide)
            j["side"] = p.side == inset::Motion::Side::Left    ? "left"
                        : p.side == inset::Motion::Side::Right ? "right"
                        : p.side == inset::Motion::Side::Top   ? "top"
                                                               : "bottom";
        return j;
    };
    json j = json::object();
    if (m.in.kind != inset::Motion::Kind::None)
        j["in"] = part(m.in);
    if (m.out.kind != inset::Motion::Kind::None)
        j["out"] = part(m.out);
    return j;
}

inset::Motion motionFromJson(const json &j)
{
    const auto part = [&j](const char *key) {
        inset::Motion::Part p;
        if (!j.contains(key) || !j.at(key).is_object())
            return p;
        const json &o = j.at(key);
        const std::string kind = o.value("kind", std::string());
        p.kind = kind == "slide"  ? inset::Motion::Kind::Slide
                 : kind == "pop"  ? inset::Motion::Kind::Pop
                 : kind == "type" ? inset::Motion::Kind::Type
                                  : inset::Motion::Kind::None;
        const std::string side = o.value("side", std::string());
        p.side = side == "right"    ? inset::Motion::Side::Right
                 : side == "top"    ? inset::Motion::Side::Top
                 : side == "bottom" ? inset::Motion::Side::Bottom
                                    : inset::Motion::Side::Left;
        p.ms = o.value("ms", p.ms);
        return p;
    };
    inset::Motion m;
    m.in = part("in");
    m.out = part("out");
    return m.clamped();
}

// A video-track clip: the track-clip fields plus its size and inset; a
// title has its style instead of a source and size.
json videoClipToJson(const TrackClip &c, const QDir *projectDir)
{
    json j = trackClipToJson(c, projectDir, -1);
    j.erase("stream");
    j.erase("gainDb");
    j.erase("muted");
    j.erase("noise");
    if (c.isTitle()) {
        j.erase("source");
        j["title"] = titleToJson(*c.title);
    } else if (c.isGauge()) {
        j.erase("source");
        j["gauge"] = gaugeToJson(*c.gauge);
    } else {
        j["sourceWidth"] = c.sourceWidth;
        j["sourceHeight"] = c.sourceHeight;
    }
    json in = lookToJson(c.look);
    in["cornerRadius"] = c.frame.cornerRadius;
    in["borderWidth"] = c.frame.borderWidth;
    in["borderColor"] = colorToJson(c.frame.borderRgb);
    j["inset"] = std::move(in);
    json keys = json::array();
    for (const InsetKey &k : c.insetKeys.keys()) {
        json jk = lookToJson(k.look);
        jk["tMs"] = static_cast<qint64>(k.timeMs);
        if (k.ease != keytrack::Ease::Linear)
            jk["ease"] = keytrack::easeName(k.ease);
        keys.push_back(std::move(jk));
    }
    j["insetKeys"] = std::move(keys);
    if (!c.motion.isNone())
        j["motion"] = motionToJson(c.motion);
    return j;
}

TrackClip videoClipFromJson(const json &j, const QDir *projectDir, int version)
{
    TrackClip c = trackClipFromJson(j, projectDir);
    c.stream = -1;
    c.linkedClipId = 0;
    c.sourceWidth = j.value("sourceWidth", 0);
    c.sourceHeight = j.value("sourceHeight", 0);
    if (j.contains("title") && j.at("title").is_object()) {
        c.title = titleFromJson(j.at("title"), version);
        c.sourcePath.clear();
        c.mediaMissing = false;
    } else if (j.contains("gauge") && j.at("gauge").is_object()) {
        c.gauge = gaugeFromJson(j.at("gauge"));
        c.sourcePath.clear();
        c.mediaMissing = false;
    }
    if (j.contains("inset") && j.at("inset").is_object()) {
        const json &in = j.at("inset");
        c.look = lookFromJson(in);
        c.frame.cornerRadius = in.value("cornerRadius", c.frame.cornerRadius);
        c.frame.borderWidth = in.value("borderWidth", c.frame.borderWidth);
        c.frame.borderRgb = colorFromJson(in, "borderColor", c.frame.borderRgb);
    }
    if (j.contains("insetKeys") && j.at("insetKeys").is_array()) {
        for (const json &jk : j.at("insetKeys"))
            c.insetKeys.upsert(jk.value("tMs", qint64(0)), lookFromJson(jk), 0,
                               keytrack::easeFromName(jk.value("ease", std::string())));
    }
    if (j.contains("motion") && j.at("motion").is_object())
        c.motion = motionFromJson(j.at("motion"));
    return c;
}

const char *mediaKindName(MediaItem::Kind kind)
{
    switch (kind) {
    case MediaItem::Kind::Clip360:
        return "360";
    case MediaItem::Kind::Video:
        return "video";
    case MediaItem::Kind::Audio:
        break;
    }
    return "audio";
}

// What the clips written so far use that an older build can't read: the
// version the project is written at follows from it (buildDocument).
struct ClipFeatures {
    bool flat = false;
    bool lut = false;
    bool directionLock = false;
    bool split = false;
    bool insetPane = false;  // a split with a small pane over a large one
    bool reframeKey = false; // keys hold the diagonal field of view
    bool keyGroup = false;   // a clip has a keyframe group
    bool smooth = false;     // a move between two keys is Smooth
    bool viewShape = false;  // a key's distortion past 1, Natural or Fisheye
    bool effect = false;     // a clip with a video effect
    bool mark = false;       // a mark of the user's, or a hidden camera one
    bool name = false;       // a name (ClipItem::name)
};

// A clip and its edits: all it has but its id and what belongs to its file
// (stitch settings, measured values), which is the caller's to write.
// `projectDir` as buildDocument's.
json clipToJson(const ClipItem &c, const QDir *projectDir, ClipFeatures &used)
{
    json j = {
        {"source",
         (projectDir ? storedPath(c.sourcePath, *projectDir) : c.sourcePath).toStdString()},
        {"trimInMs", static_cast<qint64>(c.trimInMs)},
        {"trimOutMs", static_cast<qint64>(c.trimOutMs)},
        {"sourceDurationMs", static_cast<qint64>(c.sourceDurationMs)},
        {"fps", c.fps},
        {"sourceWidth", c.sourceWidth},
        {"sourceHeight", c.sourceHeight},
        {"color", colorGradeToJson(c.color, projectDir)},
        {"speed", c.speed},
    };
    used.lut = used.lut || !c.color.lut.isEmpty();
    if (!c.name.isEmpty()) {
        j["name"] = c.name.toStdString();
        used.name = true;
    }
    if (!c.effects.isEmpty()) {
        j["effects"] = effectsToJson(c.effects, projectDir);
        used.effect = true;
    }
    if (!c.marks.isEmpty()) {
        j["marks"] = marksToJson(c.marks);
        used.mark = true;
    }
    if (c.flat) {
        used.flat = true;
        j["flat"] = true;
        if (c.fit == ClipItem::Fit::Fill)
            j["fit"] = "fill";
        return j;
    }

    j["reframe"] = reframeToJson(c.reframe);
    j["stabilization"] = stabilizationToJson(c.stabilization);
    used.directionLock = used.directionLock || c.stabilization.lockDirection ||
                         c.stabilization.mode == orbiscore::StabMode::DirectionLock;
    // The split, with every pane camera (kept ones of a smaller layout
    // too); absent when there's neither.
    const bool paneKeys = std::any_of(c.panes.begin(), c.panes.end(),
                                      [](const ReframeTrack &t) { return !t.isEmpty(); });
    used.reframeKey = used.reframeKey || paneKeys || !c.reframe.isEmpty();
    const auto hasGroup = [](const ReframeTrack &t) {
        return std::any_of(t.keys().begin(), t.keys().end(),
                           [](const ReframeKey &k) { return k.group > 0; });
    };
    used.keyGroup = used.keyGroup || hasGroup(c.reframe) ||
                    std::any_of(c.panes.begin(), c.panes.end(), hasGroup);
    const auto movesSmoothly = [](const ReframeTrack &t) {
        const QList<int> groups = t.groupIds();
        return keytrack::movesSmoothly(t.keys()) ||
               std::any_of(groups.begin(), groups.end(),
                           [&](int g) { return keytrack::movesSmoothly(t.groupOffsetKeys(g)); });
    };
    used.smooth = used.smooth || movesSmoothly(c.reframe) ||
                  std::any_of(c.panes.begin(), c.panes.end(), movesSmoothly);
    const auto hasViewShape = [](const ReframeTrack &t) {
        return std::any_of(t.keys().begin(), t.keys().end(), [](const ReframeKey &k) {
            return k.pose.distortion > 1.0f || k.pose.panini > 0.0f || k.pose.fisheye > 0.0f;
        });
    };
    used.viewShape = used.viewShape || hasViewShape(c.reframe) ||
                     std::any_of(c.panes.begin(), c.panes.end(), hasViewShape);
    if (c.split.isSplit() || paneKeys) {
        json jp = json::array();
        for (const ReframeTrack &t : c.panes)
            jp.push_back(reframeToJson(t));
        json &js = j["split"] = json{{"layout", pane::layoutName(c.split.layout)},
                                     {"gap", c.split.gap},
                                     {"gapColor", colorToJson(c.split.gapRgb)},
                                     {"panes", std::move(jp)}};
        const bool inset = c.split.layout == pane::Layout::Inset;
        if (inset || c.split.insetSize != pane::Split::kDefaultInsetSize ||
            c.split.insetCorner != pane::Corner::BottomRight) {
            js["insetSize"] = c.split.insetSize;
            js["insetCorner"] = pane::cornerName(c.split.insetCorner);
        }
        used.split = used.split || c.split.isSplit();
        used.insetPane = used.insetPane || inset;
    }
    if (c.blurPlates || !c.plateScan.isEmpty() || !c.blurRemovals.empty() ||
        !c.blurAdditions.empty()) {
        json &jp = j["privacy"] = json::object();
        if (c.blurPlates)
            jp["plates"] = true;
        if (!c.plateScan.isEmpty())
            jp["scan"] = c.plateScan.toStdString();
        if (!c.blurRemovals.empty())
            jp["removed"] = blurRemovalsToJson(c.blurRemovals);
        if (!c.blurAdditions.empty())
            jp["added"] = blurAdditionsToJson(c.blurAdditions);
    }
    if (!c.hiddenMarks.isEmpty()) {
        j["hiddenMarks"] = marksToJson(c.hiddenMarks);
        used.mark = true;
    }
    return j;
}

// What reading a clip takes from the rest of the document.
struct ClipContext {
    int version = 0;
    const QDir *projectDir = nullptr;    // as applyDocument's
    OutputSettings output;               // an older key's view is relative to its aspect
    orbiscore::StabConfig stabilization; // version 8's, for every clip
    stitch::PreviewStitchConfig stitch;  // a clip's without its own
};

// The keys of one pane's camera, read from `j` (reframeToJson's), into `c`.
void paneKeysFromJson(const json &j, const ClipContext &ctx, double aspect, ClipItem &c, int pane)
{
    const std::vector<ReframeKey> keys = reframeKeysFromJson(j, ctx.version, aspect);
    const QMap<int, QList<OffsetKey>> groups = reframeGroupsFromJson(j);
    if (c.flat)
        return;
    ReframeTrack &track = c.paneTrack(pane);
    for (const ReframeKey &k : keys)
        track.setKey(k.timeMs, k.pose, k.ease, c.frameDurationMs());
    // Groups after the keys are in (an offset needs its group's keys); the
    // ids are the file's, the load gives them the track's own. A group with
    // no offset keys of its own still keeps its keys together.
    QList<int> groupIds;
    for (const ReframeKey &k : keys)
        if (k.group > 0 && !groupIds.contains(k.group))
            groupIds.append(k.group);
    for (const int fileGroup : groupIds) {
        QList<qint64> times;
        for (const ReframeKey &k : keys)
            if (k.group == fileGroup)
                times.append(k.timeMs);
        if (const int group = c.addReframeGroup(times, pane))
            track.setGroupOffsetKeys(group, groups.value(fileGroup));
    }
}

// The clip clipToJson wrote, with its file's stitch settings and measured
// values where they're written beside it. Throws on what can't be read;
// false, with *error, for a clip without a frame rate.
bool clipFromJson(const json &jc, const ClipContext &ctx, ClipItem &c, QString *error)
{
    const QString stored = QString::fromStdString(jc.value("source", std::string()));
    c.sourcePath = ctx.projectDir ? resolvedPath(stored, *ctx.projectDir) : stored;
    c.name = QString::fromStdString(jc.value("name", std::string()));
    c.sourceDurationMs = std::max<qint64>(0, jc.value("sourceDurationMs", qint64(0)));
    c.fps = jc.value("fps", 0.0);
    if (!(c.fps > 0.0)) {
        if (error)
            *error = QStringLiteral("clip %1 has no frame rate").arg(stored);
        return false;
    }
    c.sourceWidth = jc.value("sourceWidth", 0);
    c.sourceHeight = jc.value("sourceHeight", 0);
    c.flat = jc.value("flat", false);
    c.mediaMissing = !QFileInfo::exists(c.sourcePath);
    c.resetEditsToFullSource();
    // The saved range as it is: one from before trims landed on frames keeps
    // its place, and so its export.
    c.setTrims(jc.value("trimInMs", qint64(0)), jc.value("trimOutMs", c.sourceDurationMs));
    if (jc.contains("color"))
        c.setColorGrade(colorGradeFromJson(jc.at("color"), ctx.projectDir));
    if (jc.contains("effects"))
        c.setEffects(effectsFromJson(jc.at("effects"), ctx.projectDir));
    c.setSpeed(jc.value("speed", 1.0));
    if (c.flat && jc.value("fit", std::string()) == "fill")
        c.setFit(ClipItem::Fit::Fill);
    if (jc.contains("marks"))
        for (const qint64 ms : marksFromJson(jc.at("marks")))
            c.addMark(ms);
    if (jc.contains("hiddenMarks"))
        for (const qint64 ms : marksFromJson(jc.at("hiddenMarks")))
            c.setMarkHidden(ms, true);
    c.setStabilization(ctx.version >= 9 && jc.contains("stabilization")
                           ? stabilizationFromJson(jc.at("stabilization"))
                           : ctx.stabilization);
    if (jc.contains("privacy")) {
        const json &jp = jc.at("privacy");
        if (!jp.is_object())
            throw std::runtime_error("a clip's privacy blur is damaged (\"privacy\")");
        c.setBlurPlates(jp.value("plates", false));
        c.setPlateScan(QString::fromStdString(jp.value("scan", std::string())));
        if (jp.contains("removed"))
            c.setBlurRemovals(blurRemovalsFromJson(jp.at("removed")));
        c.setBlurAdditions(blurAdditionsFromJson(listAt(jp, "added")));
    }
    // Before per-clip stitch settings: the project's, for every clip.
    c.sourceStitch.lensGuard = ctx.stitch.lensGuard;
    c.sourceStitch.stitchMethod = ctx.stitch.method;
    if (jc.contains("stitch"))
        sourceStitchFromJson(jc.at("stitch"), c.sourceStitch);
    // The sync fine-tune is measured on top of the camera's own timing;
    // "syncAdjustMs" was measured against an older timing (no frame's
    // exposure in it), so it's left out and the clip measured again -- and a
    // build that knows only that key measures again too, rather than read
    // this one against its own.
    if (jc.contains("syncFineTuneMs") && jc.at("syncFineTuneMs").is_number())
        c.measured.syncAdjustMs = jc.at("syncFineTuneMs").get<double>();
    if (jc.contains("seamAdjust"))
        seamAdjustFromJson(jc.at("seamAdjust"), c.measured.seamCorrection,
                           c.measured.seamAdjustGuard);
    if (jc.contains("lensColour"))
        lensColourFromJson(jc.at("lensColour"), c.measured.lensColour, c.measured.lensColourGuard);
    const double outAspect = double(ctx.output.width) / double(std::max(1, ctx.output.height));
    if (jc.contains("reframe"))
        paneKeysFromJson(jc.at("reframe"), ctx, outAspect, c, 0);
    if (jc.contains("split") && jc.at("split").is_object()) {
        const json &js = jc.at("split");
        pane::Split split;
        split.layout = pane::layoutFromName(js.value("layout", std::string()).c_str());
        split.gap = js.value("gap", split.gap);
        split.gapRgb = colorFromJson(js, "gapColor", split.gapRgb);
        split.insetSize = js.value("insetSize", split.insetSize);
        split.insetCorner = pane::cornerFromName(js.value("insetCorner", std::string()).c_str());
        // A pane's keys are relative to its own aspect.
        const std::vector<pane::Rect> rects =
            pane::rects(split, ctx.output.width, ctx.output.height);
        if (js.contains("panes") && js.at("panes").is_array())
            for (size_t i = 0; i < js.at("panes").size() && i < c.panes.size(); ++i)
                paneKeysFromJson(js.at("panes")[i], ctx,
                                 i + 1 < rects.size() ? rects[i + 1].aspect() : outAspect, c,
                                 static_cast<int>(i) + 1);
        c.setSplit(split);
    }
    return true;
}

// A project from before version 10 (see kFormatVersion).
void convertClipSound(Timeline *timeline, const std::function<int(const QString &)> &counter,
                      const std::vector<ParsedClip> &parsed, const std::vector<int> &clipIds,
                      bool mainMuted)
{
    // Each clip played one of its streams itself (pc.audioTrack): now every
    // stream is a linked clip on its stream track. The one it played gets
    // its level, mute and noise reduction (and the video track's "M"); the
    // others are muted, so the project sounds as it did. A stream already put
    // on a track by hand ("Put the other mic on an audio track") moves to its
    // stream track too, with its track's level and mute folded into its own;
    // a track left empty by that goes.
    QList<int> emptied;
    for (size_t i = 0; i < parsed.size() && i < clipIds.size(); ++i) {
        const ParsedClip &pc = parsed[i];
        struct Placed {
            int id, stream;
            double gainDb;
            bool muted;
        };
        QList<Placed> placed; // its streams on free tracks
        int streams = counter && !pc.clip.mediaMissing ? counter(pc.clip.sourcePath)
                                                       : std::max(1, pc.audioTrack + 1);
        for (int t = 0; t < timeline->trackCount(); ++t) {
            const Track &track = timeline->trackAt(t);
            if (track.kind != Track::Kind::Audio || track.role != Track::Role::Free)
                continue;
            for (const TrackClip &a : track.clips)
                if (a.linkedClipId == clipIds[i] && a.stream >= 0) {
                    placed.append(
                        {a.id, a.stream, a.gainDb + track.gainDb, a.muted || track.muted});
                    if (!emptied.contains(track.id))
                        emptied.append(track.id);
                    if (pc.clip.mediaMissing || !counter)
                        streams = std::max(streams, a.stream + 1);
                }
        }
        for (const Placed &a : placed) {
            const Track::Role role = Track::roleOfStream(a.stream, streams);
            if (role == Track::Role::Free)
                continue;
            int trackId = timeline->streamTrackId(role);
            if (!trackId)
                trackId = timeline->addTrack(Track::Kind::Audio, QString(), role);
            const TrackClip *c = timeline->trackClipById(a.id);
            timeline->moveTrackClip(a.id, trackId, c ? c->startMs : 0);
            timeline->setAudioClipLevel(a.id, a.gainDb, a.muted);
        }

        const QList<int> ids = timeline->addClipSound(clipIds[i], streams);
        const int picked = pc.audioTrack < streams ? pc.audioTrack : 0;
        for (int s = 0; s < ids.size(); ++s) {
            if (!ids[s])
                continue;
            if (s == picked) {
                timeline->setAudioClipLevel(ids[s], pc.audioGainDb, pc.audioMuted || mainMuted);
                timeline->setAudioClipNoise(ids[s], pc.noise);
            } else {
                timeline->setAudioClipLevel(ids[s], 0.0, true);
            }
        }
    }
    for (int trackId : emptied)
        if (const Track *t = timeline->trackById(trackId); t && t->clips.isEmpty())
            timeline->removeTrack(trackId);
}

} // namespace

Project::Project(QObject *parent)
    : QObject(parent)
    , m_timeline(new Timeline(this))
    , m_mediaPool(new MediaPool(this))
{
    connect(m_mediaPool, &MediaPool::changed, this, [this] {
        if (m_rebuilding)
            return;
        setModified(true);
        onUndoableEdited();
    });
    connect(m_mediaPool, &MediaPool::clipEdited, this, [this] {
        if (m_rebuilding)
            return;
        setModified(true);
        onUndoableEdited();
    });
    // A clip of a recording with a part gone plays the rest.
    connect(m_mediaPool, &MediaPool::changed, this, [this] {
        if (!m_rebuilding)
            applySourceGaps();
    });
    connect(m_timeline, &Timeline::clipInserted, this, [this] {
        if (!m_rebuilding)
            applySourceGaps();
    });
    // Whatever goes on the timeline is in the pool too.
    connect(m_timeline, &Timeline::clipInserted, this, [this] { addTimelineSourcesToPool(); });
    connect(m_timeline, &Timeline::tracksChanged, this, [this] { addTimelineSourcesToPool(); });
    // A file's stitch settings are its pool item's (MediaItem::stitch); its
    // clips carry a copy, kept in step here: a change to the file's goes
    // onto its clips, and a new clip takes them.
    connect(m_mediaPool, &MediaPool::stitchChanged, this, [this](const QString &path) {
        if (m_rebuilding)
            return;
        if (const MediaItem *m = m_mediaPool->item(path); m && m->stitch)
            m_timeline->setSourceStitch(path, *m->stitch);
    });
    connect(m_timeline, &Timeline::clipInserted, this, [this](int index) {
        if (!m_rebuilding)
            stitchNewClip(index);
    });

    const auto edited = [this] {
        onTimelineEdited();
        onUndoableEdited();
    };
    connect(m_timeline, &Timeline::clipInserted, this, edited);
    connect(m_timeline, &Timeline::clipRemoved, this, edited);
    connect(m_timeline, &Timeline::clipsReordered, this, edited);
    connect(m_timeline, &Timeline::clipTrimChanged, this, edited);
    connect(m_timeline, &Timeline::clipReframeChanged, this, edited);
    connect(m_timeline, &Timeline::clipColorChanged, this, edited);
    connect(m_timeline, &Timeline::clipEffectsChanged, this, edited);
    connect(m_timeline, &Timeline::clipStabilizationChanged, this, edited);
    connect(m_timeline, &Timeline::clipPrivacyChanged, this, edited);
    connect(m_timeline, &Timeline::clipSpeedChanged, this, edited);
    connect(m_timeline, &Timeline::clipMarksChanged, this, edited);
    connect(m_timeline, &Timeline::clipNameChanged, this, edited);
    connect(m_mediaPool, &MediaPool::clipRenamed, m_timeline, &Timeline::renameClipsFrom);
    connect(m_timeline, &Timeline::clipStitchChanged, this, edited);
    connect(m_timeline, &Timeline::tracksChanged, this, edited);
    connect(m_timeline, &Timeline::transitionsChanged, this, edited);
    // A measured sync or seam fine-tune is saved with the project but isn't
    // an edit: nothing to undo, and not an unsaved change.
    connect(m_timeline, &Timeline::clipSyncChanged, this, [this](int id) { onMeasured(id); });
    connect(m_timeline, &Timeline::clipSeamChanged, this, [this](int id) { onMeasured(id); });

    m_undoDebounce.setSingleShot(true);
    connect(&m_undoDebounce, &QTimer::timeout, this, &Project::commitPendingUndoPoint);
    m_lastSettledSnapshot = snapshot(); // baseline for the empty starting project
}

void Project::applySourceGaps()
{
    QHash<QString, QList<SourceGap>> gaps;
    for (const MediaItem &m : m_mediaPool->items())
        if (m.kind == MediaItem::Kind::Clip360)
            gaps.insert(m.path, m.gaps());
    m_timeline->setSourceGaps(gaps);
}

void Project::addTimelineSourcesToPool(bool rebuilt)
{
    // Mid-rebuild the timeline is half old, half new (clear() empties the
    // tracks before the clips): the rebuild calls this once at its end.
    if (m_rebuilding && !rebuilt)
        return;
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem &c = m_timeline->clipAt(i);
        if (!m_mediaPool->contains(c.sourcePath))
            m_mediaPool->add({c.sourcePath,
                              c.flat ? MediaItem::Kind::Video : MediaItem::Kind::Clip360,
                              c.sourceDurationMs, c.sourceWidth, c.sourceHeight, c.fps});
    }
    for (int i = 0; i < m_timeline->trackCount(); ++i) {
        const Track &t = m_timeline->trackAt(i);
        const bool video = t.kind == Track::Kind::Video;
        for (const TrackClip &c : t.clips) {
            if (c.isDrawn() || m_mediaPool->contains(c.sourcePath))
                continue;
            // A camera mic on an audio track is the .insv's sound: the pool
            // lists the clip, whose duration and size the main track knows.
            MediaItem m{c.sourcePath, video ? MediaItem::Kind::Video : MediaItem::Kind::Audio,
                        c.sourceDurationMs};
            if (video) {
                m.width = c.sourceWidth;
                m.height = c.sourceHeight;
            } else if (media::kindForPath(c.sourcePath) == MediaItem::Kind::Clip360) {
                m.kind = MediaItem::Kind::Clip360;
                for (int j = 0; j < m_timeline->count(); ++j)
                    if (m_timeline->clipAt(j).sourcePath == c.sourcePath) {
                        const ClipItem &v = m_timeline->clipAt(j);
                        m.width = v.sourceWidth;
                        m.height = v.sourceHeight;
                        m.fps = v.fps;
                        break;
                    }
            }
            m_mediaPool->add(m);
        }
    }
}

int Project::relinkMedia(const QString &from, const MediaItem &to)
{
    // The pool first: the timeline's change notices add sources missing from
    // it, and `to` is there by then.
    m_mediaPool->relink(from, to);
    const int changed = m_timeline->relinkSource(from, to.path);
    // What was measured from it is the file's, wherever it is now -- and
    // where it was too while it's still there: an undo goes back to it.
    if (const auto it = m_measured.find(from); it != m_measured.end() && to.path != from) {
        if (!m_measured.contains(to.path))
            m_measured.insert(to.path, Measured(*it));
        if (!QFileInfo::exists(from))
            m_measured.remove(from);
    }
    // Clips of the two files, now one, stitch alike: the file's.
    if (const MediaItem *m = m_mediaPool->item(to.path); m && m->stitch)
        m_timeline->setSourceStitch(to.path, *m->stitch);
    return changed;
}

void Project::setStitchDefaults(std::function<SourceStitch(const QString &)> defaults)
{
    m_stitchDefaults = std::move(defaults);
}

SourceStitch Project::fileStitch(const QString &path) const
{
    if (const MediaItem *m = m_mediaPool->item(path); m && m->stitch)
        return *m->stitch;
    return m_stitchDefaults ? m_stitchDefaults(path) : SourceStitch{};
}

void Project::stitchNewClip(int index)
{
    if (index < 0 || index >= m_timeline->count() || m_timeline->clipAt(index).flat)
        return;
    const QString path = m_timeline->clipAt(index).sourcePath;
    const MediaItem *m = m_mediaPool->item(path);
    if (!m || m->kind != MediaItem::Kind::Clip360)
        return;
    const SourceStitch stitch = m->stitch          ? *m->stitch
                                : m_stitchDefaults ? m_stitchDefaults(path)
                                                   : m_timeline->clipAt(index).sourceStitch;
    // Both, not one through the other: the pool's notice isn't passed on
    // while rebuilding (resetWithClip).
    m_mediaPool->setStitch(path, stitch);
    m_timeline->setSourceStitch(path, stitch);
    measuredOntoClips(path); // measured in its preview, say
}

void Project::takeTimelineStitch()
{
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem &c = m_timeline->clipAt(i);
        if (!c.flat)
            m_mediaPool->setStitch(c.sourcePath, c.sourceStitch);
    }
}

Project::MediaRecheck Project::recheckMissingMedia()
{
    // One look per file; the pool lists every timeline source, but a clip
    // checked here doesn't depend on that.
    QHash<QString, bool> missing;
    MediaRecheck r;
    const auto look = [&](const QString &path) {
        if (path.isEmpty() || missing.contains(path))
            return;
        const QFileInfo fi(path);
        missing.insert(path, !fi.exists());
        if (!fi.exists()) {
            m_mediaStamps.remove(path);
            return;
        }
        const FileStamp stamp{fi.size(), fi.lastModified().toMSecsSinceEpoch()};
        const auto it = m_mediaStamps.find(path);
        if (it == m_mediaStamps.end()) {
            m_mediaStamps.insert(path, stamp);
        } else if (!(*it == stamp)) {
            *it = stamp;
            r.replaced << path;
        }
    };
    for (const MediaItem &m : m_mediaPool->items()) {
        for (const QString &f : m.files())
            look(f);
        for (const QString &f : m.partFiles())
            look(f);
    }
    for (int i = 0; i < m_timeline->count(); ++i)
        look(m_timeline->clipAt(i).sourcePath);
    for (int i = 0; i < m_timeline->trackCount(); ++i)
        for (const TrackClip &c : m_timeline->trackAt(i).clips)
            look(c.sourcePath);
    // Files no longer in the project: a stamp kept for one would call it
    // replaced when it's added again.
    m_mediaStamps.removeIf([&](const auto &it) { return !missing.contains(it.key()); });
    // A take is its clip file and its other files: gone if any of them is,
    // replaced if any of them was. Reported by the clip file, which is what
    // everything else keys by.
    for (const MediaItem &m : m_mediaPool->items()) {
        for (const QString &f : m.companions) {
            if (missing.value(f))
                missing[m.path] = true;
            if (r.replaced.removeAll(f) > 0 && !r.replaced.contains(m.path))
                r.replaced << m.path;
        }
    }

    // A part of a split recording gone or back: reported by its own file.
    // What was read from the clip (its decoders, its IMU, its waveform) had
    // the parts of then, so the clip counts as replaced.
    for (const MediaItem &m : m_mediaPool->items()) {
        for (const MediaItem::Part &p : m.parts) {
            if (p.path == m.path)
                continue;
            const auto it = missing.constFind(p.path);
            if (it != missing.cend() && *it != p.missing) {
                (*it ? r.gone : r.back) << p.path;
                if (!r.replaced.contains(m.path))
                    r.replaced << m.path;
            }
            if (r.replaced.removeAll(p.path) > 0 && !r.replaced.contains(m.path))
                r.replaced << m.path;
        }
    }

    QSet<QString> changed;
    QHash<QString, bool> wasMissing;
    for (const MediaItem &m : m_mediaPool->items())
        wasMissing.insert(m.path, m.missing);
    for (const QString &path : m_mediaPool->setMissing(missing))
        if (wasMissing.value(path) != missing.value(path, wasMissing.value(path)))
            changed.insert(path);
    for (const QString &path : m_timeline->setSourcesMissing(missing))
        changed.insert(path);
    for (const QString &path : changed)
        (missing.value(path) ? r.gone : r.back) << path;
    applySourceGaps();
    return r;
}

void Project::onTimelineEdited()
{
    if (!m_rebuilding)
        setModified(true);
}

namespace {

// What a seam fine-tune or lens colour was measured through: the clip's lens
// calibration and lens guard. With either one different it doesn't hold.
std::string measuredStitchKey(const std::optional<stitch::LensCalibration> &calibration,
                              stitch::PreviewStitchConfig::LensGuard guard)
{
    return (calibration ? lenscal::ToJson(*calibration).dump() : std::string()) + '\n' +
           lensGuardName(guard);
}

// Clip `jc`'s lens calibration in a project document.
std::optional<stitch::LensCalibration> clipCalibration(const json &jc)
{
    if (jc.contains("stitch") && jc.at("stitch").is_object() &&
        jc.at("stitch").contains("calibration"))
        return lenscal::FromJson(jc.at("stitch").at("calibration"));
    return std::nullopt;
}

// The same for clip `jc` of a project document, as the reader takes it:
// `projectGuard` unless the clip has its own.
std::string measuredStitchKey(const json &jc, stitch::PreviewStitchConfig::LensGuard projectGuard)
{
    if (jc.contains("stitch") && jc.at("stitch").is_object())
        lensGuardFromJson(jc.at("stitch"), projectGuard);
    return measuredStitchKey(clipCalibration(jc), projectGuard);
}

// A clip's keys of measured values in a project document.
constexpr const char *kMeasuredKeys[] = {"syncFineTuneMs", "syncAdjustMs", "seamAdjust",
                                         "lensColour"};
// A media item's (a 360 file without timeline clips).
constexpr const char *kMediaMeasuredKey = "measured";

// A media item's measured values ("measured"), for a 360 file without
// timeline clips: its sync fine-tune, and every seam fine-tune and lens
// colour kept for it, each with the lens calibration it was measured through
// ("calibration"; none: the file's) -- the file's stitch settings may have
// changed since, or not be its own yet. Null for none.
json mediaMeasuredToJson(double syncAdjustMs, const std::map<std::string, std::string> &seam,
                         const std::map<std::string, std::string> &colour)
{
    const auto list = [](const std::map<std::string, std::string> &values) {
        json out = json::array();
        for (const auto &[key, value] : values) {
            json v = json::parse(value);
            const std::string calibration = key.substr(0, key.find('\n'));
            if (!calibration.empty())
                v["calibration"] = json::parse(calibration);
            out.push_back(std::move(v));
        }
        return out;
    };
    json j = json::object();
    if (!std::isnan(syncAdjustMs))
        j["syncFineTuneMs"] = syncAdjustMs;
    if (!seam.empty())
        j["seamAdjust"] = list(seam);
    if (!colour.empty())
        j["lensColour"] = list(colour);
    return j.empty() ? json() : j;
}

// The recovery file's key for the saved edit it was made from.
constexpr const char *kRecoveryOfKey = "recoveryOf";

} // namespace

void Project::onMeasured(int clipId)
{
    const ClipItem *clip = m_timeline->clipById(clipId);
    if (m_rebuilding || !clip)
        return;
    noteMeasured(*clip);
    // An undo goes back to the baseline: with the value in it, undoing an
    // edit made before or after the measurement keeps the value.
    m_lastSettledSnapshot = withMeasured(m_lastSettledSnapshot, nullptr);
    writeMeasured();
    emit sourceMeasured(clip->sourcePath);
}

void Project::noteMeasured(const ClipItem &clip)
{
    using LensGuard = stitch::PreviewStitchConfig::LensGuard;
    Measured &m = m_measured[clip.sourcePath];
    if (!std::isnan(clip.measured.syncAdjustMs))
        m.syncAdjustMs = clip.measured.syncAdjustMs;
    if (clip.measured.seamAdjustGuard >= 0)
        m.seam[measuredStitchKey(clip.sourceStitch.lensCalibration,
                                 LensGuard(clip.measured.seamAdjustGuard))] =
            seamAdjustToJson(clip.measured.seamCorrection, clip.measured.seamAdjustGuard).dump();
    if (clip.measured.lensColourGuard >= 0)
        m.colour[measuredStitchKey(clip.sourceStitch.lensCalibration,
                                   LensGuard(clip.measured.lensColourGuard))] =
            lensColourToJson(clip.measured.lensColour, clip.measured.lensColourGuard).dump();
}

QByteArray Project::withMeasured(const QByteArray &document, const QDir *projectDir) const
{
    if (m_measured.isEmpty())
        return document;
    try {
        json doc = json::parse(document.begin(), document.end());
        if (!doc.is_object() || !doc.contains("timeline") || !doc.at("timeline").is_object() ||
            !doc.at("timeline").contains("clips") || !doc.at("timeline").at("clips").is_array())
            return document;
        const stitch::PreviewStitchConfig::LensGuard projectGuard =
            doc.contains("previewStitch") ? previewStitchFromJson(doc.at("previewStitch")).lensGuard
                                          : stitch::PreviewStitchConfig{}.lensGuard;
        const auto resolved = [projectDir](const json &j) {
            const QString stored = QString::fromStdString(j.value("source", std::string()));
            return projectDir ? resolvedPath(stored, *projectDir) : stored;
        };
        bool changed = false;
        QSet<QString> onTimeline; // the files whose clips carry their values
        for (json &jc : doc["timeline"]["clips"]) {
            if (!jc.is_object() || jc.value("flat", false))
                continue;
            onTimeline.insert(resolved(jc));
            const auto it = m_measured.constFind(resolved(jc));
            if (it == m_measured.cend())
                continue;
            json updated = jc;
            if (!std::isnan(it->syncAdjustMs)) {
                updated["syncFineTuneMs"] = it->syncAdjustMs;
                updated.erase("syncAdjustMs"); // measured against the old timing, see the reader
            }
            const std::string key = measuredStitchKey(jc, projectGuard);
            if (const auto seam = it->seam.find(key); seam != it->seam.end())
                updated["seamAdjust"] = json::parse(seam->second);
            if (const auto colour = it->colour.find(key); colour != it->colour.end())
                updated["lensColour"] = json::parse(colour->second);
            if (updated != jc) {
                jc = std::move(updated);
                changed = true;
            }
        }
        // A 360 file without timeline clips: its media item has them, as
        // buildDocument writes them.
        if (doc.contains("media") && doc.at("media").is_array())
            for (json &jm : doc["media"]) {
                if (!jm.is_object() ||
                    jm.value("kind", std::string()) != mediaKindName(MediaItem::Kind::Clip360) ||
                    onTimeline.contains(resolved(jm)))
                    continue;
                const auto it = m_measured.constFind(resolved(jm));
                if (it == m_measured.cend())
                    continue;
                json measured = mediaMeasuredToJson(it->syncAdjustMs, it->seam, it->colour);
                if (measured.is_null() || jm.value(kMediaMeasuredKey, json()) == measured)
                    continue;
                jm[kMediaMeasuredKey] = std::move(measured);
                changed = true;
            }
        if (!changed)
            return document;
        QByteArray text = QByteArray::fromStdString(doc.dump());
        if (document.endsWith('\n'))
            text += '\n';
        return text;
    } catch (const std::exception &) {
        return document; // not a document of ours: left as it is
    }
}

void Project::noteMeasuredIn(const QByteArray &document, const QDir &projectDir)
{
    using LensGuard = stitch::PreviewStitchConfig::LensGuard;
    try {
        const json doc = json::parse(document.begin(), document.end());
        if (!doc.is_object())
            return;
        if (doc.contains("timeline") && doc.at("timeline").is_object() &&
            doc.at("timeline").contains("clips") && doc.at("timeline").at("clips").is_array())
            for (const json &jc : doc.at("timeline").at("clips")) {
                if (!jc.is_object() || jc.value("flat", false))
                    continue;
                const QString source = resolvedPath(
                    QString::fromStdString(jc.value("source", std::string())), projectDir);
                const std::optional<stitch::LensCalibration> calibration = clipCalibration(jc);
                Measured &m = m_measured[source];
                if (jc.contains("syncFineTuneMs") && jc.at("syncFineTuneMs").is_number())
                    m.syncAdjustMs = jc.at("syncFineTuneMs").get<double>();
                orbiscore::SeamCorrection seam;
                int guard = -1;
                if (jc.contains("seamAdjust") &&
                    seamAdjustFromJson(jc.at("seamAdjust"), seam, guard))
                    m.seam[measuredStitchKey(calibration, LensGuard(guard))] =
                        seamAdjustToJson(seam, guard).dump();
                orbiscore::LensColour colour;
                if (jc.contains("lensColour") &&
                    lensColourFromJson(jc.at("lensColour"), colour, guard))
                    m.colour[measuredStitchKey(calibration, LensGuard(guard))] =
                        lensColourToJson(colour, guard).dump();
            }
        // A file without timeline clips: its media item's (mediaMeasuredToJson).
        if (doc.contains("media") && doc.at("media").is_array())
            for (const json &jm : doc.at("media")) {
                if (!jm.is_object() || !jm.contains(kMediaMeasuredKey) ||
                    !jm.at(kMediaMeasuredKey).is_object())
                    continue;
                const json &jv = jm.at(kMediaMeasuredKey);
                const QString source = resolvedPath(
                    QString::fromStdString(jm.value("source", std::string())), projectDir);
                Measured &m = m_measured[source];
                if (jv.contains("syncFineTuneMs") && jv.at("syncFineTuneMs").is_number())
                    m.syncAdjustMs = jv.at("syncFineTuneMs").get<double>();
                const auto calibrationOf = [](const json &v) {
                    return v.contains("calibration") ? lenscal::FromJson(v.at("calibration"))
                                                     : std::nullopt;
                };
                int guard = -1;
                if (jv.contains("seamAdjust") && jv.at("seamAdjust").is_array())
                    for (const json &v : jv.at("seamAdjust")) {
                        orbiscore::SeamCorrection seam;
                        if (seamAdjustFromJson(v, seam, guard))
                            m.seam[measuredStitchKey(calibrationOf(v), LensGuard(guard))] =
                                seamAdjustToJson(seam, guard).dump();
                    }
                if (jv.contains("lensColour") && jv.at("lensColour").is_array())
                    for (const json &v : jv.at("lensColour")) {
                        orbiscore::LensColour colour;
                        if (lensColourFromJson(v, colour, guard))
                            m.colour[measuredStitchKey(calibrationOf(v), LensGuard(guard))] =
                                lensColourToJson(colour, guard).dump();
                    }
            }
    } catch (const std::exception &) {
        // not a document of ours: nothing measured in it
    }
}

void Project::writeMeasured()
{
    if (m_filePath.isEmpty())
        return;
    QFile in(m_filePath);
    if (!in.open(QIODevice::ReadOnly | QIODevice::Text))
        return;
    const QByteArray saved = in.readAll();
    in.close();
    const QDir projectDir = QFileInfo(m_filePath).absoluteDir();
    const QByteArray text = withMeasured(saved, &projectDir);
    if (text == saved)
        return;
    QSaveFile out(m_filePath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text) || out.write(text) != text.size() ||
        !out.commit())
        return;
    emit measurementsWritten();
}

void Project::takeMeasuredFrom(const QByteArray &document, const QDir &projectDir)
{
    noteMeasuredIn(document, projectDir);
    m_lastSettledSnapshot = snapshot(); // with the media items' values, as it's built
}

std::optional<MediaClip> Project::mediaClip(int id) const
{
    const MediaClip *kept = m_mediaPool->clip(id);
    if (!kept)
        return std::nullopt;
    MediaClip c = *kept;
    const QString path = c.clip.sourcePath;
    c.clip.sourceStitch = fileStitch(path);
    c.clip.measured = fileMeasured(path);
    c.clip.name = c.name;
    c.clip.mediaClipId = id;
    if (const MediaItem *m = m_mediaPool->item(path)) {
        c.clip.mediaMissing = m->missing;
        c.clip.sourceGaps = m->gaps();
        for (TrackClip &a : c.sound)
            a.mediaMissing = m->missing;
    }
    return c;
}

bool Project::onTimeline(const QString &path) const
{
    for (int i = 0; i < m_timeline->count(); ++i)
        if (m_timeline->clipAt(i).sourcePath == path && !m_timeline->clipAt(i).flat)
            return true;
    return false;
}

SourceMeasured Project::keptMeasured(const QString &path) const
{
    using LensGuard = stitch::PreviewStitchConfig::LensGuard;
    SourceMeasured out;
    const auto it = m_measured.constFind(path);
    if (it == m_measured.cend())
        return out;
    out.syncAdjustMs = it->syncAdjustMs;
    const SourceStitch s = fileStitch(path);
    const std::string key = measuredStitchKey(s.lensCalibration, s.lensGuard);
    int guard = -1;
    if (const auto seam = it->seam.find(key);
        seam != it->seam.end() &&
        seamAdjustFromJson(json::parse(seam->second), out.seamCorrection, guard) &&
        LensGuard(guard) == s.lensGuard)
        out.seamAdjustGuard = guard;
    if (const auto colour = it->colour.find(key);
        colour != it->colour.end() &&
        lensColourFromJson(json::parse(colour->second), out.lensColour, guard) &&
        LensGuard(guard) == s.lensGuard)
        out.lensColourGuard = guard;
    return out;
}

SourceMeasured Project::fileMeasured(const QString &path) const
{
    for (int i = 0; i < m_timeline->count(); ++i)
        if (m_timeline->clipAt(i).sourcePath == path && !m_timeline->clipAt(i).flat)
            return m_timeline->clipAt(i).measured;
    return keptMeasured(path);
}

bool Project::fileSeamCorrection(const QString &path, orbiscore::SeamCorrection &seam) const
{
    if (onTimeline(path))
        return m_timeline->sourceSeamCorrection(path, seam);
    const SourceMeasured m = keptMeasured(path);
    seam = m.seamAdjustGuard >= 0 ? m.seamCorrection : orbiscore::SeamCorrection{};
    return m.seamAdjustGuard >= 0;
}

bool Project::fileLensColour(const QString &path, orbiscore::LensColour &colour) const
{
    if (onTimeline(path))
        return m_timeline->sourceLensColour(path, colour);
    const SourceMeasured m = keptMeasured(path);
    colour = m.lensColourGuard >= 0 ? m.lensColour : orbiscore::LensColour{};
    return m.lensColourGuard >= 0;
}

void Project::setMeasuredSync(const QString &path, double ms)
{
    if (onTimeline(path)) {
        m_timeline->setSourceSyncAdjust(path, ms); // -> onMeasured
        return;
    }
    m_measured[path].syncAdjustMs = ms;
    measuredForFile(path);
}

void Project::setMeasuredSeam(const QString &path, const orbiscore::SeamCorrection &seam,
                              int lensGuard)
{
    if (onTimeline(path)) {
        m_timeline->setSourceSeamCorrection(path, seam, lensGuard); // -> onMeasured
        return;
    }
    m_measured[path].seam[measuredStitchKey(fileStitch(path).lensCalibration,
                                            stitch::PreviewStitchConfig::LensGuard(lensGuard))] =
        seamAdjustToJson(seam, lensGuard).dump();
    measuredForFile(path);
}

void Project::setMeasuredLensColour(const QString &path, const orbiscore::LensColour &colour,
                                    int lensGuard)
{
    if (onTimeline(path)) {
        m_timeline->setSourceLensColour(path, colour, lensGuard); // -> onMeasured
        return;
    }
    m_measured[path].colour[measuredStitchKey(fileStitch(path).lensCalibration,
                                              stitch::PreviewStitchConfig::LensGuard(lensGuard))] =
        lensColourToJson(colour, lensGuard).dump();
    measuredForFile(path);
}

void Project::measuredForFile(const QString &path)
{
    // As onMeasured: in the undo baseline, so an undo keeps it, and in the
    // file on disk without saving anything else.
    m_lastSettledSnapshot = withMeasured(m_lastSettledSnapshot, nullptr);
    writeMeasured();
    emit sourceMeasured(path);
}

void Project::measuredOntoClips(const QString &path)
{
    const SourceMeasured kept = keptMeasured(path);
    const SourceMeasured has = fileMeasured(path);
    if (std::isnan(has.syncAdjustMs) && !std::isnan(kept.syncAdjustMs))
        m_timeline->setSourceSyncAdjust(path, kept.syncAdjustMs);
    if (has.seamAdjustGuard < 0 && kept.seamAdjustGuard >= 0)
        m_timeline->setSourceSeamCorrection(path, kept.seamCorrection, kept.seamAdjustGuard);
    if (has.lensColourGuard < 0 && kept.lensColourGuard >= 0)
        m_timeline->setSourceLensColour(path, kept.lensColour, kept.lensColourGuard);
}

void Project::setAudioStreamCounter(std::function<int(const QString &)> counter)
{
    m_audioStreamCounter = std::move(counter);
    m_timeline->setAudioStreamCounter(m_audioStreamCounter);
}

void Project::setModified(bool modified)
{
    if (modified)
        ++m_changes;
    if (m_modified == modified)
        return;
    m_modified = modified;
    emit modifiedChanged(m_modified);
}

void Project::setFilePath(const QString &path)
{
    if (m_filePath == path)
        return;
    m_filePath = path;
    emit filePathChanged(m_filePath);
}

void Project::setPreviewStitch(const stitch::PreviewStitchConfig &config)
{
    if (m_previewStitch == config)
        return;
    m_previewStitch = config;
    emit previewStitchChanged(m_previewStitch);
    if (!m_rebuilding) {
        setModified(true);
        onUndoableEdited();
    }
}

void Project::setOutput(const OutputSettings &output)
{
    if (m_output == output)
        return;
    m_output = output;
    emit outputChanged(m_output);
    if (!m_rebuilding) {
        setModified(true);
        onUndoableEdited();
    }
}

void Project::newProject()
{
    m_rebuilding = true;
    m_mediaPool->clear();
    m_timeline->clear();
    setPreviewStitch(stitch::PreviewStitchConfig{});
    setOutput(OutputSettings{});
    m_rebuilding = false;
    m_savedEdit.clear();
    setFilePath(QString());
    setModified(false);
    clearUndoHistory();
    emit projectReset();
}

int Project::resetWithClip(const MediaItem &source, int audioStreams,
                           stitch::LensGuardProfiles lensGuards,
                           std::optional<std::pair<qint64, qint64>> trim)
{
    m_rebuilding = true;
    m_mediaPool->clear();
    m_timeline->clear();
    setPreviewStitch(stitch::PreviewStitchConfig{});
    setOutput(OutputSettings{});
    m_mediaPool->add(source); // before the clip: the timeline would add it from its facts alone
    const int id = m_timeline->appendClip(source.path, source.durationMs, source.fps, source.width,
                                          source.height, audioStreams, false, lensGuards);
    if (trim) {
        // In then out, so the min-gap clamp doesn't fight a valid pair.
        m_timeline->setClipTrimIn(id, trim->first);
        m_timeline->setClipTrimOut(id, trim->second);
    }
    addTimelineSourcesToPool(true);
    stitchNewClip(0);
    applySourceGaps(); // a part already gone
    m_rebuilding = false;

    m_savedEdit.clear();
    setFilePath(QString());
    setModified(false);
    clearUndoHistory();
    emit projectReset();
    return id;
}

QByteArray Project::buildDocument(const QDir *projectDir) const
{
    json clips = json::array();
    ClipFeatures used; // by the clips
    // The first 360 clip's stitch settings, and whether every 360 clip has
    // them (else an older build, which reads one setting for all, misreads).
    const ClipItem *firstStitched = nullptr;
    bool mixedStitch = false;
    bool anyLensCalibration = false; // a clip stitched with its camera's own calibration
    bool anyNewStitcher = false;     // the new stitcher on a clip, or its seam choices
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem &c = m_timeline->clipAt(i);
        clips.push_back(clipToJson(c, projectDir, used));
        if (c.flat)
            continue;
        if (m_mediaPool->clip(c.mediaClipId)) // else it's gone, and its id may be given again
            clips.back()["cutFrom"] = c.mediaClipId;
        // What belongs to its file: on each of its clips, where every build
        // reads it.
        json &jc = clips.back();
        jc["stitch"] =
            sourceStitchToJson(c.sourceStitch, c.flat, anyNewStitcher, anyLensCalibration);
        if (!firstStitched)
            firstStitched = &c;
        else if (c.sourceStitch.lensGuard != firstStitched->sourceStitch.lensGuard ||
                 c.sourceStitch.stitchMethod != firstStitched->sourceStitch.stitchMethod)
            mixedStitch = true;
        if (!std::isnan(c.measured.syncAdjustMs))
            jc["syncFineTuneMs"] = c.measured.syncAdjustMs; // absent until measured
        if (c.measured.seamAdjustGuard >= 0)                // absent until measured
            jc["seamAdjust"] =
                seamAdjustToJson(c.measured.seamCorrection, c.measured.seamAdjustGuard);
        if (c.measured.lensColourGuard >= 0) // absent until measured
            jc["lensColour"] = lensColourToJson(c.measured.lensColour, c.measured.lensColourGuard);
    }

    // Each at its cut: the index of the clip before it.
    json transitions = json::array();
    for (int i = 0; i + 1 < m_timeline->count(); ++i)
        if (const Transition *t = m_timeline->transitionAfter(m_timeline->clipAt(i).id))
            transitions.push_back({{"cut", i},
                                   {"type", Transition::typeName(t->type)},
                                   {"durationMs", static_cast<qint64>(t->durationMs)}});

    json tracks = json::array();
    bool anyTitle = false;
    bool anyStyledTitle = false; // outline, shadow, box, alignment or spacing
    bool anyMotion = false;
    bool anyBrace = false; // a clock field, or an escaped brace
    bool anyGauge = false;
    bool anyMotionOverlay = false; // a lean, G or route gauge, a lean or G field
    for (int i = 0; i < m_timeline->trackCount(); ++i) {
        const Track &t = m_timeline->trackAt(i);
        const bool video = t.kind == Track::Kind::Video;
        json tc = json::array();
        for (const TrackClip &c : t.clips) {
            if (video) {
                anyTitle |= c.isTitle();
                anyStyledTitle |= c.isTitle() && styledTitle(*c.title);
                anyMotion |= !c.motion.isNone();
                used.smooth |= keytrack::movesSmoothly(c.insetKeys.keys());
                anyBrace |= c.isTitle() && c.title->text.contains(QLatin1Char('{'));
                anyGauge |= c.isGauge();
                anyMotionOverlay |= (c.isGauge() && (c.gauge->kind == gauge::Kind::Lean ||
                                                     c.gauge->kind == gauge::Kind::GForce ||
                                                     c.gauge->kind == gauge::Kind::Route)) ||
                                    (c.isTitle() && title::hasMotionFields(c.title->text));
                tc.push_back(videoClipToJson(c, projectDir));
                continue;
            }
            tc.push_back(trackClipToJson(
                c, projectDir, c.linkedClipId ? m_timeline->indexOfId(c.linkedClipId) : -1));
            int overlayTrackId = 0; // linked to an overlay clip: [track, clip] index
            if (c.linkedClipId && m_timeline->trackClipById(c.linkedClipId, &overlayTrackId)) {
                const Track &ot = *m_timeline->trackById(overlayTrackId);
                const auto at =
                    std::find_if(ot.clips.begin(), ot.clips.end(),
                                 [&](const TrackClip &o) { return o.id == c.linkedClipId; });
                tc.back()["linkedOverlay"] = {m_timeline->trackIndexOfId(overlayTrackId),
                                              static_cast<int>(at - ot.clips.begin())};
                tc.back()["syncOffsetMs"] = static_cast<qint64>(c.syncOffsetMs);
            }
        }
        tracks.push_back({
            {"kind", video ? "video" : "audio"},
            {"name", t.name.toStdString()},
            {"gainDb", t.gainDb},
            {"muted", t.muted},
            {"clips", std::move(tc)},
        });
        if (t.role == Track::Role::CameraMic)
            tracks.back()["role"] = "cameraMic";
        else if (t.role == Track::Role::ExternalMic)
            tracks.back()["role"] = "externalMic";
        else if (t.role == Track::Role::OverlayAudio) {
            tracks.back()["role"] = "overlayAudio";
            tracks.back()["owner"] = m_timeline->trackIndexOfId(t.ownerTrackId);
        }
        // An undo snapshot keeps the track's id, so whatever the view keys by
        // it (a folded overlay track) survives the undo; not in the file.
        if (!projectDir)
            tracks.back()["id"] = t.id;
    }

    json media = json::array();
    bool anyParts = false;            // a recording in several files
    bool anyMediaMark = false;        // a file's highlight marks
    bool anyMediaSettings = false;    // a video's own stabilization and colour
    QSet<QString> stitchedOnTimeline; // 360 files whose clips carry their stitch settings
    for (int i = 0; i < m_timeline->count(); ++i)
        if (!m_timeline->clipAt(i).flat)
            stitchedOnTimeline.insert(m_timeline->clipAt(i).sourcePath);
    for (const MediaItem &m : m_mediaPool->items()) {
        media.push_back({
            {"source", (projectDir ? storedPath(m.path, *projectDir) : m.path).toStdString()},
            {"kind", mediaKindName(m.kind)},
            {"durationMs", m.durationMs},
        });
        if (m.width > 0 && m.height > 0) {
            media.back()["width"] = m.width;
            media.back()["height"] = m.height;
        }
        if (m.fps > 0)
            media.back()["fps"] = m.fps;
        if (!m.companions.isEmpty()) {
            json files = json::array();
            for (const QString &f : m.companions)
                files.push_back((projectDir ? storedPath(f, *projectDir) : f).toStdString());
            media.back()["files"] = std::move(files);
        }
        if (m.parts.size() > 1) {
            anyParts = true;
            json parts = json::array();
            for (const MediaItem::Part &p : m.parts)
                parts.push_back({
                    {"source",
                     (projectDir ? storedPath(p.path, *projectDir) : p.path).toStdString()},
                    {"startMs", p.startMs},
                    {"durationMs", p.durationMs},
                });
            media.back()["parts"] = std::move(parts);
        }
        if (m.kind != MediaItem::Kind::Audio && !m.marks.isEmpty())
            media.back()["marks"] = marksToJson(m.marks);
        if (m.kind == MediaItem::Kind::Clip360 && !m.hiddenMarks.isEmpty())
            media.back()["hiddenMarks"] = marksToJson(m.hiddenMarks);
        anyMediaMark =
            anyMediaMark || media.back().contains("marks") || media.back().contains("hiddenMarks");
        if (m.kind == MediaItem::Kind::Clip360 && m.settings) {
            media.back()["stabilization"] = stabilizationToJson(m.settings->stabilization);
            media.back()["color"] = colorGradeToJson(m.settings->color, projectDir);
            anyMediaSettings = true;
        }
        // A 360 file's stitch settings: on its timeline clips while it has
        // some, where every build reads them; else here. No newer version
        // for them (kFormatVersion).
        if (m.kind == MediaItem::Kind::Clip360 && m.stitch &&
            !stitchedOnTimeline.contains(m.path)) {
            bool newStitcher = false, calibrated = false;
            media.back()["stitch"] = sourceStitchToJson(*m.stitch, false, newStitcher, calibrated);
        }
        // And what was measured from it (m_measured), likewise.
        if (m.kind == MediaItem::Kind::Clip360 && !stitchedOnTimeline.contains(m.path))
            if (const auto it = m_measured.constFind(m.path); it != m_measured.cend())
                if (json measured = mediaMeasuredToJson(it->syncAdjustMs, it->seam, it->colour);
                    !measured.is_null())
                    media.back()[kMediaMeasuredKey] = std::move(measured);
    }

    json mediaClips = json::array();
    ClipFeatures usedByThem; // read by no build older than the clips themselves
    for (const MediaClip &c : m_mediaPool->clips()) {
        json jc = clipToJson(c.clip, projectDir, usedByThem);
        jc["id"] = c.id;
        jc["name"] = c.name.toStdString();
        if (!c.sound.isEmpty()) {
            json sound = json::array();
            for (const TrackClip &a : c.sound)
                sound.push_back(trackClipToJson(a, projectDir, 0)); // linked to it
            jc["sound"] = std::move(sound);
        }
        mediaClips.push_back(std::move(jc));
    }

    // The project-wide stitch settings an older build reads: the clips' own.
    stitch::PreviewStitchConfig stitchForOlder = m_previewStitch;
    if (firstStitched) {
        stitchForOlder.lensGuard = firstStitched->sourceStitch.lensGuard;
        stitchForOlder.method = firstStitched->sourceStitch.stitchMethod;
    }
    json doc = {
        {"format", kFormatTag},
        {"version", used.smooth || usedByThem.smooth       ? kSmoothFormatVersion
                    : !mediaClips.empty() || used.name     ? kClipsFormatVersion
                    : used.insetPane                       ? kInsetPaneFormatVersion
                    : used.keyGroup                        ? kKeyGroupsFormatVersion
                    : anyMediaSettings                     ? kMediaSettingsFormatVersion
                    : used.effect                          ? kEffectsFormatVersion
                    : used.viewShape                       ? kViewShapeFormatVersion
                    : anyParts || anyMediaMark             ? kPartsFormatVersion
                    : used.mark                            ? kMarkFormatVersion
                    : anyNewStitcher || anyLensCalibration ? kStitchFormatVersion
                    : anyMotionOverlay                     ? kMotionOverlayFormatVersion
                    : anyGauge                             ? kGaugeFormatVersion
                    : anyBrace                             ? kClockFormatVersion
                    : anyMotion                            ? kMotionFormatVersion
                    : anyStyledTitle                       ? kTitleLookFormatVersion
                    : used.reframeKey                      ? kWideViewFormatVersion
                    : used.split                           ? kSplitFormatVersion
                    : used.directionLock                   ? kDirectionLockFormatVersion
                    : used.lut                             ? kLutFormatVersion
                    : !transitions.empty()                 ? kTransitionFormatVersion
                    : anyTitle                             ? kTitleFormatVersion
                    : used.flat || mixedStitch             ? kFlatClipFormatVersion
                                                           : kPlainFormatVersion},
        {"previewStitch", previewStitchToJson(stitchForOlder)},
        {"output", outputToJson(m_output)},
        {"timeline", {{"clips", std::move(clips)}, {"tracks", std::move(tracks)}}},
    };
    if (!transitions.empty())
        doc["timeline"]["transitions"] = std::move(transitions);
    if (!media.empty())
        doc["media"] = std::move(media);
    if (!mediaClips.empty())
        doc["clips"] = std::move(mediaClips);
    return QByteArray::fromStdString(doc.dump());
}

bool Project::applyDocument(const QByteArray &text, const QDir *projectDir, QString *error)
{
    std::vector<ParsedClip> parsed;
    std::vector<Track> parsedTracks; // ids unassigned; clips carry everything else
    // Per parsed track and clip: the [track, clip] index of the overlay clip
    // it's linked to, or {-1, -1}.
    std::vector<std::vector<std::pair<int, int>>> overlayLinks;
    stitch::PreviewStitchConfig parsedStitch;
    parsedStitch.method = kOlderFileStitchMethod; // a file without "previewStitch"
    OutputSettings parsedOutput;
    bool parsedMainMuted = false;
    struct ParsedTransition {
        int cut = 0; // index of the clip before it
        Transition::Type type = Transition::Type::Crossfade;
        qint64 durationMs = Transition::kDefaultMs;
    };
    std::vector<ParsedTransition> parsedTransitions;
    int parsedVersion = kFormatVersion;
    QList<MediaItem> parsedMedia;
    QList<MediaClip> parsedMediaClips;
    try {
        const json doc = json::parse(text.begin(), text.end());

        const std::string format =
            doc.is_object() ? doc.value("format", std::string()) : std::string();
        if (format != kFormatTag) {
            if (error)
                *error = QStringLiteral("not an orbis-reframe project");
            return false;
        }
        // Compared as it's written: as an int, 23.5 or a number too large for
        // one could pass for a version this build knows.
        const json storedVersion = doc.value("version", json());
        if (!storedVersion.is_number_integer() || storedVersion < kOldestFormatVersion ||
            storedVersion > kFormatVersion) {
            if (error)
                *error = QStringLiteral("unsupported project version %1")
                             .arg(QString::fromStdString(storedVersion.dump()));
            return false;
        }
        const int version = storedVersion.get<int>();

        parsedVersion = version;
        if (doc.contains("previewStitch"))
            parsedStitch = previewStitchFromJson(doc.at("previewStitch"));
        ClipContext ctx;
        ctx.version = version;
        ctx.projectDir = projectDir;
        ctx.stitch = parsedStitch;
        // Version 8: one setting for the whole project, which every clip takes.
        if (version == 8 && doc.contains("stabilization"))
            ctx.stabilization = stabilizationFromJson(doc.at("stabilization"));
        if (doc.contains("output"))
            parsedOutput = outputFromJson(doc.at("output"));
        ctx.output = parsedOutput;

        const json &jtl = doc.at("timeline");
        jtl.at("clips"); // never left out, not even with no clips
        for (const json &jc : listAt(jtl, "clips")) {
            ParsedClip pc;
            if (!clipFromJson(jc, ctx, pc.clip, error))
                return false;
            if (jc.contains("cutFrom"))
                pc.clip.mediaClipId = placeFromJson(jc.at("cutFrom"));
            pc.audioGainDb = jc.value("audioGainDb", 0.0);
            pc.audioMuted = jc.value("audioMuted", false);
            pc.audioTrack = audioStreamFromJson(jc, "audioTrack", 0);
            if (jc.contains("noise"))
                pc.noise = noiseFromJson(jc.at("noise"));
            parsed.push_back(std::move(pc));
        }

        // Extra tracks. An unknown track kind is skipped rather than failing
        // the load; the others then aren't at their place in the file any
        // more, which is what owners and links go by.
        parsedMainMuted = jtl.value("mainMuted", false);
        for (const json &jt : listAt(jtl, "transitions")) {
            ParsedTransition pt;
            pt.cut = jt.value("cut", -1);
            pt.type = Transition::typeFromName(jt.value("type", std::string()).c_str());
            pt.durationMs = jt.value("durationMs", Transition::kDefaultMs);
            parsedTransitions.push_back(pt);
        }
        std::vector<int> trackAt; // place in the file -> in parsedTracks, -1 for a skipped one
        for (const json &jt : listAt(jtl, "tracks")) {
            const std::string kind = jt.value("kind", std::string());
            const bool known = kind == "audio" || kind == "video";
            trackAt.push_back(known ? static_cast<int>(parsedTracks.size()) : -1);
            if (!known)
                continue;
            Track t;
            t.kind = kind == "video" ? Track::Kind::Video : Track::Kind::Audio;
            t.name = QString::fromStdString(jt.value("name", std::string()));
            t.gainDb = jt.value("gainDb", 0.0);
            t.muted = jt.value("muted", false);
            t.id = projectDir ? 0 : jt.value("id", 0); // see buildDocument
            const std::string role = jt.value("role", std::string());
            if (t.kind == Track::Kind::Audio && role == "cameraMic")
                t.role = Track::Role::CameraMic;
            else if (t.kind == Track::Kind::Audio && role == "externalMic")
                t.role = Track::Role::ExternalMic;
            else if (t.kind == Track::Kind::Audio && role == "overlayAudio") {
                t.role = Track::Role::OverlayAudio;
                // The owner's place in the file + 1 for now.
                t.ownerTrackId = placeFromJson(jt.value("owner", json())) + 1;
            }
            std::vector<std::pair<int, int>> links;
            for (const json &jc : listAt(jt, "clips")) {
                t.clips.push_back(t.kind == Track::Kind::Video
                                      ? videoClipFromJson(jc, projectDir, version)
                                      : trackClipFromJson(jc, projectDir));
                std::pair<int, int> link{-1, -1};
                if (t.kind == Track::Kind::Audio && jc.contains("linkedOverlay")) {
                    const json &jl = jc.at("linkedOverlay");
                    if (jl.is_array() && jl.size() == 2)
                        link = {placeFromJson(jl[0]), placeFromJson(jl[1])};
                }
                links.push_back(link);
            }
            parsedTracks.push_back(std::move(t));
            overlayLinks.push_back(std::move(links));
        }
        const auto parsedPlace = [&trackAt](int place) {
            return place >= 0 && place < static_cast<int>(trackAt.size()) ? trackAt[place] : -1;
        };
        for (Track &t : parsedTracks)
            t.ownerTrackId = parsedPlace(t.ownerTrackId - 1) + 1;
        for (std::vector<std::pair<int, int>> &links : overlayLinks)
            for (std::pair<int, int> &link : links)
                link.first = parsedPlace(link.first);

        // The media pool. An unknown kind is skipped like an unknown track.
        for (const json &jm : listAt(doc, "media")) {
            const std::string kind = jm.value("kind", std::string());
            MediaItem m;
            if (kind == "360")
                m.kind = MediaItem::Kind::Clip360;
            else if (kind == "video")
                m.kind = MediaItem::Kind::Video;
            else if (kind == "audio")
                m.kind = MediaItem::Kind::Audio;
            else
                continue;
            const QString stored = QString::fromStdString(jm.value("source", std::string()));
            if (stored.isEmpty())
                continue;
            m.path = projectDir ? resolvedPath(stored, *projectDir) : stored;
            m.durationMs = jm.value("durationMs", qint64(0));
            m.width = jm.value("width", 0);
            m.height = jm.value("height", 0);
            m.fps = jm.value("fps", 0.0);
            if (jm.contains("files") && jm.at("files").is_array())
                for (const json &jf : jm.at("files"))
                    if (jf.is_string() && !jf.get<std::string>().empty()) {
                        const QString f = QString::fromStdString(jf.get<std::string>());
                        m.companions << (projectDir ? resolvedPath(f, *projectDir) : f);
                    }
            if (jm.contains("parts") && jm.at("parts").is_array())
                for (const json &jp : jm.at("parts")) {
                    if (!jp.is_object())
                        continue;
                    const QString f = QString::fromStdString(jp.value("source", std::string()));
                    if (f.isEmpty())
                        continue;
                    MediaItem::Part p;
                    p.path = projectDir ? resolvedPath(f, *projectDir) : f;
                    p.startMs = jp.value("startMs", qint64(0));
                    p.durationMs = jp.value("durationMs", qint64(0));
                    m.parts.append(p);
                }
            if (m.parts.size() < 2 || m.parts.front().path != m.path)
                m.parts.clear(); // not a recording in parts after all
            if (m.kind != MediaItem::Kind::Audio && jm.contains("marks"))
                m.marks = marksFromJson(jm.at("marks"));
            if (m.kind == MediaItem::Kind::Clip360 && jm.contains("hiddenMarks"))
                m.hiddenMarks = marksFromJson(jm.at("hiddenMarks"));
            // A file whose clips are on the timeline takes theirs after
            // (takeTimelineStitch).
            if (m.kind == MediaItem::Kind::Clip360 && jm.contains("stitch") &&
                jm.at("stitch").is_object()) {
                SourceStitch s;
                sourceStitchFromJson(jm.at("stitch"), s);
                m.stitch = s;
            }
            if (m.kind == MediaItem::Kind::Clip360 && jm.contains("stabilization")) {
                MediaItem::Settings st;
                st.stabilization = stabilizationFromJson(jm.at("stabilization"));
                st.color = colorGradeFromJson(jm.value("color", json::object()), projectDir);
                st.color.clamp();
                m.settings = st;
            }
            m.missing = !media::firstMissingFile(m).isEmpty();
            media::checkParts(m);
            parsedMedia.append(m);
        }

        for (const json &jc : listAt(doc, "clips")) {
            MediaClip c;
            c.id = placeFromJson(jc.at("id"));
            c.name = QString::fromStdString(jc.at("name").get<std::string>());
            if (!clipFromJson(jc, ctx, c.clip, error))
                return false;
            for (const json &ja : listAt(jc, "sound"))
                c.sound.append(trackClipFromJson(ja, projectDir));
            if (c.id <= 0 || c.clip.flat ||
                std::any_of(parsedMediaClips.begin(), parsedMediaClips.end(),
                            [&](const MediaClip &o) { return o.id == c.id; }))
                throw std::runtime_error("a clip cut from a video is damaged (\"clips\")");
            // Its video is in the list, or a clip would be lost.
            const auto video =
                std::find_if(parsedMedia.begin(), parsedMedia.end(),
                             [&](const MediaItem &m) { return m.path == c.clip.sourcePath; });
            if (video == parsedMedia.end() || video->kind != MediaItem::Kind::Clip360)
                throw std::runtime_error("the video of a clip isn't in the project (\"media\")");
            parsedMediaClips.append(std::move(c));
        }
    } catch (const std::exception &e) {
        if (error)
            *error = QStringLiteral("could not be read as a project: %1")
                         .arg(QString::fromUtf8(e.what()));
        return false;
    }

    // Everything parsed -- now it's safe to replace the model. The pool first:
    // rebuilding the timeline adds the sources it lacks (an older project).
    m_rebuilding = true;
    m_mediaPool->setItems(parsedMedia, parsedMediaClips);
    m_timeline->clear();
    setPreviewStitch(parsedStitch);
    setOutput(parsedOutput);
    std::vector<int> clipIds; // main-track index -> new id, for linked audio
    for (const ParsedClip &pc : parsed) {
        ClipItem c = pc.clip;
        const MediaClip *cutFrom = m_mediaPool->clip(c.mediaClipId);
        if (!cutFrom || cutFrom->clip.sourcePath != c.sourcePath)
            c.mediaClipId = 0;
        const int id = m_timeline->insertClipItem(m_timeline->count(), c);
        // What belongs to its file goes onto the clips of it before this one
        // too: the last one's, where they differ.
        if (!c.flat)
            m_timeline->setSourceStitch(c.sourcePath, c.sourceStitch);
        if (!std::isnan(c.measured.syncAdjustMs))
            m_timeline->setSourceSyncAdjust(c.sourcePath, c.measured.syncAdjustMs);
        if (c.measured.seamAdjustGuard >= 0)
            m_timeline->setSourceSeamCorrection(c.sourcePath, c.measured.seamCorrection,
                                                c.measured.seamAdjustGuard);
        if (c.measured.lensColourGuard >= 0)
            m_timeline->setSourceLensColour(c.sourcePath, c.measured.lensColour,
                                            c.measured.lensColourGuard);
        clipIds.push_back(id);
    }
    for (const ParsedTransition &pt : parsedTransitions) // (one past the last clip: refused)
        if (pt.cut >= 0 && pt.cut < static_cast<int>(clipIds.size()))
            m_timeline->setTransition(clipIds[pt.cut], pt.type, pt.durationMs);
    // Overlay clips before any audio, so sound linked to one finds its new
    // id; overlay audio tracks after their overlay tracks (one whose overlay
    // track is missing becomes a free audio track).
    std::vector<int> trackIds(parsedTracks.size(), 0);
    std::vector<std::vector<int>> overlayIds(parsedTracks.size()); // [track][clip] -> new id
    for (bool overlayAudio : {false, true})
        for (size_t i = 0; i < parsedTracks.size(); ++i) {
            const Track &t = parsedTracks[i];
            if ((t.role == Track::Role::OverlayAudio) != overlayAudio)
                continue;
            if (overlayAudio) {
                const int owner = t.ownerTrackId - 1;
                const bool ok = owner >= 0 && owner < static_cast<int>(parsedTracks.size()) &&
                                parsedTracks[owner].kind == Track::Kind::Video;
                trackIds[i] = m_timeline->addTrack(t.kind, t.name, ok ? t.role : Track::Role::Free,
                                                   ok ? trackIds[owner] : 0, t.id);
            } else {
                trackIds[i] = m_timeline->addTrack(t.kind, t.name, t.role, 0, t.id);
            }
            m_timeline->setTrackAudio(trackIds[i], t.gainDb, t.muted);
            if (t.kind == Track::Kind::Video)
                for (const TrackClip &c : t.clips)
                    overlayIds[i].push_back(m_timeline->insertTrackClip(trackIds[i], c));
        }
    for (size_t i = 0; i < parsedTracks.size(); ++i) {
        const Track &t = parsedTracks[i];
        if (t.kind == Track::Kind::Video)
            continue;
        for (int k = 0; k < t.clips.size(); ++k) {
            TrackClip c = t.clips[k];
            const int idx = c.linkedClipId - 1;
            c.linkedClipId = idx >= 0 && idx < static_cast<int>(clipIds.size()) ? clipIds[idx] : 0;
            const auto [ot, oc] = overlayLinks[i][k];
            if (ot >= 0 && ot < static_cast<int>(overlayIds.size()) && oc >= 0 &&
                oc < static_cast<int>(overlayIds[ot].size()))
                c.linkedClipId = overlayIds[ot][oc];
            m_timeline->insertTrackClip(trackIds[i], c);
        }
    }
    // A free track that held only overlays' sound (from before overlay
    // audio tracks; it moved to them) goes.
    for (size_t i = 0; i < parsedTracks.size(); ++i)
        if (const Track *t = m_timeline->trackById(trackIds[i]);
            t && t->group() == Track::Group::Audio && t->clips.isEmpty() &&
            !parsedTracks[i].clips.isEmpty())
            m_timeline->removeTrack(trackIds[i]);
    if (parsedVersion < 10)
        convertClipSound(m_timeline, m_audioStreamCounter, parsed, clipIds, parsedMainMuted);
    addTimelineSourcesToPool(true); // an older project's sources; not an edit
    takeTimelineStitch();
    // A take is missing when any of its files is; the clips were marked by
    // their own file only.
    QHash<QString, bool> takes;
    for (const MediaItem &m : m_mediaPool->items())
        if (!m.companions.isEmpty())
            takes.insert(m.path, m.missing);
    m_timeline->setSourcesMissing(takes);
    applySourceGaps();
    m_rebuilding = false;
    emit projectReset();
    return true;
}

namespace {

bool writeProject(const QString &path, const QByteArray &text, QString *error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot open %1 for writing: %2").arg(path, file.errorString());
        return false;
    }
    if (file.write(text) != text.size() || !file.commit()) {
        if (error)
            *error = QStringLiteral("Failed to write %1: %2").arg(path, file.errorString());
        return false;
    }
    return true;
}

// Calls `f(json &lut, bool look)` for every .cube file a document names: a
// clip's or media file's grade's, or a clip's look's.
template <typename Json, typename F> void eachLut(Json &doc, const F &f)
{
    if (!doc.is_object() && !doc.is_array())
        return;
    for (auto it = doc.begin(); it != doc.end(); ++it) {
        if (doc.is_object() && it->is_object() && it->contains("lut") && it->at("lut").is_string())
            if (const bool look = it.key() == fx::kLook; look || it.key() == "color")
                f(it->at("lut"), look);
        eachLut(*it, f);
    }
}

// `document` with its LUTs and looks at their new paths.
QByteArray withLutsAt(const QByteArray &document, const QHash<QString, QString> &luts,
                      const QHash<QString, QString> &looks)
{
    if (luts.isEmpty() && looks.isEmpty())
        return document;
    json doc = json::parse(document.begin(), document.end()); // ours
    eachLut(doc, [&](json &lut, bool look) {
        const QHash<QString, QString> &to = look ? looks : luts;
        if (const auto it = to.constFind(QString::fromStdString(lut.get<std::string>()));
            it != to.cend())
            lut = it->toStdString();
    });
    return QByteArray::fromStdString(doc.dump());
}

} // namespace

bool Project::save(const QString &path, QString *error)
{
    const QByteArray text = fileContents(path);
    if (!writeProject(path, text, error))
        return false;
    m_savedEdit = savedEditHash(text);
    setFilePath(path);
    setModified(false);
    return true;
}

bool Project::saveAs(const QString &path, const QHash<QString, QString> &luts,
                     const QHash<QString, QString> &looks, QString *error)
{
    commitPendingUndoPoint();
    // The file names them as seen from its folder.
    const QDir dir = QFileInfo(path).absoluteDir();
    const auto stored = [&dir](const QHash<QString, QString> &paths) {
        QHash<QString, QString> out;
        for (auto it = paths.cbegin(); it != paths.cend(); ++it)
            out.insert(storedPath(it.key(), dir), storedPath(it.value(), dir));
        return out;
    };
    const QByteArray text = withLutsAt(buildDocument(&dir), stored(luts), stored(looks)) + "\n";
    if (!writeProject(path, text, error))
        return false;

    m_rebuilding = true; // not an edit
    // `c` with its LUT and look at their new paths.
    const auto moved = [&](ClipItem c) {
        if (const auto it = luts.constFind(c.color.lut); it != luts.cend())
            c.color.lut = *it;
        if (c.effects.look)
            if (const auto it = looks.constFind(QString::fromStdString(c.effects.look->lut));
                it != looks.cend())
                c.effects.look->lut = it->toStdString();
        return c;
    };
    for (int i = 0; i < m_timeline->count(); ++i) {
        const ClipItem c = moved(m_timeline->clipAt(i));
        m_timeline->setClipColor(c.id, c.color);
        m_timeline->setClipEffects(c.id, c.effects);
    }
    for (const MediaClip &c : QList<MediaClip>(m_mediaPool->clips()))
        m_mediaPool->setClip(c.id, moved(c.clip), c.sound);
    for (const MediaItem &m : QList<MediaItem>(m_mediaPool->items()))
        if (m.settings)
            if (const auto it = luts.constFind(m.settings->color.lut); it != luts.cend()) {
                MediaItem::Settings s = *m.settings;
                s.color.lut = *it;
                m_mediaPool->setSettings(m.path, s);
            }
    m_rebuilding = false;
    for (QList<QByteArray> *steps : {&m_undoStack, &m_redoStack})
        for (QByteArray &step : *steps)
            step = withLutsAt(step, luts, looks);
    m_lastSettledSnapshot = snapshot();

    m_savedEdit = savedEditHash(text);
    setFilePath(path);
    setModified(false);
    return true;
}

bool Project::copyFile(const QString &from, const QString &to, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    QFile in(from);
    if (!in.open(QIODevice::ReadOnly | QIODevice::Text))
        return fail(QStringLiteral("Cannot open %1: %2").arg(from, in.errorString()));
    json doc;
    try {
        doc = json::parse(in.readAll().toStdString());
    } catch (const std::exception &e) {
        return fail(QStringLiteral("%1 is not a valid project file: %2").arg(from, e.what()));
    }
    // Every media path in every version is a "source" string, or one of a
    // media item's "files". A clip's "lut" and its look's stay as they are: a
    // project folder's copy brings its luts/ and looks/ along, and a loose
    // project's copy goes beside it.
    const QDir fromDir = QFileInfo(from).absoluteDir();
    const QDir toDir = QFileInfo(to).absoluteDir();
    std::function<void(json &)> relocate = [&](json &j) {
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                const auto move = [&](json &path) {
                    const QString stored = QString::fromStdString(path.get<std::string>());
                    if (!stored.isEmpty() && !QDir::isAbsolutePath(stored))
                        path = storedPath(resolvedPath(stored, fromDir), toDir).toStdString();
                };
                if (it.key() == "source" && it->is_string()) {
                    move(*it);
                } else if (it.key() == "files" && it->is_array()) {
                    for (json &f : *it)
                        if (f.is_string())
                            move(f);
                } else {
                    relocate(*it);
                }
            }
        } else if (j.is_array()) {
            for (json &e : j)
                relocate(e);
        }
    };
    relocate(doc);

    const QByteArray text = QByteArray::fromStdString(doc.dump()) + "\n";
    QSaveFile out(to);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text))
        return fail(QStringLiteral("Cannot open %1 for writing: %2").arg(to, out.errorString()));
    if (out.write(text) != text.size() || !out.commit())
        return fail(QStringLiteral("Failed to write %1: %2").arg(to, out.errorString()));
    return true;
}

QByteArray Project::fileContents(const QString &projectFile) const
{
    const QDir projectDir = QFileInfo(projectFile).absoluteDir();
    return buildDocument(&projectDir) + "\n";
}

QByteArray Project::recoveryContents() const
{
    const QByteArray text = fileContents(m_filePath);
    if (m_savedEdit.isEmpty())
        return text;
    json doc = json::parse(text.begin(), text.end()); // ours
    doc[kRecoveryOfKey] = m_savedEdit.toStdString();
    return QByteArray::fromStdString(doc.dump()) + "\n";
}

QByteArray Project::savedEditHash(const QByteArray &projectFileText)
{
    json doc = json::parse(projectFileText.begin(), projectFileText.end(), nullptr, false);
    if (!doc.is_object())
        return {};
    if (doc.contains("timeline") && doc.at("timeline").is_object() &&
        doc.at("timeline").contains("clips") && doc.at("timeline").at("clips").is_array())
        for (json &jc : doc["timeline"]["clips"])
            if (jc.is_object())
                for (const char *key : kMeasuredKeys)
                    jc.erase(key);
    if (doc.contains("media") && doc.at("media").is_array())
        for (json &jm : doc["media"])
            if (jm.is_object())
                jm.erase(kMediaMeasuredKey);
    return QCryptographicHash::hash(QByteArray::fromStdString(doc.dump()),
                                    QCryptographicHash::Sha256)
        .toHex();
}

QByteArray Project::recoveryBase(const QByteArray &recoveryText)
{
    const json doc = json::parse(recoveryText.begin(), recoveryText.end(), nullptr, false);
    if (!doc.is_object() || !doc.contains(kRecoveryOfKey) || !doc.at(kRecoveryOfKey).is_string())
        return {};
    return QByteArray::fromStdString(doc.at(kRecoveryOfKey).get<std::string>());
}

bool Project::recover(const QString &autosaveFile, const QString &projectFile, QString *error)
{
    QFile file(autosaveFile);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot open %1: %2").arg(autosaveFile, file.errorString());
        return false;
    }
    const QDir projectDir = QFileInfo(projectFile).absoluteDir();
    QByteArray saved;
    if (QFile in(projectFile); in.open(QIODevice::ReadOnly | QIODevice::Text))
        saved = in.readAll();
    // A measurement goes into the project file first, then the recovery
    // file: if the app stopped in between, the file has the newer value.
    QHash<QString, Measured> session;
    session.swap(m_measured);
    noteMeasuredIn(saved, projectDir);
    const QByteArray text = withMeasured(file.readAll(), &projectDir);
    m_measured.swap(session);
    QString innerError;
    if (!applyDocument(text, &projectDir, &innerError)) {
        if (error)
            *error = QStringLiteral("%1 %2").arg(autosaveFile, innerError);
        return false;
    }
    m_savedEdit = savedEditHash(saved);
    setFilePath(projectFile);
    setModified(true);
    clearUndoHistory();
    takeMeasuredFrom(text, projectDir);
    return true;
}

bool Project::load(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot open %1: %2").arg(path, file.errorString());
        return false;
    }
    const QByteArray bytes = file.readAll();
    const QDir projectDir = QFileInfo(path).absoluteDir();

    QString innerError;
    if (!applyDocument(bytes, &projectDir, &innerError)) {
        if (error)
            *error = QStringLiteral("%1 %2").arg(path, innerError);
        return false;
    }

    m_savedEdit = savedEditHash(bytes);
    setFilePath(path);
    setModified(false);
    clearUndoHistory();
    takeMeasuredFrom(bytes, projectDir);
    return true;
}

QSet<QString> Project::plateScansInUse() const
{
    QSet<QString> keys;
    for (const auto &[source, key] : assetsInUse().plateScans)
        if (!key.isEmpty())
            keys.insert(key);
    return keys;
}

Project::Assets Project::assetsInUse() const
{
    Assets a;
    QList<QByteArray> steps = m_undoStack + m_redoStack;
    steps.append(m_lastSettledSnapshot); // a burst not settled yet undoes to it
    steps.append(snapshot());
    for (const QByteArray &bytes : steps) {
        const json doc = json::parse(bytes.begin(), bytes.end(), nullptr, false);
        if (!doc.is_object()) // (none is damaged: they're ours)
            continue;
        eachLut(doc, [&](const json &lut, bool look) {
            (look ? a.looks : a.luts).insert(QString::fromStdString(lut.get<std::string>()));
        });
        for (const json *clips : {&doc.at("timeline").at("clips"), &listAt(doc, "clips")})
            for (const json &jc : *clips)
                if (!jc.value("flat", false))
                    a.plateScans.insert(
                        {QString::fromStdString(jc.value("source", std::string())),
                         QString::fromStdString(
                             jc.value("privacy", json::object()).value("scan", std::string()))});
    }
    return a;
}

QByteArray Project::snapshot() const { return buildDocument(nullptr); }

void Project::restoreSnapshot(const QByteArray &bytes)
{
    applyDocument(bytes, nullptr, nullptr); // generated by us -- never expected to fail
    setModified(true); // may or may not match the saved file; treat it as unsaved either way
}

void Project::clearUndoHistory()
{
    m_undoDebounce.stop();
    m_pendingDirty = false;
    m_undoStack.clear();
    m_redoStack.clear();
    m_measured.clear(); // what a load or new project brings has them already
    m_lastSettledSnapshot = snapshot();
    emit canUndoChanged(false);
    emit canRedoChanged(false);
}

void Project::onUndoableEdited()
{
    if (m_rebuilding)
        return;
    if (!m_pendingDirty) {
        m_pendingDirty = true;
        if (m_undoStack.isEmpty())
            emit canUndoChanged(true);
        if (!m_redoStack.isEmpty()) {
            m_redoStack.clear();
            emit canRedoChanged(false);
        }
    }
    m_undoDebounce.start(kUndoCoalesceMs);
}

void Project::commitPendingUndoPoint()
{
    if (!m_pendingDirty)
        return;
    m_undoDebounce.stop();
    m_pendingDirty = false;

    const QByteArray now = snapshot();
    if (now == m_lastSettledSnapshot) {
        if (m_undoStack.isEmpty())
            emit canUndoChanged(false); // the whole burst netted out to nothing
        return;
    }
    m_undoStack.push_back(m_lastSettledSnapshot);
    while (m_undoStack.size() > kMaxUndoDepth)
        m_undoStack.removeFirst();
    m_lastSettledSnapshot = now;
}

namespace {

// Whether two snapshots differ in the media pool alone, its files or the
// clips cut from them (and so maybe in the format version: they need a newer
// one, and in what their copies on the timeline are called).
bool onlyMediaDiffers(const QByteArray &a, const QByteArray &b)
{
    json ja = json::parse(a.begin(), a.end(), nullptr, false);
    json jb = json::parse(b.begin(), b.end(), nullptr, false);
    if (!ja.is_object() || !jb.is_object())
        return false;
    for (json *j : {&ja, &jb}) {
        j->erase("media");
        j->erase("clips");
        j->erase("version");
        if (j->contains("timeline") && (*j)["timeline"].contains("clips"))
            for (json &c : (*j)["timeline"]["clips"]) {
                c.erase("name");
                c.erase("cutFrom");
            }
    }
    return ja == jb;
}

} // namespace

void Project::undo()
{
    commitPendingUndoPoint(); // don't drop an in-flight edit under Ctrl+Z
    if (m_undoStack.isEmpty())
        return;
    m_redoStack.push_back(m_lastSettledSnapshot);
    // Measured since it was settled, maybe: the values aren't undone.
    const QByteArray prev = withMeasured(m_undoStack.takeLast(), nullptr);
    m_lastStepOnlyMedia = onlyMediaDiffers(prev, m_lastSettledSnapshot);
    restoreSnapshot(prev);
    m_lastSettledSnapshot = prev;
    emit canUndoChanged(!m_undoStack.isEmpty());
    emit canRedoChanged(true);
}

void Project::redo()
{
    commitPendingUndoPoint();
    if (m_redoStack.isEmpty())
        return;
    m_undoStack.push_back(m_lastSettledSnapshot);
    const QByteArray next = withMeasured(m_redoStack.takeLast(), nullptr);
    m_lastStepOnlyMedia = onlyMediaDiffers(next, m_lastSettledSnapshot);
    restoreSnapshot(next);
    m_lastSettledSnapshot = next;
    emit canUndoChanged(true);
    emit canRedoChanged(!m_redoStack.isEmpty());
}
