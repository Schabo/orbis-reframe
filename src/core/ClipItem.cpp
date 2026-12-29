#include "ClipItem.h"

#include <algorithm>
#include <cmath>

void ColorGrade::clamp()
{
    exposureEv = std::clamp(exposureEv, kMinExposureEv, kMaxExposureEv);
    contrast = std::clamp(contrast, kMinPercent, kMaxPercent);
    saturation = std::clamp(saturation, kMinPercent, kMaxPercent);
    temperature = std::clamp(temperature, kMinPercent, kMaxPercent);
    lutStrength = std::clamp(lutStrength, 0.0f, kMaxPercent);
}

color::Grade ColorGrade::render(std::string *lutError) const
{
    color::Grade g;
    g.adjust = packed();
    if (!lut.isEmpty()) {
        g.lut = color::cachedCube(lut.toStdString(), lutError);
        g.lutMix = lutStrength / 100.0f;
    }
    return g;
}

color::Grade ClipItem::renderGrade(std::string *lutError, std::string *lookError) const
{
    color::Grade g = color.render(lutError);
    g.effects = effects.render();
    if (effects.look && effects.look->active()) {
        const fx::Look &l = *effects.look;
        std::shared_ptr<const color::Lut3D> lut;
        if (!l.lut.empty()) {
            lut = color::cachedCube(l.lut, lookError);
        } else {
            lut = color::look::presetLut(l.preset);
            if (!lut && lookError)
                *lookError = "this version doesn't have the look \"" + l.preset + "\"";
        }
        g.setLook(std::move(lut), l.strength / 100.0f);
    }
    return g;
}

qint64 ClipItem::frameDurationMs() const { return std::max<qint64>(1, std::llround(1000.0 / fps)); }

void ClipItem::resetEditsToFullSource()
{
    trimInMs = 0;
    trimOutMs = sourceDurationMs;
    reframe.clear();
    for (ReframeTrack &t : panes)
        t.clear();
}

bool ClipItem::setRange(qint64 inMs, qint64 outMs)
{
    // A clip shorter than kMinTrimMs can't satisfy the gap; just span it whole.
    if (sourceDurationMs <= kMinTrimMs) {
        inMs = 0;
        outMs = sourceDurationMs;
    } else {
        inMs = std::clamp<qint64>(inMs, 0, sourceDurationMs - kMinTrimMs);
        outMs = std::clamp<qint64>(outMs, inMs + kMinTrimMs, sourceDurationMs);
    }
    if (inMs == trimInMs && outMs == trimOutMs)
        return false;
    trimInMs = inMs;
    trimOutMs = outMs;
    return true;
}

bool ClipItem::setTrimIn(qint64 positionMs)
{
    const qint64 clamped = std::clamp<qint64>(positionMs, 0, sourceDurationMs);
    return setRange(std::min(clamped, trimOutMs - kMinTrimMs), trimOutMs);
}

bool ClipItem::setTrimOut(qint64 positionMs)
{
    const qint64 clamped = std::clamp<qint64>(positionMs, 0, sourceDurationMs);
    return setRange(trimInMs, std::max(clamped, trimInMs + kMinTrimMs));
}

bool ClipItem::clearTrim() { return setRange(0, sourceDurationMs); }

bool ClipItem::upsertReframeKey(qint64 sourceMs, const ReframePose &pose, int pane)
{
    if (flat)
        return false; // a flat clip isn't reframed
    // upsert always lands a key (insert, or overwrite an existing pose).
    paneTrack(pane).upsert(sourceMs, pose, frameDurationMs());
    return true;
}

bool ClipItem::removeKeysOutsideTrim()
{
    bool removed = reframe.removeOutside(trimInMs, trimOutMs);
    for (ReframeTrack &t : panes)
        removed = t.removeOutside(trimInMs, trimOutMs) || removed;
    return removed;
}

bool ClipItem::removeReframeKeyNear(qint64 sourceMs, int pane)
{
    return paneTrack(pane).removeNear(sourceMs, kReframeDeleteSnapMs);
}

bool ClipItem::removeReframeKeys(const QList<qint64> &sourceMs, int pane)
{
    return paneTrack(pane).removeTimes(sourceMs);
}

bool ClipItem::clearReframe(int pane)
{
    ReframeTrack &t = paneTrack(pane);
    if (t.isEmpty())
        return false;
    t.clear();
    return true;
}

int ClipItem::addReframeGroup(const QList<qint64> &sourceMs, int pane)
{
    if (flat)
        return 0;
    ReframeTrack &t = paneTrack(pane);
    const int group = t.newGroup();
    if (!t.setKeysGroup(sourceMs, group))
        return 0;
    // The group's transform starts as its one offset keyframe, at the
    // group's first key: the offset the whole group gets until more are set.
    for (const ReframeKey &k : t.keys())
        if (k.group == group) {
            t.setGroupOffsetKeys(group,
                                 {OffsetKey{k.timeMs, GroupOffset{}, keytrack::kNewKeyEase}});
            break;
        }
    return group;
}

bool ClipItem::setSplit(const pane::Split &s)
{
    const pane::Split c = s.clamped();
    if (flat || c == split)
        return false;
    split = c;
    return true;
}

bool ClipItem::setSpeed(double s)
{
    if (!std::isfinite(s))
        return false;
    s = std::clamp(s, kMinSpeed, kMaxSpeed);
    if (std::abs(s - speed) < 1e-9)
        return false;
    speed = s;
    return true;
}

bool ClipItem::setFit(Fit f)
{
    if (fit == f)
        return false;
    fit = f;
    return true;
}

bool ClipItem::setBlurPlates(bool on)
{
    if (flat)
        return false; // the blur works on the sphere
    if (blurPlates == on)
        return false;
    blurPlates = on;
    return true;
}

bool ClipItem::setPlateScan(const QString &key)
{
    if (flat || plateScan == key)
        return false;
    plateScan = key;
    return true;
}

bool ClipItem::setBlurAdditions(const std::vector<privacy::BlurAddition> &additions)
{
    if (flat)
        return false;
    if (blurAdditions == additions)
        return false;
    blurAdditions = additions;
    return true;
}

bool ClipItem::setBlurRemovals(const std::vector<privacy::BlurRemoval> &removals)
{
    if (flat)
        return false;
    if (blurRemovals == removals)
        return false;
    blurRemovals = removals;
    return true;
}

bool ClipItem::setColorGrade(const ColorGrade &grade)
{
    ColorGrade clamped = grade;
    clamped.clamp();
    if (clamped == color)
        return false;
    color = clamped;
    return true;
}

bool ClipItem::setEffects(const fx::ClipEffects &e)
{
    fx::ClipEffects clamped = e;
    clamped.clamp();
    if (clamped == effects)
        return false;
    effects = clamped;
    return true;
}

bool ClipItem::setStabilization(const orbiscore::StabConfig &config)
{
    if (flat)
        return false; // no gyro data
    if (config == stabilization)
        return false;
    stabilization = config;
    return true;
}

QList<ClipItem::Mark> ClipItem::shownMarks(const QList<qint64> &cameraMarks) const
{
    return highlight::shown(marks, hiddenMarks, flat ? QList<qint64>() : cameraMarks);
}

bool ClipItem::addMark(qint64 sourceMs, const QList<qint64> &cameraMarks)
{
    return highlight::add(marks, hiddenMarks, sourceMs, sourceDurationMs, frameDurationMs(),
                          flat ? QList<qint64>() : cameraMarks);
}

bool ClipItem::removeMarkNear(qint64 sourceMs, const QList<qint64> &cameraMarks)
{
    return highlight::removeNear(marks, hiddenMarks, sourceMs, trimInMs, trimOutMs,
                                 flat ? QList<qint64>() : cameraMarks);
}

bool ClipItem::removeMark(qint64 sourceMs) { return marks.removeOne(sourceMs); }

bool ClipItem::setMarkHidden(qint64 sourceMs, bool hidden)
{
    if (flat)
        return false; // no camera marks
    return highlight::setHidden(hiddenMarks, sourceMs, hidden);
}

bool ClipItem::showHiddenMarks()
{
    if (hiddenMarks.isEmpty())
        return false;
    hiddenMarks.clear();
    return true;
}
