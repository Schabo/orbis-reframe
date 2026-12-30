// src/ui/RenderJobs: the edit model as playback, the export and a
// screenshot are handed it -- the audio mix, the overlays (what's left out,
// in which order), titles, transitions (their layers and crossfading
// sound), a main-track clip's export job, and the suggested file names. No
// GPU, no media.

#include "RenderJobs.h"
#include "ClipViewSource.h"
#include <InsetCompositor.h>
#include "PlaybackController.h"

#include "PrivacyBlur.h"
#include "ReframeExportController.h"
#include "StabilizerCache.h"
#include "TitleRender.h"
#include "GaugeRender.h"
#include "GaugeSource.h"
#include "TelemetryCache.h"
#include "TitleSource.h"
#include "../core/TitleClock.h"
#include "../core/ClipItem.h"
#include "../core/MediaPool.h"
#include "../core/ProjectFolder.h"
#include "../core/Timeline.h"

#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QHash>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QTimeZone>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

// What a paused player draws at `ms` once its thread has made the pictures of
// all `count` titles there.
std::vector<EquirectViewportWindow::InsetDraw> drawnAt(InsetFeed &player, qint64 ms, size_t count)
{
    std::vector<EquirectViewportWindow::InsetDraw> drawn = player.frameFor(ms, false);
    for (int i = 0; i < 1000 && drawn.size() < count; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        drawn = player.frameFor(ms, false);
    }
    return drawn;
}

bool near(double a, double b, double eps = 1e-4) { return std::abs(a - b) < eps; }

// The different pictures among those inserted, by content. A list compared
// for equality, not a std::set: ordering byte vectors makes GCC 14's
// -Wstringop-overread misfire inside libstdc++, and only equality matters.
struct DistinctPictures {
    std::vector<std::vector<uint8_t>> seen;
    void insert(const std::vector<uint8_t> &picture)
    {
        if (std::find(seen.begin(), seen.end(), picture) == seen.end())
            seen.push_back(picture);
    }
    size_t size() const { return seen.size(); }
};

// Where the export draws a title job's picture at clip-local `localMs`
// (before its motion), and that picture.
inset::Rect titleRect(const exportpipe::InsetClipJob &j, qint64 localMs, int outW = 1920,
                      int outH = 1080, exportpipe::Still *still = nullptr)
{
    const exportpipe::Still pic = j.still->at(localMs);
    if (still)
        *still = pic;
    const inset::Look l =
        inset::anchored(j.lookAt(j.trimInMs + localMs), pic.widthPerSize, pic.anchorX);
    return inset::place(l, {}, double(pic.width) / pic.height, outW, outH);
}

void testMix()
{
    Timeline t;
    const int music = t.addTrack(Track::Kind::Audio, "Music");
    const int muted = t.addTrack(Track::Kind::Audio, "Muted");
    t.setTrackAudio(music, -6.0, false);
    t.setTrackAudio(muted, 0.0, true);
    const int a = t.addAudioClip(music, "/m/a.wav", 5000, 1000);
    t.setAudioClipLevel(a, -6.0, false);
    t.setTrackClipFades(a, 500, 250);
    const int quiet = t.addAudioClip(music, "/m/quiet.wav", 1000, 8000);
    t.setAudioClipLevel(quiet, 0.0, true);
    t.addAudioClip(music, "/m/gone.wav", 1000, 10000);
    t.addAudioClip(muted, "/m/b.wav", 1000, 0);
    t.setSourcesMissing({{"/m/gone.wav", true}});

    const std::vector<orbiscore::MixClip> mix = renderjobs::mixClips(t);
    CHECK(mix.size() == 1); // muted track, muted clip and missing file left out
    if (mix.size() == 1) {
        const orbiscore::MixClip &m = mix[0];
        CHECK(m.parts.size() == 1 && m.parts[0].path == "/m/a.wav" && m.parts[0].startUs == 0);
        CHECK(m.startFrame == 1000 * 48 && m.lengthFrames == 5000 * 48 && m.inFrame == 0);
        CHECK(near(m.gain, std::pow(10.0, -12.0 / 20.0))); // clip + track
        CHECK(m.fadeInFrames == 500 * 48 && m.fadeOutFrames == 250 * 48);
    }

    // The clips the export warns about when the voice modes can't run: the
    // mixed ones with a voice mode, not the left-out ones.
    CHECK(renderjobs::voiceModeClips(t).empty());
    orbiscore::NoiseReduction voice;
    voice.mode = orbiscore::NoiseMode::VoiceAmbience;
    for (const int id : {a, quiet})
        t.setAudioClipNoise(id, voice);
    const auto voiced = renderjobs::voiceModeClips(t);
    CHECK(voiced.size() == 1 && voiced[0].first == "a.wav" &&
          voiced[0].second == orbiscore::NoiseMode::VoiceAmbience);
    voice.mode = orbiscore::NoiseMode::Wind;
    t.setAudioClipNoise(a, voice);
    CHECK(renderjobs::voiceModeClips(t).empty());

    // Exporting a part [fromMs, toMs): only the clips whose sound reaches
    // into it (a's is 1-6 s).
    voice.mode = orbiscore::NoiseMode::Voice;
    t.setAudioClipNoise(a, voice);
    CHECK(renderjobs::voiceModeClips(t, 0, 0).size() == 1); // the whole timeline
    CHECK(renderjobs::voiceModeClips(t, 6000, 9000).empty());
    CHECK(renderjobs::voiceModeClips(t, 0, 1000).empty());
    CHECK(renderjobs::voiceModeClips(t, 5999, 9000).size() == 1);
    CHECK(renderjobs::voiceModeClips(t, 0, 1001).size() == 1);
}

void testOverlays()
{
    Timeline t;
    const int v1 = t.addTrack(Track::Kind::Video, "V1");
    const int v2 = t.addTrack(Track::Kind::Video, "V2");
    const int hidden = t.addTrack(Track::Kind::Video, "Hidden");
    t.setTrackAudio(hidden, 0.0, true);
    const int c1 = t.addVideoClip(v1, "/v/one.mp4", 4000, 0, 1920, 1080);
    const int c2 = t.addVideoClip(v2, "/v/two.mp4", 4000, 500, 1080, 1920);
    t.addVideoClip(hidden, "/v/hidden.mp4", 4000, 0, 1920, 1080);
    t.addVideoClip(v2, "/v/gone.mp4", 1000, 6000, 1920, 1080);
    t.setSourcesMissing({{"/v/gone.mp4", true}});
    inset::Look keyed;
    keyed.centerX = 0.25f;
    t.upsertTrackClipInsetKey(c2, 1000, keyed);

    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1920, 1080, privacy);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy);
    CHECK(feed.size() == 2 && jobs.size() == 2);
    if (feed.size() != 2 || jobs.size() != 2)
        return;
    // Bottom-most first: the track listed last draws first.
    const int i1 = t.trackIndexOfId(v1), i2 = t.trackIndexOfId(v2);
    const int first = i1 > i2 ? c1 : c2;
    CHECK(feed[0].id == first);
    CHECK(jobs[0].path == (first == c1 ? "/v/one.mp4" : "/v/two.mp4"));
    for (size_t k = 0; k < feed.size(); ++k) {
        CHECK(jobs[k].path == feed[k].path.toStdString());
        CHECK(jobs[k].startMs == feed[k].startMs && near(jobs[k].aspect, feed[k].aspect));
    }
    const size_t k2 = feed[0].id == c2 ? 0 : 1;
    CHECK(near(feed[k2].aspect, 1080.0 / 1920.0));
    CHECK(near(jobs[k2].lookAt(1000).centerX, 0.25f)); // its key, sampled
    CHECK(jobs[1 - k2].lookAt(1000).centerX != 0.25f); // the other keeps its own look
}

// A title is its text's picture, placed by its text size; blank text
// draws nothing.
void testTitles()
{
    Timeline t;
    t.appendClip("/c/ride.insv", 20000, 30.0);
    const int v = t.addTrack(Track::Kind::Video, "Text");
    title::Style style;
    // Longer than "Hi": with Sans Serif, padding can make a two-letter picture
    // square on some systems (padX is larger than padY relative to the glyphs).
    style.text = "Hello";
    const int id = t.addTitleClip(v, 1000, style);
    title::Style blank;
    blank.text = "  ";
    t.addTitleClip(v, 8000, blank);

    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1920, 1080, privacy);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy);
    CHECK(feed.size() == 1 && jobs.size() == 1);
    if (feed.size() != 1 || jobs.size() != 1)
        return;
    const InsetFeed::Clip &f = feed[0];
    CHECK(f.id == id && f.path.isEmpty() && f.still);
    const exportpipe::Still fp = f.still->at(0);
    CHECK(fp.rgba && fp.width > 0 && fp.height > 0);
    CHECK(fp.width > fp.height);         // a single line of text is wider than tall
    CHECK(f.still->nextChange(0) == -1); // the same all along
    // Some of the picture is text, some clear.
    int opaque = 0, clear = 0;
    for (size_t i = 3; i < fp.rgba->size(); i += 4)
        (*fp.rgba)[i] == 255 ? ++opaque : (*fp.rgba)[i] == 0 ? ++clear : 0;
    CHECK(opaque > 0 && clear > 0);
    const exportpipe::InsetClipJob &j = jobs[0];
    exportpipe::Still jp;
    // The picture's height follows the text size: ~8% of 1080 for the font,
    // plus the line's leading and padding.
    const inset::Rect r = titleRect(j, 0, 1920, 1080, &jp);
    CHECK(j.still && near(j.aspect, double(jp.width) / jp.height));
    CHECK(r.h > 0.08 * 1080 && r.h < 0.08 * 1080 * 2.0);
    CHECK(near(r.x + r.w / 2, 960.0, 1.0) && near(r.y + r.h / 2, 540.0, 1.0));
    // Playback's picture is smaller or the same, placed the same.
    CHECK(near(double(fp.width) / fp.height, j.aspect, 0.05));
    CHECK(near(r.w / 1920, f.look.width * fp.widthPerSize, 0.01));

    // Left-aligned, its position is its left edge, in playback and the
    // export alike, and stays there as the text grows; a box's edge, when
    // it has one.
    const auto leftEdge = [&t, &privacy] {
        const std::vector<exportpipe::InsetClipJob> js =
            renderjobs::insetJobs(t, 1920, 1080, privacy);
        const std::vector<InsetFeed::Clip> fs = renderjobs::insetFeed(t, 1920, 1080, privacy);
        if (js.size() != 1 || fs.size() != 1)
            return -1.0;
        const inset::Rect r = titleRect(js[0], 0);
        // Playback places it the same (title::drawnLook, its own picture).
        const InsetFeed::Clip &ff = fs[0];
        const exportpipe::Still fp = ff.still->at(0);
        const inset::Look pl = title::drawnLook(ff.look, fp.widthPerSize, fp.anchorX);
        const inset::Rect pr = inset::place(pl, {}, double(fp.width) / fp.height, 1920, 1080);
        return near(pr.x, r.x, 2.0) ? r.x : -2.0;
    };
    style.align = title::Align::Left;
    t.setTrackClipTitle(id, style);
    inset::Look at = t.trackClipById(id)->look;
    at.centerX = 0.1f;
    t.setTrackClipInset(id, at, {});
    const titlerender::Picture pic = titlerender::render(style, 400);
    const double pad = pic.anchorX * pic.width; // the picture's margin left of the text
    const double x0 = leftEdge();
    CHECK(x0 > 0.0 && near(x0 + pad * (0.08 * 1080 / 400.0), 0.1 * 1920, 2.0));
    style.text = "Hi there, a longer line";
    t.setTrackClipTitle(id, style);
    CHECK(near(leftEdge(), x0, 1.0));
    // Right-aligned: its right edge.
    style.align = title::Align::Right;
    t.setTrackClipTitle(id, style);
    {
        const std::vector<exportpipe::InsetClipJob> js =
            renderjobs::insetJobs(t, 1920, 1080, privacy);
        const titlerender::Picture rp = titlerender::render(style, 400);
        const inset::Rect r = titleRect(js[0], 0);
        const double margin = (1.0 - rp.anchorX) * r.w;
        CHECK(near(r.x + r.w - margin, 0.1 * 1920, 2.0));
    }
    // A new alignment moves the title so its text stays where it was.
    const title::Style centred = [&] {
        title::Style c = style;
        c.align = title::Align::Centre;
        return c;
    }();
    const double before = [&] {
        const auto js = renderjobs::insetJobs(t, 1920, 1080, privacy);
        const inset::Rect r = titleRect(js[0], 0);
        return r.x + r.w / 2;
    }();
    t.setTrackClipTitle(id, centred, renderjobs::titleAnchorShift(style, centred, 1920, 1080));
    {
        const auto js = renderjobs::insetJobs(t, 1920, 1080, privacy);
        const inset::Rect r = titleRect(js[0], 0);
        CHECK(near(r.x + r.w / 2, before, 1.0));
    }
}

// A title's motion: playback and the export move it the same way, and
// playback says how far it's from where the clip puts it (a drag then
// reports the clip's position).
void testTitleMotion()
{
    Timeline t;
    t.appendClip("/c/ride.insv", 20000, 30.0);
    const int v = t.addTrack(Track::Kind::Video, "Text");
    title::Style style;
    style.text = "Moving";
    style.align = title::Align::Left;
    inset::Motion m;
    m.in = {inset::Motion::Kind::Slide, inset::Motion::Side::Bottom, 1000};
    m.out = {inset::Motion::Kind::Pop, inset::Motion::Side::Left, 500};
    const int id = t.addTitleClip(v, 2000, style, 4000, title::defaultLook(), m);
    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1920, 1080, privacy);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy);
    CHECK(feed.size() == 1 && jobs.size() == 1);
    if (feed.size() != 1 || jobs.size() != 1)
        return;
    CHECK(feed[0].motion == m && jobs[0].motion == m && near(feed[0].outAspect, 1920.0 / 1080));
    InsetFeed player;
    player.setClips(feed);
    const exportpipe::InsetClipJob &j = jobs[0];
    const TrackClip &c = *t.trackClipById(id);
    for (qint64 ms : {2000, 2300, 2999, 4000, 5700, 5999}) {
        const std::vector<EquirectViewportWindow::InsetDraw> drawn = drawnAt(player, ms, 1);
        CHECK(drawn.size() == 1);
        if (drawn.size() != 1)
            continue;
        const EquirectViewportWindow::InsetDraw &d = drawn[0];
        const qint64 local = ms - c.startMs;
        const exportpipe::Still jp = j.still->at(local);
        const inset::Look el = inset::moved(
            inset::anchored(j.lookAt(c.sourceAtLocalMs(local)), jp.widthPerSize, jp.anchorX),
            j.motion, local, j.spanMs(), j.aspect, 1920.0 / 1080);
        const inset::Rect er = inset::place(el, {}, j.aspect, 1920, 1080);
        const inset::Rect pr = inset::place(d.look, {}, d.aspect, 1920, 1080);
        CHECK(near(pr.x, er.x, 2.0) && near(pr.y, er.y, 2.0) && near(pr.w, er.w, 2.0));
        // Where the clip puts it, back from where it's drawn.
        CHECK(near(d.look.centerY - d.anchorDy, c.look.centerY, 1e-5));
        if (ms == 2000)
            CHECK(er.y >= 1080 - 1); // just below the frame
        if (ms == 4000)
            CHECK(near(el.centerY, c.look.centerY, 1e-6)); // at rest
    }
}

// The columns of a picture with any ink (alpha above `min`): first, last.
std::pair<int, int> inkColumns(const titlerender::Picture &p, int min = 16)
{
    int first = p.width, last = -1;
    for (int y = 0; y < p.height; ++y)
        for (int x = 0; x < p.width; ++x)
            if ((*p.rgba)[(size_t(y) * p.width + x) * 4 + 3] > min) {
                first = std::min(first, x);
                last = std::max(last, x);
            }
    return {first, last};
}

// Typing on: how many letters show when, the picture at each state, and the
// typed part lined up by the alignment.
void testTypeOn()
{
    // Letters as a reader counts them: an accent on its letter is one, a
    // line break and a space are one each.
    CHECK(titlerender::graphemeCount(QString::fromUtf8("He\xcc\x81\ny o")) == 6);
    CHECK(titlerender::graphemeCount(QString()) == 0);

    inset::Motion m;
    m.in = {inset::Motion::Kind::Type, inset::Motion::Side::Left, 1000};
    m.out = {inset::Motion::Kind::Type, inset::Motion::Side::Left, 500};
    // Over the In: ceil(q * n), all (-1) once typed; at rest all; over the
    // Out the reverse.
    CHECK(titlerender::visibleAt(10, m, 0, 4000) == 0);
    CHECK(titlerender::visibleAt(10, m, 1, 4000) == 1);
    CHECK(titlerender::visibleAt(10, m, 100, 4000) == 1);
    CHECK(titlerender::visibleAt(10, m, 101, 4000) == 2);
    CHECK(titlerender::visibleAt(10, m, 300, 4000) == 3); // not 4: 0.3 * 10 is 3
    CHECK(titlerender::visibleAt(10, m, 999, 4000) == -1);
    CHECK(titlerender::visibleAt(10, m, 2000, 4000) == -1);
    CHECK(titlerender::visibleAt(10, m, 3500, 4000) == -1);
    CHECK(titlerender::visibleAt(10, m, 3550, 4000) == 9);
    CHECK(titlerender::visibleAt(10, m, 3999, 4000) == 1);
    CHECK(titlerender::visibleAt(10, m, 4000, 4000) == 0);
    // Too short for both: each in its share, as the slides.
    CHECK(titlerender::visibleAt(10, m, 500, 750) == -1);
    CHECK(titlerender::visibleAt(10, m, 250, 750) == 5);
    // A slide doesn't type.
    inset::Motion slide;
    slide.in = {inset::Motion::Kind::Slide, inset::Motion::Side::Left, 1000};
    CHECK(titlerender::visibleAt(10, slide, 100, 4000) == -1);

    // The pictures: the same size, anchor and box all along; the typed part
    // lined up by the alignment; a line typed in full as in the full text.
    for (const title::Align align :
         {title::Align::Left, title::Align::Centre, title::Align::Right}) {
        title::Style style;
        style.text = "Typing on\nslowly";
        style.align = align;
        style.box.on = true;
        style.outline.on = true;
        const titlerender::Picture full = titlerender::render(style, 60);
        const titlerender::Picture none = titlerender::render(style, 60, 0);
        const titlerender::Picture some = titlerender::render(style, 60, 3);   // "Typ"
        const titlerender::Picture line2 = titlerender::render(style, 60, 13); // + "\nslo"
        const titlerender::Picture all = titlerender::render(style, 60, 16);
        CHECK(all.rgba == full.rgba); // every letter: the full picture
        // Measured without being drawn, and nothing there for blank text.
        CHECK(titlerender::sizeOf(style, 60) == QSize(full.width, full.height));
        title::Style unseen = style;
        unseen.text = "Only measured";
        CHECK(titlerender::sizeOf(unseen, 61).isValid() && titlerender::cached(unseen, 61).empty());
        unseen.text = " \n ";
        CHECK(!titlerender::sizeOf(unseen, 61).isValid());
        for (const titlerender::Picture *p : {&none, &some, &line2}) {
            CHECK(p->width == full.width && p->height == full.height &&
                  p->widthPerFontPx == full.widthPerFontPx && p->anchorX == full.anchorX);
            CHECK(p->rgba != full.rgba && *p->rgba != *full.rgba);
            // The box is there from the start: its corner as in the full one.
            const size_t corner = (size_t(full.height / 2) * full.width + 3) * 4 + 3;
            CHECK((*p->rgba)[corner] == (*full.rgba)[corner]);
        }
        // Without a box: nothing at all before the first letter.
        title::Style bare = style;
        bare.box.on = false;
        const titlerender::Picture blank = titlerender::render(bare, 60, 0);
        CHECK(inkColumns(blank).second < 0);
        // The typed part of a line sits where the alignment says: from the
        // text's left edge, round its middle, or up to its right edge.
        const titlerender::Picture part = titlerender::render(bare, 60, 3);
        const titlerender::Picture whole = titlerender::render(bare, 60);
        const auto [pf, pl] = inkColumns(part);
        const auto [wf, wl] = inkColumns(whole);
        CHECK(pf > wf - 1 && pl < wl + 1 && pl - pf < (wl - wf) / 2);
        if (align == title::Align::Left)
            CHECK(std::abs(pf - wf) <= 1);
        else if (align == title::Align::Right)
            CHECK(std::abs(pl - wl) <= 6); // the last letter's side bearing
        else
            CHECK(std::abs((pf + pl) / 2.0 - part.width / 2.0) <= 6);
        // The second line under way: the first drawn whole, as in the full
        // picture -- the top rows match.
        const titlerender::Picture l2 = titlerender::render(bare, 60, 13);
        int differ = 0;
        for (int y = 0; y < l2.height / 3; ++y)
            for (int x = 0; x < l2.width; ++x)
                differ += (*l2.rgba)[(size_t(y) * l2.width + x) * 4 + 3] !=
                          (*whole.rgba)[(size_t(y) * l2.width + x) * 4 + 3];
        CHECK(differ == 0);
    }
    // Left-aligned, the typed letters are where the full line has them: no
    // reshaping as more come.
    {
        title::Style style;
        style.text = "AVATAR Wave";
        style.align = title::Align::Left;
        const titlerender::Picture whole = titlerender::render(style, 60);
        const titlerender::Picture part = titlerender::render(style, 60, 4); // "AVAT"
        const int split = inkColumns(titlerender::render(style, 60, 3)).second - 2;
        int differ = 0;
        for (int y = 0; y < whole.height; ++y)
            for (int x = 0; x < split; ++x)
                differ += std::abs((*part.rgba)[(size_t(y) * whole.width + x) * 4 + 3] -
                                   (*whole.rgba)[(size_t(y) * whole.width + x) * 4 + 3]) > 1;
        CHECK(differ == 0);
    }

    // TitleSource: its state and when it next changes, against every ms.
    title::Style style;
    style.text = "Typed caption";
    const int n = titlerender::graphemeCount(style.text);
    TitleSource src(style, m, 3000, 40, 1920, 1080);
    for (qint64 t = 0; t <= 3000; t += 7) {
        const int now = src.stateAt(t);
        CHECK(now == titlerender::visibleAt(n, m, t, 3000));
        qint64 expect = -1;
        for (qint64 u = t + 1; u <= 3000; ++u)
            if (src.stateAt(u) != now) {
                expect = u;
                break;
            }
        CHECK(src.nextChange(t) == expect);
    }
    // A title that doesn't type: one picture, today's.
    TitleSource still(style, slide, 3000, 40, 1920, 1080);
    CHECK(still.nextChange(0) == -1 && still.stateAt(500) == -1);
    CHECK(still.at(0).rgba == titlerender::render(style, 40).rgba);
    // Same order as TitleSource: widthScale = outH/outW, then *= widthPerFontPx.
    CHECK(still.at(0).widthPerSize ==
          titlerender::render(style, 40).widthPerFontPx * (1080.0 / 1920.0));
}

// Playback and the export show the same typed picture at the same moment,
// placed the same: playback once its decoder thread has made it.
void testTypeOnFeedVsExport()
{
    Timeline t;
    t.appendClip("/c/ride.insv", 20000, 30.0);
    const int v = t.addTrack(Track::Kind::Video, "Text");
    title::Style style;
    style.text = "Typed on, and off";
    style.align = title::Align::Right;
    style.shadow.on = true;
    inset::Motion m;
    m.in = {inset::Motion::Kind::Type, inset::Motion::Side::Left, 1500};
    m.out = {inset::Motion::Kind::Type, inset::Motion::Side::Left, 600};
    inset::Look look = title::defaultLook();
    look.centerX = 0.9f;
    const int id = t.addTitleClip(v, 2000, style, 4000, look, m);
    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1920, 1080, privacy);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy);
    CHECK(feed.size() == 1 && jobs.size() == 1);
    if (feed.size() != 1 || jobs.size() != 1)
        return;
    InsetFeed player;
    player.setClips(feed);
    const exportpipe::InsetClipJob &j = jobs[0];
    const TrackClip &c = *t.trackClipById(id);
    const auto shown = [&](qint64 ms, const exportpipe::Still &want) {
        // Ready within a while (the decoder thread renders it).
        for (int i = 0; i < 400; ++i) {
            const auto drawn = player.frameFor(ms, false);
            if (drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *want.rgba)
                return drawn;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return std::vector<EquirectViewportWindow::InsetDraw>();
    };
    std::set<const void *> pictures;
    for (qint64 ms : {2000, 2010, 2500, 3000, 3499, 3600, 5000, 5450, 5700, 5999}) {
        const qint64 local = ms - c.startMs;
        exportpipe::Still jp;
        const inset::Rect er = titleRect(j, local, 1920, 1080, &jp);
        CHECK(!jp.empty());
        if (jp.empty())
            continue;
        pictures.insert(jp.rgba.get());
        const auto drawn = shown(ms, jp);
        CHECK(drawn.size() == 1);
        if (drawn.size() != 1)
            continue;
        const inset::Rect pr = inset::place(drawn[0].look, {}, drawn[0].aspect, 1920, 1080);
        CHECK(near(pr.x, er.x, 1.0) && near(pr.y, er.y, 1.0) && near(pr.w, er.w, 1.0));
    }
    // A picture per state: 0, 1, 6 and 12 letters typed on, all of them, 16
    // and 9 typed off -- and 1 again (the same picture as before).
    CHECK(pictures.size() == 7);
}

// The clock's fields: their values per locale, without a recording time,
// escaped braces.
void testClockFields()
{
    const QDateTime at(QDate(2025, 8, 16), QTime(14, 5, 9), QTimeZone::UTC);
    const QLocale gb(QLocale::English, QLocale::UnitedKingdom);
    const QLocale us(QLocale::English, QLocale::UnitedStates);
    const QLocale de(QLocale::German, QLocale::Germany);
    CHECK(title::withFields("{time}", at, gb) == "14:05");
    CHECK(title::withFields("{time:ss}", at, gb) == "14:05:09");
    CHECK(title::withFields("{time:ss}", at, de) == "14:05:09");
    CHECK(title::withFields("{date}", at, gb) == gb.toString(at.date(), QLocale::LongFormat));
    // 12-hour where the locale writes it so.
    const QString usTime = title::withFields("{time}", at, us);
    const QString usSeconds = title::withFields("{time:ss}", at, us);
    CHECK(usTime == us.toString(at.time(), QLocale::ShortFormat));
    CHECK(usTime.startsWith("2:05") && usTime.contains("PM"));
    CHECK(usSeconds.startsWith("2:05:09") && usSeconds.contains("PM"));
    CHECK(title::withFields("At {time} on {date}.", at, gb) ==
          "At 14:05 on " + gb.toString(at.date(), QLocale::LongFormat) + ".");
    // Nothing says when: placeholders, no date.
    CHECK(title::withFields("{time}|{time:ss}|{date}", QDateTime(), gb) == "--:--|--:--:--|");
    // Braces that aren't fields.
    CHECK(title::withFields("{{time} {x} {time", at, gb) == "{time} {x} {time");
    CHECK(title::withFields("}{{{time}", at, gb) == "}{14:05");
    CHECK(title::hasFields("a {date}") && title::hasFields("{{{time}"));
    CHECK(!title::hasFields("{{time}") && !title::hasFields("{x}") && !title::hasFields("plain"));
    // The hours chosen rather than the system's.
    using title::Hours;
    CHECK(title::withFields("{time}", at, us, Hours::H24) == "14:05");
    CHECK(title::withFields("{time:ss}", at, us, Hours::H24) == "14:05:09");
    CHECK(title::withFields("{time}", at, us, Hours::H12) == usTime);
    CHECK(title::withFields("{time}", at, gb, Hours::H24) == "14:05");
    const QString gb12 = title::withFields("{time:ss}", at, gb, Hours::H12);
    CHECK(gb12.startsWith("2:05:09 ") && gb12.endsWith(gb.pmText()));
    const QString de12 = title::withFields("{time}", at, de, Hours::H12);
    CHECK(de12.startsWith("2:05 ") && de12.endsWith(de.pmText()));
    const QDateTime morning(QDate(2025, 8, 16), QTime(9, 5, 0), QTimeZone::UTC);
    CHECK(title::withFields("{time}", morning, us, Hours::H24) == "09:05");
    // A quoted literal in the locale's format is kept (Canadian French).
    const QLocale ca(QLocale::French, QLocale::Canada);
    CHECK(title::withFields("{time}", at, ca, Hours::H24) ==
          ca.toString(at.time(), QLocale::ShortFormat));
    CHECK(title::hasTimeField("{time:ss}") && !title::hasTimeField("{date} {{time}"));
    const QString old = "Price {time} {{";
    CHECK(title::withFields(title::escapeBraces(old), at, gb) == old);
}

// Which file plays where, and how far into it: trims, speed, cuts.
void testSourceTimeMap()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    const int b = t.appendClip("/c/b.insv", 20000, 30.0);
    t.appendClip("/c/c.mp4", 20000, 30.0, 1920, 1080, 0, true);
    t.setClipTrimIn(a, 2000);
    t.setClipTrimOut(a, 10000); // 0..8 s
    t.setClipTrimIn(b, 3000);
    t.setClipTrimOut(b, 13000);
    t.setClipSpeed(b, 2.0); // 8..13 s; c 13..33 s
    const SourceTimeMap map = renderjobs::sourceTimeMap(t);
    CHECK(map.spans().size() == 3);
    CHECK(map.spanAt(0) == 0 && map.spanAt(7999) == 0);
    CHECK(map.spanAt(8000) == 1); // at the cut the later clip
    CHECK(map.spanAt(13000) == 2 && map.spanAt(99999) == 2);
    CHECK(map.spans()[1].path == "/c/b.insv");
    CHECK(map.sourceMs(0, 0) == 2000 && map.sourceMs(0, 7999) == 9999);
    CHECK(map.sourceMs(1, 8000) == 3000 && map.sourceMs(1, 9000) == 5000); // double speed
    CHECK(map.sourceMs(1, 20000) == 13000);                                // clamped to the span
    CHECK(map.sourceMs(2, 13000) == 0);
    CHECK(map.timelineMsAt(1, 8000, 5000) == 9000);
    CHECK(map.timelineMsAt(1, 8000, 5001) == 9001); // 5002 there: the first that reaches it
    CHECK(map.timelineMsAt(1, 9500, 5000) == 9500);
    CHECK(map.timelineMsAt(1, 8000, 13000) == -1); // only at the span's end
    CHECK(SourceTimeMap().spanAt(0) == -1);
}

// The clock over the main track: trims, speed, cuts, a clip without a
// recording time; when it ticks.
void testClock()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    const int b = t.appendClip("/c/b.insv", 20000, 30.0);
    t.appendClip("/c/c.mp4", 20000, 30.0, 1920, 1080, 0, true);
    t.setClipTrimIn(a, 2000);
    t.setClipTrimOut(a, 10000); // 0..8 s
    t.setClipTrimIn(b, 3000);
    t.setClipTrimOut(b, 13000);
    t.setClipSpeed(b, 2.0); // 8..13 s; c from 13 s
    renderjobs::FieldSources rec;
    rec.recorded.insert("/c/a.insv", QDateTime(QDate(2025, 8, 16), QTime(10, 0, 0)));
    rec.recorded.insert("/c/b.insv", QDateTime(QDate(2025, 8, 16), QTime(23, 59, 50)));
    const title::Clock clock = renderjobs::titleClock(t, rec);
    const auto time = [&](qint64 ms) { return clock.at(ms).time(); };
    CHECK(time(0) == QTime(10, 0, 2)); // the trim-in's source time
    CHECK(time(999) == QTime(10, 0, 2) && time(1000) == QTime(10, 0, 3));
    CHECK(time(7999) == QTime(10, 0, 9));
    CHECK(time(8000) == QTime(23, 59, 53)); // the cut: the later clip
    CHECK(time(9000) == QTime(23, 59, 55)); // at double speed
    CHECK(clock.at(12999).date() == QDate(2025, 8, 17) && time(12999) == QTime(0, 0, 2));
    CHECK(!clock.at(13000).isValid() && !clock.at(40000).isValid());
    CHECK(clock.nextTick(0, 1) == 1000);
    CHECK(clock.nextTick(7500, 1) == 8000); // the next clip
    CHECK(clock.nextTick(8000, 1) == 8500);
    CHECK(clock.nextTick(0, 60) == 8000);
    CHECK(clock.nextTick(8000, 60) == 11500); // midnight
    CHECK(clock.nextTick(12999, 1) == 13000);
    CHECK(clock.nextTick(13000, 1) == -1);
    // Against every ms.
    for (qint64 ms = 0; ms < 13500; ms += 37) {
        const QDateTime now = clock.at(ms);
        qint64 expect = -1;
        for (qint64 u = ms + 1; u <= 13500; ++u)
            if (clock.at(u) != now || u == 8000 || u == 13000) {
                expect = u;
                break;
            }
        CHECK(clock.nextTick(ms, 1) == expect);
    }

    // A title's text over it, typing on, against every few ms: its state
    // and when the picture next changes.
    title::Style style;
    style.text = "{time:ss}";
    inset::Motion m;
    m.in = {inset::Motion::Kind::Type, inset::Motion::Side::Left, 1500};
    TitleSource src(style, m, 3000, 40, 1920, 1080, clock, 6500);
    CHECK(src.textAt(0) == title::withFields(style.text, clock.at(6500)));
    CHECK(clock.at(6500).time() == QTime(10, 0, 8));
    CHECK(src.textAt(1500) != src.textAt(0)); // the cut at 8 s
    const auto state = [&](qint64 ms) { return std::pair(src.textAt(ms), src.stateAt(ms)); };
    for (qint64 ms = 0; ms <= 3000; ms += 13) {
        const auto now = state(ms);
        qint64 expect = -1;
        for (qint64 u = ms + 1; u <= 3000; ++u)
            if (state(u) != now) {
                expect = u;
                break;
            }
        CHECK(src.nextChange(ms) == expect);
    }
    // Without fields the clock is never read: the text as it was, its one
    // picture.
    title::Style plain;
    plain.text = "Plain {x}";
    TitleSource fixed(plain, {}, 3000, 40, 1920, 1080, clock, 6500);
    CHECK(fixed.nextChange(0) == -1 && fixed.textAt(1500) == "Plain {x}");
    CHECK(fixed.at(0).rgba == titlerender::render(plain, 40).rgba);
}

// Playback and the export show the same clock at the same moment, across
// a second and a cut; a date with no recording time shows nothing.
void testClockFeedVsExport()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    t.appendClip("/c/b.insv", 20000, 30.0);
    t.setClipTrimOut(a, 3000);
    const int v = t.addTrack(Track::Kind::Video, "Clock");
    title::Style style;
    style.text = "{time:ss}";
    style.align = title::Align::Right;
    inset::Look look = title::defaultLook();
    look.centerX = 0.95f;
    const int id = t.addTitleClip(v, 1000, style, 4000, look);
    const int none = t.addTitleClip(
        t.addTrack(Track::Kind::Video, "Date"), 0,
        [] {
            title::Style s;
            s.text = "{date}";
            return s;
        }(),
        2000);
    renderjobs::FieldSources rec;
    rec.recorded.insert("/c/a.insv", QDateTime(QDate(2025, 8, 16), QTime(10, 0, 0)));
    const PrivacyBlur privacy;
    // No recording time: kept as a layer, nothing drawn.
    {
        const auto jobs = renderjobs::insetJobs(t, 1920, 1080, privacy);
        CHECK(jobs.size() == 2);
        for (const auto &j : jobs)
            CHECK(j.still && j.still->at(500).empty() == (j.startMs == 0));
    }
    t.removeTrackClip(none);
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1920, 1080, privacy, rec);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy, rec);
    CHECK(feed.size() == 1 && jobs.size() == 1);
    if (feed.size() != 1 || jobs.size() != 1)
        return;
    InsetFeed player;
    player.setClips(feed);
    const exportpipe::InsetClipJob &j = jobs[0];
    const TrackClip &c = *t.trackClipById(id);
    std::set<const void *> pictures;
    // 10:00:01, :01, :02; the cut at 3 s: b has no time -- "--:--:--".
    for (qint64 ms : {1000, 1999, 2000, 2999, 3000, 4999}) {
        exportpipe::Still jp;
        const inset::Rect er = titleRect(j, ms - c.startMs, 1920, 1080, &jp);
        CHECK(!jp.empty());
        if (jp.empty())
            continue;
        pictures.insert(jp.rgba.get());
        std::vector<EquirectViewportWindow::InsetDraw> drawn;
        for (int i = 0; i < 400; ++i) {
            drawn = player.frameFor(ms, false);
            if (drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba);
        if (drawn.size() != 1)
            continue;
        const inset::Rect pr = inset::place(drawn[0].look, {}, drawn[0].aspect, 1920, 1080);
        // Right-aligned: its right edge stays put as the digits change.
        CHECK(near(pr.x + pr.w, er.x + er.w, 1.0) && near(pr.y, er.y, 1.0) &&
              near(pr.w, er.w, 1.0));
    }
    CHECK(pictures.size() == 3);
}

// The GPS fields: whole values in the title's units, a stop as 0, the
// heading round to north, `--` with no data.
void testGpsFields()
{
    const QLocale gb(QLocale::English, QLocale::UnitedKingdom);
    const QLocale de(QLocale::German, QLocale::Germany);
    Telemetry::Values v;
    v.speedMps = 20.0;
    v.altitudeM = 120.0;
    v.headingDeg = 45.0;
    const title::Units metric;
    const title::Units imperial{title::SpeedUnit::Mph, title::AltitudeUnit::Feet};
    const auto fields = [&](const QString &text, const std::optional<Telemetry::Values> &gps,
                            title::Units u = {}, const QLocale &l = QLocale(QLocale::C)) {
        return title::withFields(text, QDateTime(), l, title::Hours::System, gps, u);
    };
    CHECK(fields("{speed}", v, metric, gb) == "72 km/h");
    CHECK(fields("{speed}", v, imperial, gb) == "45 mph"); // 44.7
    CHECK(fields("{altitude}", v, metric, gb) == "120 m");
    CHECK(fields("{altitude}", v, imperial, gb) == "394 ft"); // 393.7
    CHECK(fields("{heading}|{heading:compass}", v, metric, gb) == QString("45\u00b0|NE"));
    v.altitudeM = 1234.4;
    CHECK(fields("{altitude}", v, metric, de) == "1.234 m"); // as the locale writes numbers
    v.speedMps = 0.4;                                        // GPS jitter standing still
    v.headingDeg = 359.6;
    CHECK(fields("{speed} {heading} {heading:compass}", v) == QString("0 km/h 0\u00b0 N"));
    v.speedMps = 0.5;
    CHECK(fields("{speed}", v) == "2 km/h");
    v.headingDeg = 202.0;
    CHECK(fields("{heading:compass}", v) == "S");
    v.headingDeg = 203.0;
    CHECK(fields("{heading:compass}", v) == "SW");
    v.headingDeg.reset(); // never moved in this stretch
    CHECK(fields("{heading}|{heading:compass}|{speed}", v) == QString("--\u00b0|--|2 km/h"));
    CHECK(fields("{speed}|{altitude}|{heading:compass}", std::nullopt, imperial) ==
          "-- mph|-- ft|--");
    CHECK(fields("{{speed} {speedx}", v) == "{speed} {speedx}");
    CHECK(fields("At {speed}, {time}", v).startsWith("At 2 km/h, --:--"));
    CHECK(title::hasTelemetryFields("{heading:compass}") &&
          !title::hasTelemetryFields("{time} {{speed}"));
    CHECK(title::hasClockFields("{date} {speed}") && !title::hasClockFields("{speed}"));
    CHECK(title::hasFields("{altitude}"));
    CHECK(title::defaultUnits(QLocale(QLocale::English, QLocale::UnitedStates)) == imperial);
    CHECK(title::defaultUnits(de) == metric);
}

// A clip's GPS: telemetry 10 m/s at its start, a metre per second faster
// each second -- a speed every 3.6 km/h, so the shown value changes every
// ~280 ms.
std::shared_ptr<const Telemetry> rampTelemetry()
{
    orbiscore::GpsTrack track;
    for (int s = 0; s <= 20; ++s)
        track.fixes.push_back({s * 1000, 59.0, 18.0, 10.0 + s, 90.0, 100.0 + s});
    return std::make_shared<const Telemetry>(track);
}

// The GPS read along the timeline: trims, speed, cuts; a clip without GPS
// shows none. A title's text over it, and when it next changes.
void testGpsClock()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    const int b = t.appendClip("/c/b.insv", 20000, 30.0);
    t.setClipTrimIn(a, 2000);
    t.setClipTrimOut(a, 10000); // 0..8 s
    t.setClipSpeed(b, 2.0);     // 8..18 s
    renderjobs::FieldSources sources;
    sources.gps.insert("/c/a.insv", rampTelemetry());
    const title::Clock clock = renderjobs::titleClock(t, sources);
    CHECK(clock.gpsAt(0) && near(clock.gpsAt(0)->speedMps, 12.0, 1e-9)); // source 2 s
    CHECK(clock.gpsAt(7500) && near(clock.gpsAt(7500)->altitudeM, 109.5, 1e-9));
    CHECK(!clock.gpsAt(8000) && !clock.gpsAt(30000)); // b: no GPS
    CHECK(!clock.at(0).isValid());                    // and no recording time

    title::Style style;
    style.text = "{speed}";
    TitleSource src(style, {}, 9000, 40, 1920, 1080, clock, 0);
    CHECK(src.textAt(0) == title::withFields("{speed}", QDateTime(), QLocale(),
                                             title::Hours::System, Telemetry::Values{0, 0, 12.0}));
    CHECK(src.textAt(8500).startsWith("--"));
    // Against every ms, as far ahead as it looks.
    for (qint64 ms = 0; ms < 9000; ms += 41) {
        const QString now = src.textAt(ms);
        qint64 expect = -1;
        for (qint64 u = ms + 1; u <= std::min<qint64>(9000, ms + TitleSource::kGpsLookaheadMs); ++u)
            if (src.textAt(u) != now) {
                expect = u;
                break;
            }
        CHECK(src.nextChange(ms) == expect);
    }
}

// A clip's motion: leaning 1 degree further right each second, from upright
// at its start, the G-forces likewise in hundredths of a g.
orbiscore::MotionTrack rampMotion(int seconds)
{
    orbiscore::MotionTrack m;
    for (int i = 0; i <= seconds * 100; ++i) {
        m.leanDeg.push_back(float(i) / 100.0f);
        m.lateralG.push_back(float(i) / 10000.0f);
        m.forwardG.push_back(-float(i) / 10000.0f);
    }
    return m;
}

// The lean and G-forces read along the timeline like the GPS: trims, speed,
// cuts; a clip without them has none.
void testMotionClock()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    const int b = t.appendClip("/c/b.insv", 20000, 30.0);
    t.appendClip("/c/c.insv", 20000, 30.0);
    t.setClipTrimIn(a, 2000);
    t.setClipTrimOut(a, 10000); // 0..8 s
    t.setClipSpeed(b, 2.0);     // 8..18 s
    renderjobs::FieldSources sources;
    sources.motion.insert("/c/a.insv", std::make_shared<const MotionTelemetry>(rampMotion(20)));
    sources.motion.insert("/c/b.insv", std::make_shared<const MotionTelemetry>(rampMotion(20)));
    const title::Clock clock = renderjobs::titleClock(t, sources);
    const auto at = [&](qint64 ms) { return clock.motionAt(ms); };
    CHECK(at(0) && near(at(0)->leanDeg, 2.0, 1e-4)); // source 2 s
    CHECK(at(7500) && near(at(7500)->lateralG, 0.095, 1e-6) &&
          near(at(7500)->forwardG, -0.095, 1e-6));
    CHECK(at(8000) && near(at(8000)->leanDeg, 0.0, 1e-4));    // b from its start ...
    CHECK(at(13000) && near(at(13000)->leanDeg, 10.0, 1e-4)); // ... at twice the speed
    CHECK(!at(18000) && !at(30000));                          // c: none
    CHECK(!clock.gpsAt(0));                                   // and no GPS
}

std::shared_ptr<const Telemetry> movingTelemetry();

// The lean dial, the G circle and the route in playback and the export
// alike: the same pictures, placed the same, in their kind's shape; empty
// over a clip without motion (or GPS), the route held there.
void testMotionGaugesFeedVsExport()
{
    for (const gauge::Kind kind : {gauge::Kind::Lean, gauge::Kind::GForce, gauge::Kind::Route}) {
        Timeline t;
        const int a = t.appendClip("/c/a.insv", 20000, 30.0);
        t.appendClip("/c/b.insv", 20000, 30.0);
        t.setClipTrimOut(a, 3000);
        const int v = t.addTrack(Track::Kind::Video, "Gauge");
        gauge::Style style;
        style.kind = kind;
        const gauge::Range r = gauge::defaultRange(kind, style.reads, style.units);
        style.min = r.min;
        style.max = r.max;
        const int id = t.addGaugeClip(v, 1000, style, 4000);
        renderjobs::FieldSources sources;
        sources.gps.insert("/c/a.insv", movingTelemetry());
        orbiscore::MotionTrack motion = rampMotion(20);
        for (float &g : motion.lateralG)
            g *= 20.0f; // up to 0.6 g over a's 3 s
        motion.travelFit = 0.9;
        sources.motion.insert("/c/a.insv", std::make_shared<const MotionTelemetry>(motion));
        const PrivacyBlur privacy;
        const std::vector<InsetFeed::Clip> feed =
            renderjobs::insetFeed(t, 1920, 1080, privacy, sources);
        const std::vector<exportpipe::InsetClipJob> jobs =
            renderjobs::insetJobs(t, 1920, 1080, privacy, sources);
        CHECK(feed.size() == 1 && jobs.size() == 1);
        if (feed.size() != 1 || jobs.size() != 1)
            continue;
        const double aspect = gauge::aspect(kind);
        CHECK(near(feed[0].aspect, aspect, 1e-12) && near(jobs[0].aspect, aspect, 1e-12));
        InsetFeed player;
        player.setClips(feed);
        const TrackClip &c = *t.trackClipById(id);
        DistinctPictures pictures;
        for (qint64 ms : {1000, 1500, 2999, 3000, 4999}) {
            exportpipe::Still jp;
            const inset::Rect er = titleRect(jobs[0], ms - c.startMs, 1920, 1080, &jp);
            CHECK(!jp.empty());
            if (jp.empty())
                continue;
            CHECK(near(double(jp.width) / jp.height, aspect, 0.01));
            pictures.insert(*jp.rgba);
            std::vector<EquirectViewportWindow::InsetDraw> drawn;
            for (int i = 0; i < 400; ++i) {
                drawn = player.frameFor(ms, false);
                if (drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            CHECK(drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba);
            if (drawn.size() != 1)
                continue;
            const inset::Rect pr = inset::place(drawn[0].look, {}, drawn[0].aspect, 1920, 1080);
            CHECK(near(pr.x, er.x, 1.0) && near(pr.y, er.y, 1.0) && near(pr.w, er.w, 1.0));
            CHECK(near(er.h, gauge::defaultLook().width * 1080.0, 1.5));
        }
        CHECK(pictures.size() == 4); // 3000 and 4999 alike: b has no data
    }
}

// Each file's GPS and motion read once in the background; nothing until
// it's in, then ready(); await() waits for it; a forgotten file is read
// again, and the read it replaced isn't announced.
void testTelemetryCache()
{
    std::atomic<int> reads{0};
    std::mutex gate; // held: a read waits for it
    const auto read = [&](const std::string &path, const camera::ReadProgress &,
                          const camera::ImuRead &) {
        ++reads;
        std::lock_guard<std::mutex> wait(gate);
        camera::ClipTelemetry t;
        if (path == "/c/ride.insv") {
            t.gps = orbiscore::GpsTrack{
                {{0, 59.0, 18.0, 10.0, 90.0, 5.0}, {1000, 59.0, 18.0, 11.0, 90.0, 5.0}}};
            t.motion = rampMotion(2);
        }
        return t;
    };
    TelemetryCache cache(read);
    QStringList announced;
    QObject::connect(&cache, &TelemetryCache::ready, [&](const QString &p) { announced << p; });
    // ready() is queued from the read's thread.
    const auto announcements = [&] {
        for (int i = 0; i < 200 && announced.isEmpty(); ++i) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        QCoreApplication::processEvents();
        return std::exchange(announced, {});
    };

    gate.lock();
    const TelemetryCache::Readings first = cache.readings("/c/ride.insv");
    CHECK(!first.gps && !first.motion && cache.pending("/c/ride.insv"));
    gate.unlock();
    const TelemetryCache::Readings waited = cache.await("/c/ride.insv");
    CHECK(waited.gps && waited.motion && !cache.pending("/c/ride.insv"));
    CHECK(waited.motion && waited.motion->at(1000) &&
          near(waited.motion->at(1000)->leanDeg, 1.0, 1e-4));
    CHECK(announcements() == QStringList{"/c/ride.insv"});
    CHECK(cache.readings("/c/ride.insv").gps == waited.gps); // the same, not read again
    CHECK(reads == 1);

    // A file without either: none, and not read again either.
    const TelemetryCache::Readings none = cache.await("/c/plain.mp4");
    CHECK(!none.gps && !none.motion);
    cache.readings("/c/plain.mp4");
    CHECK(reads == 2);
    CHECK(announcements() == QStringList{"/c/plain.mp4"});

    // Forgotten while it's read: read again, only the new read announced.
    cache.forget({"/c/ride.insv"});
    gate.lock();
    CHECK(!cache.readings("/c/ride.insv").gps);
    for (int i = 0; i < 200 && reads < 3; ++i) // under way, not waiting its turn
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    cache.forget({"/c/ride.insv"});
    CHECK(!cache.pending("/c/ride.insv"));
    gate.unlock();
    const TelemetryCache::Readings again = cache.await("/c/ride.insv");
    CHECK(again.gps && again.gps != waited.gps && reads == 4);
    CHECK(announcements() == QStringList{"/c/ride.insv"});

    // Waited for on another thread (an export's): the wait follows the
    // read, stops when asked, and waits again after; the IMU track left out.
    cache.forget({"/c/ride.insv"});
    const TelemetryCache::ReadingsWait readingsWait = cache.readingsWait("/c/ride.insv");
    CHECK(reads == 4); // nothing read until it's called
    gate.lock();
    int asked = 0;
    CHECK(!readingsWait([&](double f) { return f >= 0.0 && f <= 1.0 && ++asked < 3; }));
    CHECK(asked == 3);
    gate.unlock();
    const std::optional<TelemetryCache::Readings> late = readingsWait({});
    CHECK(late && late->gps && late->motion && !late->imu && reads == 5);
    announcements();
}

// The IMU track comes from the same read as the GPS and motion: one read per
// file for the stabilizers and the gauges alike, the track handed over as
// soon as it's read, before the motion is worked out from it. The clip on
// screen is read before the files waiting; a thread waiting for a track can
// stop waiting at once; a track is kept only once a stabilizer asked for it,
// and then those of the last kTracks files used, an older one's read again
// when asked for (its motion kept meanwhile); a file forgotten before its
// turn is read once, as it is now, for whoever waited; and a read running
// when the cache goes is stopped.
void testTelemetryCacheTracks()
{
    std::atomic<int> reads{0};
    std::mutex gate;   // held: a read waits for it before its track is in
    std::mutex fusing; // held: ... and before its motion is
    std::mutex orderMx;
    QStringList order;
    const auto read = [&](const std::string &path, const camera::ReadProgress &progress,
                          const camera::ImuRead &imuRead) {
        ++reads;
        {
            std::lock_guard<std::mutex> lk(orderMx);
            order << QString::fromStdString(path);
        }
        if (progress)
            progress(0.5);
        camera::ClipTelemetry t;
        {
            std::lock_guard<std::mutex> wait(gate);
            orbiscore::ImuTrack imu;
            imu.samples.resize(10);
            imu.axisMap = path; // tells the tracks apart
            t.imu = std::make_shared<const orbiscore::ImuTrack>(std::move(imu));
        }
        imuRead(t.imu);
        std::lock_guard<std::mutex> wait(fusing);
        t.motion = rampMotion(2);
        return t;
    };
    const auto pump = [] {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    {
        TelemetryCache cache(read);
        QStringList tracksIn, filesIn;
        QObject::connect(&cache, &TelemetryCache::trackReady,
                         [&](const QString &p) { tracksIn << p; });
        QObject::connect(&cache, &TelemetryCache::ready, [&](const QString &p) { filesIn << p; });

        // One read: the track as soon as it's in, the motion after.
        gate.lock();
        fusing.lock();
        CHECK(!cache.track("/c/a.360") && cache.trackPending("/c/a.360"));
        CHECK(!cache.readings("/c/a.360").motion);
        gate.unlock();
        for (int i = 0; i < 200 && cache.trackPending("/c/a.360"); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        const auto early = cache.track("/c/a.360");
        CHECK(early && early->axisMap == "/c/a.360");
        CHECK(cache.pending("/c/a.360") && !cache.readings("/c/a.360").motion);
        CHECK(cache.progressOf("/c/a.360") == 1.0);
        pump();
        CHECK(tracksIn == QStringList{"/c/a.360"} && filesIn.isEmpty());
        // Two more waiting; c on screen goes first.
        gate.lock();
        cache.readings("/c/b.360");
        cache.track("/c/c.360");
        cache.readFirst("/c/c.360");
        fusing.unlock();
        gate.unlock();
        const TelemetryCache::Readings a = cache.await("/c/a.360");
        cache.await("/c/c.360"); // (waiting for b would put it first)
        cache.await("/c/b.360");
        CHECK(a.imu == early && a.motion);
        CHECK(cache.track("/c/a.360") == a.imu);
        CHECK(order == (QStringList{"/c/a.360", "/c/c.360", "/c/b.360"}));
        CHECK(reads == 3);
        pump();
        CHECK(filesIn.size() == 3 && tracksIn.size() == 3);

        // b's track was never asked for: not kept, its GPS and motion are.
        CHECK(!cache.readings("/c/b.360").imu && cache.readings("/c/b.360").motion);
        CHECK(!cache.track("/c/b.360")); // read again, now asked for
        cache.await("/c/b.360");
        CHECK(cache.track("/c/b.360") && reads == 4);

        // A wait on another thread: it follows the read, and stops at once
        // when asked; the read goes on. Waited for again, it comes back
        // with the track while the motion is still worked out.
        gate.lock();
        fusing.lock();
        const TelemetryCache::TrackWait wait = cache.trackWait("/c/d.360");
        std::atomic<int> calls{0};
        std::shared_ptr<const orbiscore::ImuTrack> waited =
            std::make_shared<const orbiscore::ImuTrack>();
        std::thread waiter([&] { waited = wait([&](double) { return ++calls < 3; }); });
        waiter.join(); // it would hang here if the stop weren't heard
        CHECK(!waited && calls == 3 && cache.pending("/c/d.360"));
        gate.unlock();
        std::thread again([&] { waited = wait({}); });
        again.join(); // it would hang here if it waited for the motion
        CHECK(waited && waited->axisMap == "/c/d.360" && reads == 5);
        CHECK(cache.pending("/c/d.360"));
        fusing.unlock();
        cache.await("/c/d.360");

        // Five files' tracks asked for: the least recently used one's is
        // dropped -- c's (a's and b's were asked for since).
        cache.track("/c/a.360");
        cache.track("/c/b.360");
        cache.track("/c/d.360");
        cache.track("/c/e.360");
        cache.await("/c/e.360");
        pump();
        CHECK(cache.track("/c/e.360") && cache.track("/c/a.360") && reads == 6);
        CHECK(!cache.track("/c/c.360"));          // dropped: read again
        CHECK(cache.readings("/c/c.360").motion); // its motion kept meanwhile
        cache.await("/c/c.360");
        CHECK(cache.track("/c/c.360") && reads == 7);
        CHECK(cache.track("/c/a.360") && cache.track("/c/e.360") && reads == 7);

        // Forgotten (replaced in place) before its turn: its read stays,
        // reads the file as it is then, once, and whoever waited for it (an
        // export about to stabilize the clip) gets that track, not nothing.
        gate.lock();
        cache.readings("/c/f.360");                                          // being read
        const TelemetryCache::TrackWait gWait = cache.trackWait("/c/g.360"); // waits its turn
        for (int i = 0; i < 200 && reads < 8; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::shared_ptr<const orbiscore::ImuTrack> gTrack;
        std::atomic<bool> gWaiting{false};
        std::thread gWaiter([&] {
            gTrack = gWait([&](double) {
                gWaiting = true;
                return true;
            });
        });
        for (int i = 0; i < 200 && !gWaiting; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(reads == 8 && !order.contains("/c/g.360"));
        cache.forget({"/c/g.360"});
        CHECK(cache.pending("/c/g.360"));
        gate.unlock();
        gWaiter.join();
        CHECK(gTrack && gTrack->axisMap == "/c/g.360");
        cache.await("/c/f.360");
        cache.await("/c/g.360");
        pump();
        CHECK(reads == 9 && order.count("/c/g.360") == 1);
        CHECK(cache.track("/c/g.360") == gTrack); // kept, not read again
        CHECK(reads == 9);
    }

    // The cache going stops a running read: the reader is asked to.
    std::atomic<bool> stopped{false};
    const auto slow = [&](const std::string &, const camera::ReadProgress &progress,
                          const camera::ImuRead &) {
        for (int i = 0; i < 1000; ++i) {
            if (!progress(i / 1000.0)) {
                stopped = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return camera::ClipTelemetry{};
    };
    const auto t0 = std::chrono::steady_clock::now();
    {
        TelemetryCache cache(slow);
        cache.readings("/c/long.360");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(stopped);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
}

// On real GoPro MAX clips (the sample footage, where it's there): the track
// the cache reads, waited for on another thread as the export does, is the
// file's own (ReadClipImu), and a stabilizer built from it turns every frame
// exactly as one built from that. A wait asked to stop ends within its 50 ms
// poll while the file is still being read, and the cache going stops the
// reader itself.
// The stabilizers are built off the GUI thread and handed over by built();
// until then a clip has none -- playback and the paused frame keep the
// matrix they have -- and what's built is the export's stabilizer.
void testStabilizerCache()
{
    // A camera swaying for 20 s, 1 kHz.
    auto sway = std::make_shared<orbiscore::ImuTrack>();
    for (int i = 0; i < 20000; ++i) {
        orbiscore::ImuSample s;
        s.timestamp = static_cast<uint64_t>(i) * 1000;
        s.accel[1] = 1.0;
        s.gyro[0] = 0.3 * std::sin(i * 0.004);
        s.gyro[2] = 0.2 * std::cos(i * 0.007);
        sway->samples.push_back(s);
    }
    bool reading = true;
    int asked = 0;
    StabilizerCache cache;
    cache.setTracks([&](const QString &path, bool &pending) {
        ++asked;
        pending = reading;
        return reading || path != "/c/a.insv" ? nullptr
                                              : std::shared_ptr<const orbiscore::ImuTrack>(sway);
    });
    Timeline tl;
    const int a = tl.appendClip("/c/a.insv", 20000, 30.0);
    const int b = tl.appendClip("/c/plain.insv", 20000, 30.0);
    const orbiscore::StabConfig lean =
        orbiscore::StabConfig::preset(orbiscore::StabMode::LeanFollow);
    tl.setClipStabilization(a, lean);
    tl.setClipStabilization(b, lean);
    const ClipItem &ca = *tl.clipById(a);
    const ClipItem &cb = *tl.clipById(b);
    int built = 0;
    bool announcedA = false;
    QObject::connect(&cache, &StabilizerCache::built, [&] {
        ++built;
        announcedA = announcedA || cache.announces(ca, std::nan(""));
    });
    const auto landings = [&](int n) {
        for (int i = 0; i < 400 && built < n; ++i) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        QCoreApplication::processEvents();
        return built;
    };
    const PlaybackController::StabProvider provider = cache.provider();
    float m[9] = {7, 7, 7, 7, 7, 7, 7, 7, 7};
    float r[3][3] = {{7, 7, 7}, {7, 7, 7}, {7, 7, 7}};

    // Its track still read: still to come, nothing built.
    CHECK(cache.ensure(ca, std::nan("")) && asked == 1);
    cache.publish(tl);
    CHECK(!provider(a, 1000000, m) && m[0] == 7.0f);
    CHECK(!cache.correctionFor(ca, std::nan(""), 1000000, r) && r[0][0] == 7.0f);

    // The track in: built on the pool, nothing until built() on this thread.
    reading = false;
    CHECK(cache.ensure(ca, std::nan("")) && cache.ensure(cb, std::nan("")));
    CHECK(cache.ensure(ca, std::nan("")) && asked == 3); // under way: not started again
    cache.publish(tl);
    CHECK(!provider(a, 1000000, m) && !cache.correctionFor(ca, std::nan(""), 1000000, r));
    CHECK(landings(2) == 2 && announcedA);
    CHECK(!cache.ensure(ca, std::nan("")) && !cache.ensure(cb, std::nan("")) && asked == 3);
    const std::map<int, stitch::CaptureTiming> timings = cache.publish(tl);
    CHECK(timings.count(a) == 1 && timings.count(b) == 0); // b's file has no track

    // The export's stabilizer, matrix for matrix.
    const auto direct = ReframeExportController::buildStabilizer(*sway, lean, 0.0);
    CHECK(direct);
    int same = 0, looked = 0;
    for (qint64 us = 0; direct && us < 20000000; us += 100000, ++looked) {
        float d[3][3], c[3][3];
        direct->correctionMatrix(us * 1e-6, d);
        const bool got = provider(a, us, m) && cache.correctionFor(ca, std::nan(""), us, c);
        same += got && std::memcmp(d, m, sizeof d) == 0 && std::memcmp(d, c, sizeof d) == 0;
    }
    CHECK(looked == 200 && same == looked);
    // No track: identity.
    CHECK(provider(b, 1000000, m) && m[0] == 1.0f && m[1] == 0.0f && m[4] == 1.0f);

    // Forgotten while it's built: what comes back of the old file isn't kept.
    tl.setClipStabilization(a, orbiscore::StabConfig::preset(orbiscore::StabMode::HorizonLock));
    CHECK(cache.ensure(*tl.clipById(a), std::nan("")));
    cache.forget({"/c/a.insv"});
    CHECK(cache.ensure(*tl.clipById(a), std::nan(""))); // started afresh
    CHECK(landings(3) == 3);
    std::this_thread::sleep_for(std::chrono::milliseconds(100)); // the forgotten one, if late
    QCoreApplication::processEvents();
    CHECK(built == 3 && !cache.ensure(*tl.clipById(a), std::nan("")));

    // A long take's build stopped: the cache going doesn't wait for it to
    // finish. 15 min at 1 kHz.
    auto take = std::make_shared<orbiscore::ImuTrack>();
    for (int i = 0; i < 900000; ++i) {
        orbiscore::ImuSample s;
        s.timestamp = static_cast<uint64_t>(i) * 1000;
        s.accel[1] = 1.0;
        s.gyro[0] = 0.3 * std::sin(i * 0.004);
        s.gyro[2] = 0.2 * std::cos(i * 0.007);
        take->samples.push_back(s);
    }
    const orbiscore::StabConfig level =
        orbiscore::StabConfig::preset(orbiscore::StabMode::HorizonLock);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(ReframeExportController::buildStabilizer(*take, level, 0.0));
    const auto t1 = std::chrono::steady_clock::now();
    long long goneMs = 0;
    {
        auto going = std::make_unique<StabilizerCache>();
        going->setTracks([&](const QString &, bool &pending) {
            pending = false;
            return std::shared_ptr<const orbiscore::ImuTrack>(take);
        });
        Timeline lt;
        const int id = lt.appendClip("/c/take.insv", 900000, 30.0);
        lt.setClipStabilization(id, level);
        CHECK(going->ensure(*lt.clipById(id), std::nan("")));
        std::this_thread::sleep_for(std::chrono::milliseconds(20)); // under way
        const auto t2 = std::chrono::steady_clock::now();
        going.reset();
        goneMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - t2)
                     .count();
    }
    const long long buildMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    std::printf("stabilizer cache: a 15 min build takes %lld ms; the cache went in %lld ms\n",
                buildMs, goneMs);
    CHECK(goneMs * 4 < buildMs);
}

void testTracksOnRealClips(const std::filesystem::path &root)
{
    const std::filesystem::path dir = root / "gopro-max";
    std::vector<std::string> clips;
    for (const auto &p : {dir / "GS012267.360", dir / "2266" / "GS012266.360"})
        if (std::filesystem::exists(p))
            clips.push_back(p.string());
    if (clips.empty()) {
        std::printf("tracks on real clips: no GoPro MAX samples, skipped\n");
        return;
    }
    orbiscore::StabConfig config;
    config.mode = orbiscore::StabMode::HorizonLock;
    for (const std::string &path : clips) {
        const auto direct = camera::ReadClipImu(path);
        CHECK(direct && !direct->samples.empty());
        if (!direct)
            continue;
        std::shared_ptr<const orbiscore::ImuTrack> cached;
        int calls = 0;
        long long trackMs = 0, allMs = 0;
        {
            TelemetryCache cache;
            const QString file = QString::fromStdString(path);
            const TelemetryCache::TrackWait wait = cache.trackWait(file);
            const auto t0 = std::chrono::steady_clock::now();
            std::thread([&] { cached = wait([&](double) { return ++calls > 0; }); }).join();
            const auto t1 = std::chrono::steady_clock::now();
            // The track comes back before the motion is worked out from it.
            const bool motionLater = cache.pending(file);
            const TelemetryCache::Readings all = cache.await(file);
            const auto t2 = std::chrono::steady_clock::now();
            trackMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
            allMs = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t0).count();
            CHECK(motionLater && all.motion && all.imu == cached);
        }
        std::printf("tracks on real clips: %s: the track in %lld ms, the motion %lld ms after\n",
                    std::filesystem::path(path).filename().c_str(), trackMs, allMs - trackMs);
        CHECK(cached && cached->samples.size() == direct->samples.size());
        if (!cached || cached->samples.size() != direct->samples.size())
            continue;
        CHECK(std::memcmp(cached->samples.data(), direct->samples.data(),
                          direct->samples.size() * sizeof(orbiscore::ImuSample)) == 0);
        CHECK(cached->offsetSec == direct->offsetSec && cached->axisMap == direct->axisMap);
        const auto a = ReframeExportController::buildStabilizer(*cached, config, 0.0);
        const auto b = ReframeExportController::buildStabilizer(*direct, config, 0.0);
        CHECK(a && b);
        int same = 0, looked = 0;
        const double end =
            direct->samples.size() > 1
                ? (direct->samples.back().timestamp - direct->samples.front().timestamp) * 1e-6
                : 0.0;
        for (double t = 0.0; a && b && t < end; t += end / 200.0, ++looked) {
            float ma[3][3], mb[3][3];
            a->correctionMatrix(t, ma);
            b->correctionMatrix(t, mb);
            same += std::memcmp(ma, mb, sizeof ma) == 0;
        }
        std::printf("tracks on real clips: %s: %zu samples, the same; %d of %d matrices "
                    "identical; %d progress calls\n",
                    std::filesystem::path(path).filename().c_str(), direct->samples.size(), same,
                    looked, calls);
        CHECK(looked > 0 && same == looked);
    }

    // The longest one: a wait stopped part-way, then the cache gone mid-read.
    // The stop is asked at the wait's first poll: an optimized build reads
    // the track from a warm page cache in a few hundred milliseconds, so a
    // later stop would find it read already.
    const QString longest = QString::fromStdString(clips.back());
    TelemetryCache::TrackWait wait;
    std::optional<std::chrono::steady_clock::time_point> asked;
    std::chrono::steady_clock::time_point back;
    bool stopGotTrack = false;
    auto cache = std::make_unique<TelemetryCache>();
    wait = cache->trackWait(longest);
    std::thread([&] {
        stopGotTrack = wait([&](double) {
                           asked = std::chrono::steady_clock::now();
                           return false;
                       }) != nullptr;
        back = std::chrono::steady_clock::now();
    }).join();
    // Still reading the track: the cache going stops it. (Past it, it stops
    // working out the motion.)
    const bool stillReading = cache->trackPending(longest);
    const auto t1 = std::chrono::steady_clock::now();
    cache.reset();
    const auto gone = std::chrono::steady_clock::now() - t1;
    const auto ms = [](auto d) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
    };
    if (asked)
        std::printf("tracks on real clips: a stopped wait came back in %lld ms",
                    static_cast<long long>(ms(back - *asked)));
    else
        std::printf("tracks on real clips: the track was read before the wait's first poll, "
                    "no stop measured");
    std::printf("; the cache went %s in %lld ms\n", stillReading ? "mid-read" : "after its read",
                static_cast<long long>(ms(gone)));
    CHECK(!asked || (back - *asked < std::chrono::milliseconds(100) && !stopGotTrack));
    CHECK(!stillReading || gone < std::chrono::milliseconds(1000));
}

// Playback and the export show the same speed at the same moment, across
// value changes and into a clip without GPS.
void testGpsFeedVsExport()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    t.appendClip("/c/b.insv", 20000, 30.0);
    t.setClipTrimOut(a, 3000);
    const int v = t.addTrack(Track::Kind::Video, "Speed");
    title::Style style;
    style.text = "{speed}";
    style.align = title::Align::Left;
    inset::Look look = title::defaultLook();
    look.centerX = 0.05f;
    const int id = t.addTitleClip(v, 1000, style, 4000, look);
    renderjobs::FieldSources sources;
    sources.gps.insert("/c/a.insv", rampTelemetry());
    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed =
        renderjobs::insetFeed(t, 1920, 1080, privacy, sources);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy, sources);
    CHECK(feed.size() == 1 && jobs.size() == 1);
    if (feed.size() != 1 || jobs.size() != 1)
        return;
    InsetFeed player;
    player.setClips(feed);
    const exportpipe::InsetClipJob &j = jobs[0];
    const TrackClip &c = *t.trackClipById(id);
    DistinctPictures pictures;
    // 40, 41 and 43 km/h; the cut at 3 s: b has no GPS -- "-- km/h".
    for (qint64 ms : {1000, 1300, 1999, 3000, 4999}) {
        exportpipe::Still jp;
        const inset::Rect er = titleRect(j, ms - c.startMs, 1920, 1080, &jp);
        CHECK(!jp.empty());
        if (jp.empty())
            continue;
        pictures.insert(*jp.rgba);
        std::vector<EquirectViewportWindow::InsetDraw> drawn;
        for (int i = 0; i < 400; ++i) {
            drawn = player.frameFor(ms, false);
            if (drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba);
        if (drawn.size() != 1)
            continue;
        const inset::Rect pr = inset::place(drawn[0].look, {}, drawn[0].aspect, 1920, 1080);
        // Left-aligned: its left edge stays put as the digits change.
        CHECK(near(pr.x, er.x, 1.0) && near(pr.y, er.y, 1.0) && near(pr.w, er.w, 1.0));
    }
    CHECK(pictures.size() == 4); // 3000 and 4999 both "-- km/h"
}

// A gauge's reading: its number as a title's field writes it, its
// position clamped to the scale and rounded only as finely as it shows; a
// tape the heading; none without GPS. Its pictures: its kind's shape, one
// per reading, kept.
void testGaugeReadings()
{
    Telemetry::Values v;
    v.speedMps = 20.0; // 72 km/h, 44.7 mph
    v.altitudeM = 1234.4;
    v.headingDeg = 359.6;
    gauge::Style dial;
    const gaugerender::Reading r = gaugerender::readingOf(dial, v, 200);
    CHECK(r.hasValue && r.number == 72 && near(r.position, 72.0, 0.5));
    dial.units.speed = title::SpeedUnit::Mph;
    CHECK(gaugerender::readingOf(dial, v, 200).number == 45);
    dial.max = 40.0; // past the end: the needle there, the number as it is
    const gaugerender::Reading over = gaugerender::readingOf(dial, v, 200);
    CHECK(over.number == 45 && near(over.position, 40.0, 0.06)); // to the half pixel
    v.speedMps = 0.4;                                            // standing still
    CHECK(gaugerender::readingOf(dial, v, 200).number == 0);
    gauge::Style bar;
    bar.kind = gauge::Kind::Bar;
    bar.reads = gauge::Reads::Altitude;
    bar.max = 2000.0;
    CHECK(gaugerender::readingOf(bar, v, 100).number == 1234);
    // Finer on a bigger picture.
    v.altitudeM = 1234.37;
    const double small = gaugerender::readingOf(bar, v, 50).position;
    const double big = gaugerender::readingOf(bar, v, 1000).position;
    CHECK(std::abs(big - 1234.37) < std::abs(small - 1234.37) + 1e-9 &&
          std::abs(small - 1234.37) <= 2000.0 / (2.84 * 50) + 1e-9);
    gauge::Style tape;
    tape.kind = gauge::Kind::Tape;
    const gaugerender::Reading heading = gaugerender::readingOf(tape, v, 100);
    CHECK(heading.hasValue && heading.number == 0 && near(heading.position, 359.6, 0.2));
    v.headingDeg.reset();
    CHECK(!gaugerender::readingOf(tape, v, 100).hasValue);
    CHECK(!gaugerender::readingOf(bar, std::nullopt, 100).hasValue);

    for (const gauge::Style &s : {gauge::Style{}, bar, tape}) {
        const gaugerender::Picture p = gaugerender::render(s, 120, r);
        CHECK(!p.empty() && p.height == 120 &&
              p.width == int(std::lround(gauge::aspect(s.kind) * 120)));
        CHECK(gaugerender::cached(s, 120, r).rgba == p.rgba); // kept
        // Something drawn, and the value shows.
        CHECK(*gaugerender::render(s, 120, gaugerender::Reading{}).rgba != *p.rgba);
    }
}

// The lean and G fields: whole degrees and the side, hundredths of a g as
// the locale writes them; "--" without motion, and the G-force also where
// the direction of travel isn't known.
void testMotionFields()
{
    const QLocale c(QLocale::C);
    const QLocale de(QLocale::German, QLocale::Germany);
    const auto fields = [&](const QString &text, const std::optional<MotionTelemetry::Values> &m,
                            const QLocale &l) {
        return title::withFields(text, QDateTime(), l, title::Hours::System, std::nullopt, {}, m);
    };
    MotionTelemetry::Values m;
    m.leanDeg = 23.6;
    m.lateralG = 0.3;
    m.forwardG = -0.4;
    CHECK(fields("{lean}|{g}", m, c) == QString("24\u00b0 R|0.50 g"));
    CHECK(fields("{g}", m, de) == "0,50 g");
    m.leanDeg = -12.2;
    CHECK(fields("{lean}", m, c) == QString("12\u00b0 L"));
    m.leanDeg = -0.4;
    CHECK(fields("{lean}", m, c) == QString("0\u00b0"));
    m.travelKnown = false; // the lean still shows, the G-force doesn't
    CHECK(fields("{lean}|{g}", m, c) == QString("0\u00b0|-- g"));
    CHECK(fields("{lean}|{g}|{{g}", std::nullopt, c) == QString("--\u00b0|-- g|{g}"));
    CHECK(title::hasTelemetryFields("{lean}") && title::hasMotionFields("{g}") &&
          !title::hasMotionFields("{speed} {{lean}"));
    CHECK(title::hasGpsFields("{speed}") && !title::hasGpsFields("{lean} {g}"));
    CHECK(title::hasGForceField("{lean} {g}") && !title::hasGForceField("{lean}"));
}

// The lean dial and the G circle: their numbers as the fields write them,
// their needle and dot clamped to the scale (the dot as a vector), none
// without motion or, for the G circle, without a direction of travel. Their
// pictures, and a route's: their kind's shape, the value showing.
void testMotionGaugeReadings()
{
    gauge::Style lean;
    lean.kind = gauge::Kind::Lean;
    lean.max = 45.0;
    lean = lean.clamped();
    CHECK(lean.min == -45.0);
    gauge::Style g;
    g.kind = gauge::Kind::GForce;
    g.max = 0.5;
    g = g.clamped();
    CHECK(g.min == -0.5 && g.max == 0.5);
    gauge::Style tiny = g;
    tiny.max = 0.0;
    CHECK(tiny.clamped().max == gauge::Style::kMinG);

    MotionTelemetry::Values m;
    m.leanDeg = -51.3;
    m.lateralG = 0.6;
    m.forwardG = 0.8;
    gaugerender::Moment at{std::nullopt, m, 0};
    const gaugerender::Reading l = gaugerender::readingOf(lean, at, 200);
    CHECK(l.hasValue && l.number == -51 && near(l.position, -45.0, 0.1));
    const gaugerender::Reading f = gaugerender::readingOf(g, at, 200);
    CHECK(f.hasValue && f.number == 100);
    CHECK(near(f.position, 0.3, 0.005) && near(f.position2, 0.4, 0.005)); // on the edge
    m.travelKnown = false;
    at.motion = m;
    CHECK(!gaugerender::readingOf(g, at, 200).hasValue);
    CHECK(gaugerender::readingOf(lean, at, 200).hasValue);
    CHECK(!gaugerender::readingOf(lean, gaugerender::Moment{}, 200).hasValue);

    gauge::Style route;
    route.kind = gauge::Kind::Route;
    route.routeView = gauge::RouteView::Trip;
    gaugerender::Route r; // 800 m east and 800 m north, in a second
    r.stretches.push_back({{0, 0.0, 0.0, 0.0}, {1000, 800.0, 800.0, std::hypot(800.0, 800.0)}});
    r.key = 77;
    r.fitExtent();
    Telemetry::Values here;
    const gaugerender::Reading half =
        gaugerender::readingOf(route, gaugerender::Moment{here, std::nullopt, 500}, 200, &r);
    CHECK(half.hasValue && near(half.position, std::hypot(800.0, 800.0) / 2.0, 3.0));
    CHECK(!gaugerender::readingOf(route, gaugerender::Moment{}, 200, &r).hasValue); // no dot
    CHECK(!gaugerender::readingOf(route, gaugerender::Moment{here, std::nullopt, 500}, 200)
               .hasValue); // no route

    for (const auto &[s, reading] : {std::pair{lean, l}, std::pair{g, f}, std::pair{route, half}}) {
        const gaugerender::Picture p = gaugerender::render(s, 120, reading, &r);
        CHECK(!p.empty() && p.height == 120 &&
              p.width == int(std::lround(gauge::aspect(s.kind) * 120)));
        CHECK(gaugerender::cached(s, 120, reading, &r).rgba == p.rgba);
        CHECK(*gaugerender::render(s, 120, gaugerender::Reading{}, &r).rgba != *p.rgba);
    }
    // Another route is another picture.
    gaugerender::Route other = r;
    other.stretches.front().back().y = 400.0;
    other.key = 78;
    other.fitExtent();
    CHECK(gaugerender::cached(route, 120, half, &other).empty());
    CHECK(*gaugerender::render(route, 120, half, &other).rgba !=
          *gaugerender::render(route, 120, half, &r).rgba);
}

// A clip's GPS heading north-east: a fix a second, 0.0001 degrees north and
// 0.0002 east each.
std::shared_ptr<const Telemetry> movingTelemetry()
{
    orbiscore::GpsTrack track;
    for (int s = 0; s <= 20; ++s)
        track.fixes.push_back({s * 1000, 59.0 + s * 1e-4, 18.0 + s * 2e-4, 10.0, 45.0, 100.0});
    return std::make_shared<const Telemetry>(track);
}

// The route over the whole timeline: each clip's used part, a stretch per
// clip, at its speed; a clip without GPS left out, the ride standing still
// across it. North up, east to the right, fitted into the square with its
// shape kept. A route gauge reads how far along it the ride is.
void testRoute()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    const int b = t.appendClip("/c/b.insv", 20000, 30.0);
    t.appendClip("/c/c.insv", 20000, 30.0);
    t.setClipTrimIn(a, 2000);
    t.setClipTrimOut(a, 10000); // 0..8 s: source 2..10 s
    t.setClipSpeed(b, 2.0);     // 8..18 s: source 0..20 s
    renderjobs::FieldSources sources;
    sources.gps.insert("/c/a.insv", movingTelemetry());
    sources.gps.insert("/c/b.insv", movingTelemetry()); // starts back where a did
    const title::Clock clock = renderjobs::titleClock(t, sources);

    const auto fixes = clock.route(500);
    CHECK(fixes.size() == 2);
    if (fixes.size() == 2) {
        CHECK(fixes[0].front().timelineMs == 0 && fixes[0].back().timelineMs == 7999);
        CHECK(near(fixes[0].front().latitude, 59.0002, 1e-9)); // source 2 s
        CHECK(fixes[1].front().timelineMs == 8000 && fixes[1].back().timelineMs == 17999);
        CHECK(near(fixes[1].back().longitude, 18.0 + 19.998 * 2e-4, 1e-7)); // at 2x
    }

    const std::shared_ptr<const gaugerender::Route> route = gaugerender::routeOf(clock);
    CHECK(route && route->stretches.size() == 2);
    if (!route || route->stretches.size() != 2)
        return;
    const auto &sa = route->stretches[0], &sb = route->stretches[1];
    // In metres, east and north: b covers the whole track, a's trim only
    // part of it; 0.0002 degrees east a second at 59 degrees north is
    // 11.5 m, 0.0001 north 11.1 m.
    const double east =
        6371000.0 * std::numbers::pi / 180.0 * std::cos(59.001 * std::numbers::pi / 180.0);
    CHECK(near(sb.back().x - sb.front().x, 19.998 * 2e-4 * east, 0.5));
    CHECK(near((sb.back().y - sb.front().y) / (sb.back().x - sb.front().x),
               0.5 * 6371000.0 * std::numbers::pi / 180.0 / east, 1e-3));
    CHECK(sa.front().x > sb.front().x && sa.back().x < sb.back().x);
    CHECK(near(route->xLo, sb.front().x, 1e-9) && near(route->yHi, sb.back().y, 1e-9));
    // How far along: a's length, then held through the cut, then b's.
    CHECK(near(route->alongAt(-5), 0.0, 1e-12) && near(route->alongAt(0), 0.0, 1e-12));
    CHECK(near(route->alongAt(7999), sa.back().along, 1e-12));
    CHECK(near(sb.front().along, sa.back().along, 1e-12)); // no length across the cut
    CHECK(route->alongAt(13000) > sb.front().along && route->alongAt(13000) < sb.back().along);
    CHECK(near(route->alongAt(25000), sb.back().along, 1e-12)); // over c, held
    double last = -1.0;
    for (qint64 ms = 0; ms < 30000; ms += 37) {
        const double along = route->alongAt(ms);
        CHECK(along >= last - 1e-12);
        last = along;
    }
    // The same route, the same key; another trim, another.
    CHECK(gaugerender::routeOf(clock)->key == route->key);
    t.setClipTrimIn(a, 3000);
    CHECK(gaugerender::routeOf(renderjobs::titleClock(t, sources))->key != route->key);
    t.setClipTrimIn(a, 2000);

    gauge::Style style;
    style.kind = gauge::Kind::Route;
    style.routeView = gauge::RouteView::Trip;
    GaugeSource src(style, 30000, 200, 1920, 1080, clock, 0);
    CHECK(src.readingAt(4000).hasValue && !src.readingAt(20000).hasValue); // c: no dot
    CHECK(near(src.readingAt(20000).position, sb.back().along, 1.0));
    // Nothing with GPS: no route, an empty gauge.
    const title::Clock none = renderjobs::titleClock(t, {});
    CHECK(!gaugerender::routeOf(none));
    GaugeSource empty(style, 30000, 200, 1920, 1080, none, 0);
    CHECK(!empty.readingAt(4000).hasValue && !empty.at(4000).empty());
    // A route that stays in one place still shows it: a mark, not just the
    // face.
    gaugerender::Route still;
    still.stretches.push_back({{0, 0.0, 0.0, 0.0}, {2000, 0.0, 0.0, 0.0}});
    still.key = 79;
    still.fitExtent();
    gaugerender::Route outside = still;
    for (gaugerender::Route::Point &q : outside.stretches.front())
        q.x = 5000.0;          // drawn off the picture
    outside.key = 80;          // its extent left at the first one's
    gaugerender::Reading away; // no dot
    CHECK(*gaugerender::render(style, 200, away, &still).rgba !=
          *gaugerender::render(style, 200, away, &outside).rgba);
}

// A route ahead: turned so the way the ride heads is up, from a chord of
// a few seconds; held through a stop; its face reaching the road from 20 s
// behind to its time ahead, eased; only the stretch the ride is on, so it
// ends at a cut; nothing in a gap or without GPS now.
void testRouteAhead()
{
    // 60 s east at 20 m/s, then 60 s north; a cut; 60 s somewhere else.
    gaugerender::Route r;
    std::vector<gaugerender::Route::Point> a, b;
    double along = 0.0;
    for (int i = 0; i <= 240; ++i) {
        const int64_t ms = i * 500;
        const double x = std::min(ms, int64_t(60000)) * 0.02;
        const double y = std::max(int64_t(0), ms - 60000) * 0.02;
        if (!a.empty())
            along += std::hypot(x - a.back().x, y - a.back().y);
        a.push_back({ms, x, y, along});
    }
    for (int i = 0; i <= 120; ++i) {
        const int64_t ms = 120500 + i * 500;
        b.push_back({ms, 50000.0, 50000.0 - i * 10.0, along + i * 10.0});
    }
    r.stretches = {a, b};
    r.key = 81;
    r.fitExtent();
    gauge::Style style;
    style.kind = gauge::Kind::Route;
    style.aheadS = 30.0;
    const Telemetry::Values gps;
    const auto at = [&](int64_t ms, int h = 400) {
        return gaugerender::readingOf(style, gaugerender::Moment{gps, std::nullopt, ms}, h, &r);
    };
    const gaugerender::Reading east = at(20000);
    CHECK(east.hasValue && east.stretch == 0 && near(east.position2, 90.0, 0.2));
    // To half a pixel: ~1.5 m on a face reaching ~500 m.
    CHECK(near(east.position, 400.0, 2.0));
    CHECK(near(east.alongFrom, 0.0, 2.0) && near(east.alongTo, 1000.0, 2.0)); // 0..50 s
    // 30 s ahead in a straight line: the face's reach fits 600 m ahead of
    // the dot, eased by the moments around it (all straight here).
    CHECK(east.zoom > 600.0 * 0.9 / 1.3 && east.zoom < 600.0);
    const gaugerender::Reading north = at(100000);
    CHECK(north.hasValue && near(north.position2, 0.0, 0.2));
    CHECK(near(north.alongTo, along, 2.0)); // the stretch's end, not past the cut
    const gaugerender::Reading other = at(150000);
    CHECK(other.hasValue && other.stretch == 1 && near(other.position2, 180.0, 0.2));
    CHECK(near(other.alongFrom, along + (150000 - 120500 - 20000) / 50.0, 2.0));
    CHECK(!at(120200).hasValue); // in the cut
    CHECK(!gaugerender::readingOf(style, gaugerender::Moment{std::nullopt, std::nullopt, 20000},
                                  400, &r)
               .hasValue); // no GPS now
    // The zoom eases into the bend: no jump from one moment to the next.
    double last = at(50000).zoom;
    for (int64_t ms = 50040; ms <= 70000; ms += 40) {
        const double z = at(ms).zoom;
        CHECK(std::abs(std::log(z / last)) < 0.011);
        last = z;
    }
    // A stop: standing still the heading holds the way it came.
    gaugerender::Route stop;
    std::vector<gaugerender::Route::Point> st;
    for (int i = 0; i <= 120; ++i) {
        const int64_t ms = i * 500;
        const double x = std::min(ms, int64_t(20000)) * 0.01; // stops after 20 s
        st.push_back({ms, x, -x, x * std::sqrt(2.0)});
    }
    stop.stretches = {st};
    stop.key = 82;
    stop.fitExtent();
    const gaugerender::Reading standing =
        gaugerender::readingOf(style, gaugerender::Moment{gps, std::nullopt, 50000}, 400, &stop);
    CHECK(standing.hasValue && near(standing.position2, 135.0, 0.3)); // south-east
    // Its pictures: round, the arrow, each moment its own; the trip view
    // another.
    const gaugerender::Picture p1 = gaugerender::render(style, 200, at(20000, 200), &r);
    const gaugerender::Picture p2 = gaugerender::render(style, 200, at(100000, 200), &r);
    CHECK(!p1.empty() && p1.width == 200 && *p1.rgba != *p2.rgba);
    gauge::Style trip = style;
    trip.routeView = gauge::RouteView::Trip;
    CHECK(*gaugerender::render(trip, 200, at(20000, 200), &r).rgba != *p1.rgba);
    CHECK(trip.clamped().aheadS == 30.0);
    trip.aheadS = 1.0;
    CHECK(trip.clamped().aheadS == gauge::Style::kMinAheadS);
}

// A gauge's next change against every ms, as far ahead as it looks.
void testGaugeSource()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    t.appendClip("/c/b.insv", 20000, 30.0);
    t.setClipTrimOut(a, 3000);
    renderjobs::FieldSources sources;
    sources.gps.insert("/c/a.insv", rampTelemetry());
    const title::Clock clock = renderjobs::titleClock(t, sources);
    gauge::Style style;
    style.kind = gauge::Kind::Bar;
    GaugeSource src(style, 5000, 60, 1920, 1080, clock, 0);
    CHECK(src.readingAt(0).hasValue && src.readingAt(0).number == 36);
    CHECK(!src.readingAt(3500).hasValue); // b: no GPS
    const exportpipe::Still still = src.at(1000);
    CHECK(!still.empty() && still.height == 60 &&
          near(still.widthPerSize, gauge::aspect(style.kind) * 1080.0 / 1920.0, 1e-12));
    CHECK(src.ready(1000).rgba == still.rgba);
    for (qint64 ms = 0; ms < 5000; ms += 53) {
        const gaugerender::Reading now = src.readingAt(ms);
        qint64 expect = -1;
        for (qint64 u = ms + 1; u <= std::min<qint64>(5000, ms + GaugeSource::kLookaheadMs); ++u)
            if (src.readingAt(u) != now) {
                expect = u;
                break;
            }
        CHECK(src.nextChange(ms) == expect);
    }
}

// Playback and the export show a gauge alike: the same picture, the same
// place, across value changes and into a clip without GPS.
void testGaugeFeedVsExport()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    t.appendClip("/c/b.insv", 20000, 30.0);
    t.setClipTrimOut(a, 3000);
    const int v = t.addTrack(Track::Kind::Video, "Gauge");
    const int id = t.addGaugeClip(v, 1000, gauge::Style{}, 4000);
    renderjobs::FieldSources sources;
    sources.gps.insert("/c/a.insv", rampTelemetry());
    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed =
        renderjobs::insetFeed(t, 1920, 1080, privacy, sources);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy, sources);
    CHECK(feed.size() == 1 && jobs.size() == 1);
    if (feed.size() != 1 || jobs.size() != 1)
        return;
    CHECK(near(feed[0].aspect, 1.0, 1e-12) && near(jobs[0].aspect, 1.0, 1e-12));
    InsetFeed player;
    player.setClips(feed);
    const TrackClip &c = *t.trackClipById(id);
    DistinctPictures pictures;
    for (qint64 ms : {1000, 1500, 2999, 3000, 4999}) {
        exportpipe::Still jp;
        const inset::Rect er = titleRect(jobs[0], ms - c.startMs, 1920, 1080, &jp);
        CHECK(!jp.empty());
        if (jp.empty())
            continue;
        pictures.insert(*jp.rgba);
        std::vector<EquirectViewportWindow::InsetDraw> drawn;
        for (int i = 0; i < 400; ++i) {
            drawn = player.frameFor(ms, false);
            if (drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(drawn.size() == 1 && drawn[0].rgba && *drawn[0].rgba == *jp.rgba);
        if (drawn.size() != 1)
            continue;
        const inset::Rect pr = inset::place(drawn[0].look, {}, drawn[0].aspect, 1920, 1080);
        CHECK(near(pr.x, er.x, 1.0) && near(pr.y, er.y, 1.0) && near(pr.w, er.w, 1.0));
        // Its height the look's width, of the output height; centred on it.
        CHECK(near(er.h, gauge::defaultLook().width * 1080.0, 1.5));
        CHECK(near(er.x + er.w / 2.0, gauge::defaultLook().centerX * 1920.0, 1.0));
    }
    CHECK(pictures.size() == 4); // 3000 and 4999 both empty
}

// A transition: the other clip as a layer over each half, blending through
// the cut; the clips' own sound running on past it, crossfading.
void testTransitions()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0, 7680, 3840, 1);
    const int b = t.appendClip("/c/b.insv", 20000, 30.0, 7680, 3840, 1);
    const int c = t.appendClip("/c/c.mp4", 20000, 30.0, 1920, 1080, 0, true);
    t.setClipTrimIn(a, 2000);
    t.setClipTrimOut(a, 10000); // 8 s
    t.setClipTrimIn(b, 3000);
    t.setClipTrimOut(b, 13000);
    t.setClipSpeed(b, 2.0); // 5 s
    t.setClipTrimIn(c, 4000);
    t.setTransition(a, Transition::Type::Crossfade, 1000); // the cut at 8 s
    t.setTransition(b, Transition::Type::Crossfade, 2000); // the cut at 13 s

    // The export cuts into a crossfade at its exact time.
    const PrivacyBlur noBlur;
    CHECK(!renderjobs::clipJob(t.clipAt(0), t, noBlur).crossfadeIn);
    CHECK(renderjobs::clipJob(t.clipAt(1), t, noBlur).crossfadeIn);

    const std::vector<renderjobs::TransitionLayer> layers = renderjobs::transitionLayers(t);
    CHECK(layers.size() == 4);
    if (layers.size() != 4)
        return;
    // a | b: b from before its trim-in (at double speed), blending in to
    // half; then a past its trim-out, blending out from half.
    const renderjobs::TransitionLayer &in = layers[0], &out = layers[1];
    CHECK(in.clipIndex == 1 && in.startMs == 7500 && in.trimInMs == 2000 && in.trimOutMs == 3000);
    CHECK(in.rampFrom == 0.0f && in.rampTo == 0.5f);
    CHECK(out.clipIndex == 0 && out.startMs == 8000 && out.trimInMs == 10000 &&
          out.trimOutMs == 10500);
    CHECK(out.rampFrom == 0.5f && out.rampTo == 0.0f);
    CHECK(in.id < 0 && out.id < 0 && in.id != out.id && layers[2].id != in.id);
    CHECK(in.overClipId == a && out.overClipId == b); // each over the other clip
    CHECK(layers[2].clipIndex == 2 && layers[2].startMs == 12000 && layers[3].clipIndex == 1);

    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1920, 1080, privacy);
    const std::vector<exportpipe::InsetClipJob> jobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy);
    // The flat clip's own layer, then the four transition layers.
    CHECK(feed.size() == 5 && jobs.size() == 5);
    if (feed.size() != 5 || jobs.size() != 5)
        return;
    CHECK(feed[0].id == c && !feed[0].picture);
    const InsetFeed::Clip &f = feed[1];
    CHECK(f.id == in.id && f.fullFrame && f.picture && !f.pictureKey.isEmpty());
    CHECK(f.startMs == 7500 && f.trimInMs == 2000 && f.speed == 2.0 && f.spanMs() == 500);
    CHECK(near(f.aspect, 1920.0 / 1080.0) && near(f.look.width, 1.0));
    CHECK(f.rampFrom == 0.0f && f.rampTo == 0.5f);
    CHECK(jobs[1].picture && jobs[1].rampTo == 0.5f && jobs[1].startMs == 7500);
    // b | c: the flat clip blends in as its file's frames.
    CHECK(feed[3].path == "/c/c.mp4" && !feed[3].picture && feed[3].trimInMs == 3000);
    // A new setting of the clip it shows: a new picture.
    const QString key = f.pictureKey;
    ColorGrade g;
    g.exposureEv = 0.5f;
    t.setClipColor(b, g);
    CHECK(renderjobs::insetFeed(t, 1920, 1080, privacy)[1].pictureKey != key);

    // A keyframe group's offset is part of the picture too: its membership
    // and its offset keyframes each give the layer a new key.
    t.upsertClipReframeKey(b, 2000, ReframePose{});
    t.upsertClipReframeKey(b, 3000, ReframePose{0.2f, 0.0f, 0.0f, 2.0f});
    const QString plainKey = renderjobs::insetFeed(t, 1920, 1080, privacy)[1].pictureKey;
    const int grp = t.addClipReframeGroup(b, QList<qint64>{2000, 3000}, 0);
    CHECK(grp > 0);
    const QString groupedKey = renderjobs::insetFeed(t, 1920, 1080, privacy)[1].pictureKey;
    CHECK(groupedKey != plainKey);
    t.setClipReframeGroupOffset(b, grp, 2000, {0.3f, 0.0f, 0.0f, 1.0f}, 0);
    CHECK(renderjobs::insetFeed(t, 1920, 1080, privacy)[1].pictureKey != groupedKey);

    // So is where a split's small pane sits: its size and its corner.
    pane::Split split;
    split.layout = pane::Layout::Inset;
    t.setClipSplit(b, split);
    const QString splitKey = renderjobs::insetFeed(t, 1920, 1080, privacy)[1].pictureKey;
    split.insetSize = 0.45f;
    t.setClipSplit(b, split);
    const QString sizedKey = renderjobs::insetFeed(t, 1920, 1080, privacy)[1].pictureKey;
    CHECK(sizedKey != splitKey);
    split.insetCorner = pane::Corner::TopLeft;
    t.setClipSplit(b, split);
    CHECK(renderjobs::insetFeed(t, 1920, 1080, privacy)[1].pictureKey != sizedKey);
    t.setClipSplit(b, pane::Split{});

    // The sound: a's runs half the transition past the cut and fades out
    // over all of it, b's starts half of it early and fades in.
    std::vector<orbiscore::MixClip> mix = renderjobs::mixClips(t);
    const auto clipOf = [&](const char *path) -> const orbiscore::MixClip * {
        for (const orbiscore::MixClip &m : mix)
            if (m.parts.size() == 1 && m.parts[0].path == path)
                return &m;
        return nullptr;
    };
    const orbiscore::MixClip *ma = clipOf("/c/a.insv");
    const orbiscore::MixClip *mb = clipOf("/c/b.insv");
    CHECK(ma && mb);
    if (!ma || !mb)
        return;
    CHECK(ma->startFrame == 0 && ma->lengthFrames == 8500 * 48 && ma->fadeOutFrames == 1000 * 48);
    CHECK(ma->fadeInFrames == 0);
    CHECK(mb->startFrame == 7500 * 48 && mb->inFrame == 2000 * 48 && mb->fadeInFrames == 1000 * 48);
    // ... and at its own end into c (a 2 s transition).
    CHECK(mb->lengthFrames == (500 + 5000 + 1000) * 48 && mb->fadeOutFrames == 2000 * 48);

    // A part of the timeline after the cut still plays a's sound for the
    // crossfade's second half (to 8.5 s): its voice mode counts for it.
    {
        orbiscore::NoiseReduction voice;
        voice.mode = orbiscore::NoiseMode::Voice;
        int sound = 0;
        for (int i = 0; i < t.trackCount(); ++i)
            for (const TrackClip &tc : t.trackAt(i).clips)
                if (tc.linkedClipId == a)
                    sound = tc.id;
        CHECK(sound != 0);
        t.setAudioClipNoise(sound, voice);
        const auto voiced = renderjobs::voiceModeClips(t, 8400, 9000);
        CHECK(voiced.size() == 1 && voiced[0].first == "a.insv");
        CHECK(renderjobs::voiceModeClips(t, 8500, 9000).empty());
        voice.mode = orbiscore::NoiseMode::Off;
        t.setAudioClipNoise(sound, voice);
    }

    // One that can't play (no footage before c's start) has no layers.
    t.setClipTrimIn(c, 0);
    CHECK(renderjobs::transitionLayers(t).size() == 2);
    mix = renderjobs::mixClips(t);
    mb = clipOf("/c/b.insv");
    CHECK(mb && mb->fadeOutFrames == 0);

    // A dip to black (b | c still can't play): black over a | b, in up to
    // the cut and out after it; the sound fades out and in, no longer.
    t.setTransition(a, Transition::Type::DipToBlack, 1000);
    const std::vector<renderjobs::TransitionLayer> dip = renderjobs::transitionLayers(t);
    CHECK(dip.size() == 2);
    if (dip.size() != 2)
        return;
    CHECK(dip[0].clipIndex == -1 && dip[0].startMs == 7500 &&
          dip[0].trimOutMs - dip[0].trimInMs == 500);
    CHECK(dip[0].rampFrom == 0.0f && dip[0].rampTo == 1.0f);
    CHECK(dip[0].overClipId == a && dip[1].overClipId == b);
    CHECK(dip[1].clipIndex == -1 && dip[1].startMs == 8000 && dip[1].rampFrom == 1.0f &&
          dip[1].rampTo == 0.0f);
    const std::vector<InsetFeed::Clip> dipFeed = renderjobs::insetFeed(t, 1920, 1080, privacy);
    const std::vector<exportpipe::InsetClipJob> dipJobs =
        renderjobs::insetJobs(t, 1920, 1080, privacy);
    CHECK(dipFeed.size() == 3 && dipJobs.size() == 3);
    if (dipFeed.size() != 3 || dipJobs.size() != 3)
        return;
    const InsetFeed::Clip &black = dipFeed[1];
    CHECK(black.id == dip[0].id && black.still && black.fullFrame && black.speed == 1.0);
    CHECK(black.spanMs() == 500 && black.rampTo == 1.0f && near(black.look.width, 1.0));
    const exportpipe::Still bp = black.still->at(0);
    CHECK(bp.width > 0 && bp.rgba->size() == size_t(bp.width * bp.height * 4));
    CHECK(bp.rgba->at(0) == 0 && bp.rgba->at(3) == 255); // opaque black
    CHECK(bp.widthPerSize == 0.0);                       // fills the layer
    CHECK(dipJobs[1].still == black.still && dipJobs[1].rampTo == 1.0f &&
          dipJobs[1].startMs == 7500);
    mix = renderjobs::mixClips(t);
    ma = clipOf("/c/a.insv");
    mb = clipOf("/c/b.insv");
    CHECK(ma && ma->lengthFrames == 8000 * 48 && ma->fadeOutFrames == 500 * 48);
    CHECK(mb && mb->startFrame == 8000 * 48 && mb->inFrame == 3000 * 48 &&
          mb->fadeInFrames == 500 * 48);
}

// A transition's 360 layer whose frames in [kBusyFromMs, kBusyToMs) have
// more privacy regions than the blur takes (exportpipe::PictureSource::
// refused), as ClipViewSource reads them: frames every 40 ms, its picture
// the frame's number. Given `failures`, its reads from kBusyFromMs on fail
// with an error instead, that many times (-1: every time), each time on
// the same frame -- graphics memory full for a while.
class BusyPicture : public exportpipe::PictureSource {
public:
    static constexpr int64_t kFrameUs = 40000, kBusyFromMs = 1000, kBusyToMs = 1480, kEndMs = 3000;
    BusyPicture(std::atomic<int> &reads, std::atomic<int> &seeks,
                std::atomic<int> *failures = nullptr)
        : m_reads(reads)
        , m_seeks(seeks)
        , m_failures(failures)
    {
    }
    bool open(std::string &, const std::atomic<bool> *) override { return true; }
    double fps() const override { return 1e6 / kFrameUs; }
    void setOutputSize(int, int) override { }
    const exportpipe::VideoFrame *frameAtUs(int64_t us) override
    {
        m_refused = false;
        const int64_t half = kFrameUs / 2;
        if (!m_haveCur || us + half < m_cur.ptsUs || us > m_cur.ptsUs + 1000000) {
            m_haveCur = m_haveNext = false;
            m_pos = std::max<int64_t>(0, (us - half + kFrameUs - 1) / kFrameUs);
            ++m_seeks;
            if (!read(m_cur))
                return nullptr;
            m_haveCur = true;
        }
        for (;;) {
            if (!m_haveNext) {
                if (!read(m_next)) {
                    if (m_refused)
                        return nullptr;
                    break;
                }
                m_haveNext = true;
            }
            if (m_next.ptsUs - half > us)
                break;
            std::swap(m_cur, m_next);
            m_haveNext = false;
        }
        return &m_cur;
    }
    bool readNext(exportpipe::VideoFrame &out) override
    {
        m_refused = false;
        if (m_haveNext) {
            out = std::move(m_next);
            m_haveNext = false;
            return true;
        }
        return read(out);
    }
    bool refused() const override { return m_refused; }
    const std::string &lastError() const override { return m_error; }

private:
    bool read(exportpipe::VideoFrame &out)
    {
        ++m_reads;
        m_error.clear(); // empty at the end
        const int64_t ms = m_pos++ * kFrameUs / 1000;
        if (ms >= kEndMs)
            return false;
        if (m_failures) {
            if (ms >= kBusyFromMs && m_failures->load() != 0) {
                if (m_failures->load() > 0)
                    --*m_failures;
                --m_pos;
                m_error = "out of graphics memory";
                return false;
            }
        } else if (ms >= kBusyFromMs && ms < kBusyToMs) {
            m_refused = true;
            m_error = "300 privacy regions";
            return false;
        }
        out.ptsMs = ms;
        out.ptsUs = ms * 1000;
        out.width = out.height = 2;
        out.rgba.assign(16, uint8_t(ms * 1000 / kFrameUs));
        return true;
    }
    std::atomic<int> &m_reads, &m_seeks;
    std::atomic<int> *m_failures;
    int64_t m_pos = 0;
    exportpipe::VideoFrame m_cur, m_next;
    bool m_haveCur = false, m_haveNext = false, m_refused = false;
    std::string m_error;
};

// Its layer in playback: paused on a refused frame the picture before stays
// up and nothing more is read (the frames after aren't the playhead's);
// playing, it reads on past them, as the main clip does -- not taken for
// the clip's end.
void testLayerRefusedFrames()
{
    std::atomic<int> reads{0}, seeks{0};
    InsetFeed::Clip c;
    c.id = 1;
    c.path = "/c/busy.insv";
    c.trimOutMs = BusyPicture::kEndMs;
    c.picture = [&] { return std::make_unique<BusyPicture>(reads, seeks); };
    c.pictureKey = "busy";
    InsetFeed player;
    player.setClips({c});
    // The frame number drawn at `ms`, once there is one (-1 if none in time).
    auto shown = [&](qint64 ms, bool playing) {
        int n = -1;
        for (int i = 0; i < 200 && n < 0; ++i) {
            const std::vector<EquirectViewportWindow::InsetDraw> d = player.frameFor(ms, playing);
            if (d.size() == 1 && d[0].rgba && !d[0].rgba->empty())
                n = (*d[0].rgba)[0];
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return n;
    };
    auto waitFor = [&](qint64 ms, bool playing, int frame) {
        for (int i = 0; i < 200; ++i) {
            if (shown(ms, playing) == frame)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    CHECK(waitFor(890, false, 22)); // 880 ms
    // Paused on a refused frame: 22 stays, and the reads stop.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(shown(1200, false) == 22);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const int readsParked = reads.load(), seeksParked = seeks.load();
    for (int i = 0; i < 30; ++i) {
        CHECK(shown(1200, false) == 22);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(reads.load() == readsParked && seeks.load() == seeksParked);
    // Played on: the frames after them, read on without a seek.
    int last = -1;
    for (qint64 ms = 1200; ms <= 1800; ms += 10) {
        last = shown(ms, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(last >= 1720 / 40 && last <= 1800 / 40);
    CHECK(seeks.load() == seeksParked);
    std::printf("layer refused frames: %d reads paused, %d after play, last frame %d\n",
                readsParked, reads.load(), last);

    // Played into them from before: on past them as well, not held at the
    // last frame before them as if the clip had ended.
    InsetFeed played;
    played.setClips({c});
    for (int i = 0; i < 200 && played.frameFor(800, false).empty(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    last = -1;
    for (qint64 ms = 800; ms <= 1800; ms += 10) {
        const std::vector<EquirectViewportWindow::InsetDraw> d = played.frameFor(ms, true);
        if (d.size() == 1 && d[0].rgba && !d[0].rgba->empty())
            last = (*d[0].rgba)[0];
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(last >= 1720 / 40 && last <= 1800 / 40);
}

// An export's crossfade layer waiting for its clip's motion data (a slow
// card): Cancel ends the wait within the cache's poll, and the compositor
// fails with "cancelled" instead of waiting for the read to finish.
void testLayerCancelWhileWaiting()
{
    std::atomic<bool> cancel{false}, waiting{false};
    ReframeExportController::ClipJob clip;
    clip.clipPath = "/c/slow.insv";
    clip.stabTrack = [&](const ReframeExportController::WaitProgress &progress)
        -> std::shared_ptr<const orbiscore::ImuTrack> {
        waiting = true;
        while (!progress || progress(0.5)) // a read that doesn't end, polled every 50 ms
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return nullptr;
    };
    exportpipe::InsetClipJob j;
    j.path = "/c/slow.insv";
    j.trimOutMs = 1000;
    j.picture = [clip] {
        ClipViewSource::Spec spec;
        spec.job = clip;
        spec.fps = 30.0;
        return std::make_unique<ClipViewSource>(spec);
    };
    exportpipe::InsetCompositor comp({j}, 64, 36, 30.0);
    comp.setCancel(&cancel);
    std::chrono::steady_clock::time_point cancelledAt;
    std::thread canceller([&] {
        for (int i = 0; i < 1000 && !waiting; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        cancelledAt = std::chrono::steady_clock::now();
        cancel = true;
    });
    std::vector<uint8_t> y(64 * 36, 16), uv(64 * 18, 128);
    std::string err;
    const bool ok =
        comp.composite(exportpipe::TimelineTime::ofMs(100), y.data(), 64, uv.data(), 64, err);
    const auto back = std::chrono::steady_clock::now();
    canceller.join();
    CHECK(waiting && !ok && err == "/c/slow.insv: cancelled");
    CHECK(back - cancelledAt < std::chrono::milliseconds(200));
}

// A layer read that fails with an error isn't the clip's end: playback
// holds the picture before it and tries again, playing on once it reads --
// and, while it doesn't, tries only now and then.
void testLayerFailedReads()
{
    // The frame number drawn while playing from `fromMs` to `toMs` in real
    // time: the last one, and whether one was drawn all along.
    auto play = [](InsetFeed &player, qint64 fromMs, qint64 toMs, bool &always) {
        for (int i = 0; i < 200 && player.frameFor(fromMs, false).empty(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        int last = -1;
        always = true;
        for (qint64 ms = fromMs; ms <= toMs; ms += 10) {
            const std::vector<EquirectViewportWindow::InsetDraw> d = player.frameFor(ms, true);
            if (d.size() == 1 && d[0].rgba && !d[0].rgba->empty())
                last = (*d[0].rgba)[0];
            else
                always = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return last;
    };
    std::atomic<int> reads{0}, seeks{0}, failures{3};
    InsetFeed::Clip c;
    c.id = 1;
    c.path = "/c/full.insv";
    c.trimOutMs = BusyPicture::kEndMs;
    c.picture = [&] { return std::make_unique<BusyPicture>(reads, seeks, &failures); };
    c.pictureKey = "full";
    // A few failed reads at 1 s: played on past them.
    {
        InsetFeed player;
        player.setClips({c});
        bool always = false;
        const int last = play(player, 800, 1800, always);
        CHECK(failures.load() == 0 && always);
        CHECK(last >= 1720 / 40 && last <= 1800 / 40);
    }
    // Reads failing for good from 1 s: the frame before stays up, tried
    // again every so often (not as fast as the decoder thread can).
    failures = -1;
    {
        InsetFeed player;
        player.setClips({c});
        for (int i = 0; i < 200 && player.frameFor(800, false).empty(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const int before = reads.load();
        bool always = false;
        const int last = play(player, 800, 1800, always);
        CHECK(always && last == 960 / 40);
        CHECK(reads.load() - before < 40);
        std::printf("layer failed reads: %d reads in 1 s of failing\n", reads.load() - before);
    }
}

// Playback draws a transition's layer only over the main-track clip it
// blends with, and a little past its span: the main picture may lag the
// clock at the cut, and the layer goes with the picture, not the clock.
void testLayerOverMainClip()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0, 7680, 3840, 1);
    const int b = t.appendClip("/c/b.insv", 20000, 30.0, 7680, 3840, 1);
    t.setClipTrimOut(a, 8000);
    t.setTransition(a, Transition::Type::DipToBlack, 1000); // black 7.5-8 s over a, 8-8.5 s over b
    InsetFeed feed;
    feed.setClips(renderjobs::insetFeed(t, 1920, 1080, PrivacyBlur()));
    const auto drawn = [&](qint64 ms, int mainClipId) {
        return feed.frameFor(ms, false, mainClipId);
    };
    CHECK(drawn(7600, a).size() == 1);
    CHECK(drawn(7600, b).empty() && drawn(7600, 0).empty());
    // Just past the cut, the main track still showing a: still a's layer,
    // at its end (all black).
    const std::vector<EquirectViewportWindow::InsetDraw> late = drawn(8010, a);
    CHECK(late.size() == 1 && late[0].look.opacity > 0.99f && late[0].locked);
    // b on screen: the layer going out over it.
    const std::vector<EquirectViewportWindow::InsetDraw> over = drawn(8010, b);
    CHECK(over.size() == 1 && over[0].look.opacity > 0.9f);
    CHECK(over.size() == 1 && late.size() == 1 && over[0].clipId != late[0].clipId);
    // b showing a frame early: already b's layer, at its start.
    CHECK(drawn(7990, b).size() == 1);
    // Well outside: none.
    CHECK(drawn(7000, a).empty() && drawn(9000, b).empty());
}

// More overlays at once than the viewport used to draw (5): playback hands
// the viewport every one, bottom-most first, as many as the export draws.
void testManyOverlays()
{
    Timeline t;
    t.appendClip("/c/ride.insv", 20000, 30.0);
    constexpr int kOverlays = 8;
    std::vector<int> ids; // top track first
    for (int i = 0; i < kOverlays; ++i) {
        const int v = t.addTrack(Track::Kind::Video, QString("Text %1").arg(i));
        title::Style style;
        style.text = QString("Overlay %1").arg(i);
        ids.push_back(t.addTitleClip(v, 1000, style, 4000));
    }
    std::vector<int> bottomFirst; // the order both should draw in
    for (int i = t.trackCount() - 1; i >= 0; --i)
        for (const TrackClip &c : t.trackAt(i).clips)
            if (std::find(ids.begin(), ids.end(), c.id) != ids.end())
                bottomFirst.push_back(c.id);
    CHECK(bottomFirst.size() == size_t(kOverlays));
    const PrivacyBlur privacy;
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1920, 1080, privacy);
    CHECK(feed.size() == size_t(kOverlays));
    CHECK(renderjobs::insetJobs(t, 1920, 1080, privacy).size() == size_t(kOverlays));
    InsetFeed player;
    player.setClips(feed);
    const std::vector<EquirectViewportWindow::InsetDraw> drawn = drawnAt(player, 3000, kOverlays);
    CHECK(drawn.size() == size_t(kOverlays));
    std::vector<int> drawnIds;
    for (const EquirectViewportWindow::InsetDraw &d : drawn)
        drawnIds.push_back(d.clipId);
    CHECK(drawnIds == bottomFirst);
}

// More titles than pictures are kept: asking for the layers makes none of
// them, so another edit costs no more than the first.
void testManyTitles()
{
    Timeline t;
    t.appendClip("/c/ride.insv", 200000, 30.0);
    const int v = t.addTrack(Track::Kind::Video, "Titles");
    title::Style style;
    for (int i = 0; i < 150; ++i) {
        style.text = QStringLiteral("WORD %1").arg(i);
        t.addTitleClip(v, i * 1000, style, 900);
    }
    const std::vector<InsetFeed::Clip> feed = renderjobs::insetFeed(t, 1080, 1920, PrivacyBlur());
    CHECK(feed.size() == 150);
    for (const InsetFeed::Clip &f : feed)
        CHECK(f.still && f.still->ready(0).empty());

    // More sizes than are kept, asked for twice: each still its own title's,
    // and the same text in another style has another size.
    title::Style wide = style;
    wide.letterSpacing = 0.5f;
    title::Style boxed = style;
    boxed.box.on = true;
    for (int round = 0; round < 2; ++round) {
        for (int px = 20; px < 24; ++px)
            for (int i = 0; i < 4200; ++i) {
                style.text = QString::number(i);
                titlerender::sizeOf(style, px);
            }
        for (const title::Style &s : {wide, boxed, style}) {
            const titlerender::Picture pic = titlerender::render(s, 40);
            CHECK(titlerender::sizeOf(s, 40) == QSize(pic.width, pic.height));
        }
    }
    style.text = wide.text;
    CHECK(titlerender::sizeOf(wide, 40) != titlerender::sizeOf(style, 40));
    CHECK(titlerender::sizeOf(boxed, 40) != titlerender::sizeOf(style, 40));
}

void testMissingSources()
{
    Timeline t;
    t.appendClip("/c/here.insv", 20000, 30.0);
    t.appendClip("/c/gone.insv", 20000, 30.0);
    t.appendClip("/c/gone.insv", 20000, 30.0); // the same file twice: listed once
    const int music = t.addTrack(Track::Kind::Audio, "Music");
    const int mutedTrack = t.addTrack(Track::Kind::Audio, "Muted");
    t.setTrackAudio(mutedTrack, 0.0, true);
    t.addAudioClip(music, "/m/song.wav", 5000, 0);
    const int quiet = t.addAudioClip(music, "/m/quiet.wav", 5000, 6000);
    t.setAudioClipLevel(quiet, 0.0, true);
    t.addAudioClip(mutedTrack, "/m/off.wav", 5000, 0);
    const int v1 = t.addTrack(Track::Kind::Video, "V1");
    const int hidden = t.addTrack(Track::Kind::Video, "Hidden");
    t.setTrackAudio(hidden, 0.0, true);
    t.addVideoClip(v1, "/v/inset.mp4", 4000, 0, 1920, 1080);
    t.addVideoClip(hidden, "/v/hidden.mp4", 4000, 0, 1920, 1080);

    CHECK(renderjobs::missingSources(t, renderjobs::MissingFor::Timeline).isEmpty());

    t.setSourcesMissing({{"/c/gone.insv", true},
                         {"/m/song.wav", true},
                         {"/m/quiet.wav", true},
                         {"/m/off.wav", true},
                         {"/v/inset.mp4", true},
                         {"/v/hidden.mp4", true}});
    // Muted clip, muted track and hidden track aren't exported: not listed.
    const QList<renderjobs::MissingSource> missing =
        renderjobs::missingSources(t, renderjobs::MissingFor::Export);
    QStringList paths;
    for (const renderjobs::MissingSource &m : missing)
        paths << m.path;
    CHECK((paths == QStringList{"/c/gone.insv", "/m/song.wav", "/v/inset.mp4"}));
    if (missing.size() == 3)
        CHECK((missing[0].places == QStringList{"clip 2", "clip 3"}));
    // The display lines name each file's place on the timeline (and its
    // path under it), so several missing at once stay tellable apart.
    const QStringList lines = renderjobs::missingSourceLines(t, renderjobs::MissingFor::Export);
    CHECK(lines.size() == 3);
    if (lines.size() == 3) {
        CHECK(lines[0].startsWith(QLatin1String("gone.insv -- clip 2, clip 3")));
        CHECK(lines[0].contains(QLatin1String("/c/gone.insv")));
        CHECK(lines[1].startsWith(QStringLiteral("song.wav -- sound on “Music”")));
        CHECK(lines[2].startsWith(QStringLiteral("inset.mp4 -- inset on “V1”")));
    }
    // Opening the project: every file the timeline uses, in the same order.
    paths.clear();
    for (const renderjobs::MissingSource &m :
         renderjobs::missingSources(t, renderjobs::MissingFor::Timeline))
        paths << m.path;
    CHECK((paths == QStringList{"/c/gone.insv", "/m/song.wav", "/m/quiet.wav", "/m/off.wav",
                                "/v/inset.mp4", "/v/hidden.mp4"}));

    // A take whose clip file is there but whose lens-1 file isn't (a ONE X2
    // clip): with the pool, the line names the missing file.
    QTemporaryDir tmp;
    const QString lead = tmp.filePath(QStringLiteral("VID_20250816_103807_00_001.insv"));
    const QString second = tmp.filePath(QStringLiteral("VID_20250816_103807_10_001.insv"));
    {
        QFile f(lead);
        CHECK(f.open(QIODevice::WriteOnly));
    }
    Timeline take;
    take.appendClip(lead, 5000, 25.0, 2880, 2880);
    take.setSourcesMissing({{lead, true}});
    MediaPool pool;
    MediaItem item{lead, MediaItem::Kind::Clip360, 5000};
    item.companions = {second};
    pool.add(item);
    const QStringList takeLines =
        renderjobs::missingSourceLines(take, renderjobs::MissingFor::Timeline, &pool);
    CHECK(takeLines.size() == 1);
    if (takeLines.size() == 1) {
        CHECK(takeLines[0].startsWith(QLatin1String("VID_20250816_103807_10_001.insv -- clip 1")));
        CHECK(takeLines[0].contains(second));
    }
}

void testClipJob(const QString &dir)
{
    Timeline t;
    const int id = t.appendClip("/c/ride.insv", 20000, 30.0);
    t.setClipTrimIn(id, 2000);
    t.setClipTrimOut(id, 9000);
    t.setClipSpeed(id, 2.0);
    ColorGrade g;
    g.exposureEv = 1.0f;
    t.setClipColor(id, g);
    t.setSourceSeamCorrection("/c/ride.insv", {{-0.5, 0.25, 0.1}}, 2);
    PrivacyBlur privacy;
    privacy.scans().setDirectory(dir);

    const ClipItem &c = t.clipAt(0);
    ReframeExportController::ClipJob job = renderjobs::clipJob(c, t, privacy);
    CHECK(job.clipPath == "/c/ride.insv" && job.trimInMs == 2000 && job.trimOutMs == 9000);
    CHECK(job.speed == 2.0 && job.colorGrade.adjust[0] == 1.0f);
    CHECK(job.seamCorrection.lens1RotDeg[1] == 0.25); // measured under Premium (2), the clip's
    CHECK(job.lensGuard == stitch::PreviewStitchConfig::LensGuard::Premium &&
          job.stitchMethod == stitch::PreviewStitchConfig::Method::New); // a new clip's
    CHECK(!job.stab);                                                    // stabilization off
    CHECK(!job.poseAt); // no keys: looking straight ahead
    CHECK(!job.blur);   // no blur
    SourceStitch fileStitch = t.clipAt(0).sourceStitch;
    fileStitch.lensGuard = stitch::PreviewStitchConfig::LensGuard::Standard;
    fileStitch.stitchMethod = stitch::PreviewStitchConfig::Method::FixedSeam;
    t.setSourceStitch("/c/ride.insv", fileStitch);
    job = renderjobs::clipJob(t.clipAt(0), t, privacy);
    CHECK(job.lensGuard == stitch::PreviewStitchConfig::LensGuard::Standard &&
          job.stitchMethod == stitch::PreviewStitchConfig::Method::FixedSeam);
    CHECK(job.seamCorrection.lens1RotDeg[1] == 0.0); // measured under another guard
    fileStitch.lensGuard = stitch::PreviewStitchConfig::LensGuard::Premium;
    fileStitch.stitchMethod = stitch::PreviewStitchConfig::Method::DepthSeam;
    t.setSourceStitch("/c/ride.insv", fileStitch);

    t.upsertClipReframeKey(id, 3000, {0.5f, 0.0f, 0.0f, 1.2f});
    job = renderjobs::clipJob(t.clipAt(0), t, privacy);
    CHECK(job.poseAt);
    if (job.poseAt) {
        view::Pose pose;
        job.poseAt(5000, pose);
        CHECK(near(pose.yaw, 0.5f) && near(float(pose.fov), 1.2f) && pose.distortionIsAuto());
    }
}

void testSuggestedPaths(const QString &dir)
{
    CHECK(renderjobs::suggestedExportPath(QString()) == QDir::homePath() + "/timeline.mp4");
    // A clip's: named after it, as a file can be.
    CHECK(renderjobs::suggestedExportPath(QString(), "video 1") ==
          QDir::homePath() + "/video 1.mp4");
    CHECK(renderjobs::suggestedExportPath(QString(), "../a: b/c?. ") ==
          QDir::homePath() + "/-a- b-c-.mp4");
    CHECK(renderjobs::suggestedExportPath(QString(), "...") == QDir::homePath() + "/clip.mp4");
    const QString file = projectfolder::create(dir, "Ride");
    CHECK(!file.isEmpty());
    const QString first = renderjobs::suggestedExportPath(file);
    CHECK(renderjobs::suggestedExportPath(file, "video 1") ==
          QFileInfo(first).absoluteDir().filePath("video 1.mp4"));
    CHECK(first == QDir(projectfolder::exportsDir(file)).filePath("Ride.mp4"));
    QFile f(first);
    CHECK(f.open(QIODevice::WriteOnly));
    f.close();
    CHECK(renderjobs::suggestedExportPath(file) ==
          QDir(projectfolder::exportsDir(file)).filePath("Ride-2.mp4"));

    const QString shot = renderjobs::suggestedScreenshotPath(file, "/c/ride.insv", 62003);
    CHECK(shot == QDir(projectfolder::screenshotsDir(file)).filePath("Ride_01m02s003.png"));
    CHECK(renderjobs::suggestedScreenshotPath(QString(), "/c/ride.insv", -5)
              .endsWith("/ride_00m00s000.png")); // unsaved: named after the clip
    // Of a clip cut from a video: named after it, as a file can be.
    CHECK(renderjobs::suggestedScreenshotPath(file, "/c/ride.insv", 1500, "a/b: c") ==
          QDir(projectfolder::screenshotsDir(file)).filePath("a-b- c_00m01s500.png"));
}

// An export or a screenshot never goes over one of the project's own files,
// under any name: the media (a take's companion and a recording's parts
// too) and the project file, by a link as well.
void testProjectFileAt(const QString &dir)
{
    const QString d = QDir(dir).filePath("own");
    CHECK(QDir().mkpath(d));
    const auto make = [&](const QString &name) {
        QFile f(QDir(d).filePath(name));
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("x");
        return f.fileName();
    };
    const QString lead = make("VID_00_001.insv");
    const QString companion = make("VID_10_001.insv");
    const QString part = make("VID_00_002.insv");
    const QString music = make("song.mp3");
    const QString project = make("Ride.orp");
    const QString other = make("old-export.mp4");

    MediaPool pool;
    MediaItem take;
    take.path = lead;
    take.companions = {companion};
    take.parts = {{lead, 0, 1000}, {part, 1000, 1000}};
    CHECK(pool.add(take));
    MediaItem song;
    song.path = music;
    song.kind = MediaItem::Kind::Audio;
    CHECK(pool.add(song));

    using renderjobs::projectFileAt;
    CHECK(projectFileAt(lead, pool, project) == lead);
    CHECK(projectFileAt(companion, pool, project) == companion);
    CHECK(projectFileAt(part, pool, project) == part);
    CHECK(projectFileAt(music, pool, project) == music);
    CHECK(projectFileAt(project, pool, project) == project);
    CHECK(projectFileAt(d + "/./VID_10_001.insv", pool, project) == companion);
    CHECK(projectFileAt(other, pool, project).isEmpty()); // replacing an export is fine
    CHECK(projectFileAt(QDir(d).filePath("new.mp4"), pool, project).isEmpty());
    CHECK(projectFileAt(other, pool, QString()).isEmpty()); // an unsaved project

    // The same file by another name: a symbolic link and a hard link. On
    // Windows QFile::link makes a shortcut (.lnk), which isn't another name.
#ifndef _WIN32
    const QString sym = QDir(d).filePath("sym.mp4");
    CHECK(QFile::link(part, sym));
    CHECK(projectFileAt(sym, pool, project) == part);
#endif
    const QString hard = QDir(d).filePath("hard.mp4");
    std::error_code ec;
    std::filesystem::create_hard_link(music.toStdString(), hard.toStdString(), ec);
    CHECK(!ec);
    CHECK(projectFileAt(hard, pool, project) == music);
}

} // namespace

// A title's or a gauge's picture doesn't depend on what the process drew
// before it: drawn again once the picture caches have let it go, after text
// through Qt's glyph cache (as the widgets draw theirs, on this thread), it
// is the same to the byte. Qt's FreeType faces would
// otherwise move outlines by the last cached glyph's sub-pixel offset.
void testOverlayTextRepeats()
{
    title::Style t;
    t.text = QStringLiteral("Col du Galibier\n2642 m");
    t.bold = false;
    t.outline.on = true;
    t.outline.width = 0.05f;
    t.letterSpacing = 0.013f; // a style no other test draws
    gauge::Style dial;
    dial.reads = gauge::Reads::Altitude;
    dial.units.altitude = title::AltitudeUnit::Feet;
    dial.max = 557.0;
    Telemetry::Values v;
    v.altitudeM = 457.0;
    const gaugerender::Reading r = gaugerender::readingOf(dial, v, 1080);
    const titlerender::Picture title1 = titlerender::render(t, 92);
    const titlerender::Picture small1 = titlerender::render(t, 40);
    const gaugerender::Picture gauge1 = gaugerender::render(dial, 1080, r);
    CHECK(!title1.empty() && !small1.empty() && !gauge1.empty());

    // Others drawn until both caches have let the pictures go.
    for (int i = 0; i < 70; ++i) {
        title::Style other = t;
        other.text = QString::number(i);
        titlerender::render(other, 20);
    }
    gauge::Style bar;
    bar.kind = gauge::Kind::Bar;
    for (int i = 0; i < 24; ++i) {
        Telemetry::Values o;
        o.speedMps = i;
        gaugerender::render(bar, 1080, gaugerender::readingOf(bar, o, 1080));
    }
    CHECK(titlerender::cached(t, 92).empty() && gaugerender::cached(dial, 1080, r).empty());
    for (int px : {3, 4, 8, 12, 20, 31})
        for (double x : {0.13, 0.4, 0.77}) {
            QImage img(px * 30, px * 2, QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::transparent);
            QPainter p(&img);
            QFont f(QStringLiteral("Sans Serif"));
            f.setPixelSize(px);
            for (bool bold : {false, true}) {
                f.setBold(bold);
                p.setFont(f);
                p.drawText(QPointF(x, px * 1.3),
                           QStringLiteral("Col du Galibier 2642 m 0123456789 ft"));
            }
        }

    const titlerender::Picture title2 = titlerender::render(t, 92);
    const titlerender::Picture small2 = titlerender::render(t, 40);
    const gaugerender::Picture gauge2 = gaugerender::render(dial, 1080, r);
    CHECK(title2.rgba != title1.rgba && *title2.rgba == *title1.rgba);
    CHECK(small2.rgba != small1.rgba && *small2.rgba == *small1.rgba);
    CHECK(gauge2.rgba != gauge1.rgba && *gauge2.rgba == *gauge1.rgba);
}

// A split recording's clip with parts gone: playback cuts it where its
// source has no file, each gap a missing segment of its own (keyed by the
// part's file, or a stand-in for one never found); export lists the parts
// within the clip's trim.
void testSourceGaps()
{
    Timeline t;
    const QString p1 = "/c/VID_019.insv", p2 = "/c/VID_020.insv";
    t.appendClip(p1, 10000, 30.0);
    t.appendClip(p1, 10000, 30.0);
    t.setSourceGaps({{p1, {{2000, 4000, QString()}, {6000, 10000, p2}}}});
    t.setClipTrimOut(t.clipAt(1).id, 1500); // short of the gaps

    PlaybackController::Segment whole;
    whole.sourcePath = p1;
    whole.inMs = 1000;
    whole.outMs = 8000;
    whole.sourceDurationMs = 10000;
    const QList<PlaybackController::Segment> cut =
        PlaybackController::cutAtGaps(whole, t.clipAt(0).sourceGaps);
    CHECK(cut.size() == 4);
    if (cut.size() == 4) {
        CHECK(cut[0].sourcePath == p1 && !cut[0].missing && cut[0].inMs == 1000 &&
              cut[0].outMs == 2000);
        CHECK(cut[1].sourcePath == PlaybackController::gapKey(p1, 2000) && cut[1].missing &&
              cut[1].inMs == 2000 && cut[1].outMs == 4000);
        CHECK(cut[2].sourcePath == p1 && !cut[2].missing && cut[2].inMs == 4000 &&
              cut[2].outMs == 6000);
        CHECK(cut[3].sourcePath == p2 && cut[3].missing && cut[3].inMs == 6000 &&
              cut[3].outMs == 8000 && cut[3].sourceDurationMs == 10000);
    }
    whole.inMs = 4500;
    whole.outMs = 5500; // between the gaps: as it was
    const QList<PlaybackController::Segment> inside =
        PlaybackController::cutAtGaps(whole, t.clipAt(0).sourceGaps);
    CHECK(inside.size() == 1 && inside[0].sourcePath == p1 && !inside[0].missing);

    // Export: clip 1's trim reaches both gaps, clip 2's neither.
    const QList<renderjobs::MissingSource> missing =
        renderjobs::missingSources(t, renderjobs::MissingFor::Export);
    CHECK(missing.size() == 2);
    if (missing.size() == 2) {
        CHECK(missing[0].path == p1 &&
              missing[0].places == QStringList{"clip 1, a file of its recording that isn't there"});
        CHECK(missing[1].path == p2 && missing[1].places == QStringList{"clip 1"});
        CHECK(missing[0].part && missing[1].part);
    }
    // Only parts gone: put back, not Locate file…; a whole file gone too: both.
    const QString advice = renderjobs::missingMediaAdvice(t, renderjobs::MissingFor::Export);
    CHECK(!advice.contains("Locate file") && advice.contains("folder with the others") &&
          advice.contains("trim or split"));
    t.appendClip("/c/other.insv", 5000, 30.0);
    t.setSourcesMissing({{"/c/other.insv", true}});
    const QString both = renderjobs::missingMediaAdvice(t, renderjobs::MissingFor::Export);
    CHECK(both.contains("Locate file") && both.contains("folder with the others") &&
          both.contains("remove its clips"));
    CHECK(renderjobs::missingMediaAdvice(t, renderjobs::MissingFor::Timeline).count("Or ") == 0);

    // At a speed the pieces' spans don't round alike: they still add up to
    // the clip's, and each maps source time as the whole clip does.
    whole.inMs = 1001; // pieces of 999 / 2000 / 2000 / 2000 ms: 4665 on their own, 4667 in all
    whole.outMs = 8001;
    whole.speed = 1.5;
    const QList<PlaybackController::Segment> fast =
        PlaybackController::cutAtGaps(whole, t.clipAt(0).sourceGaps);
    qint64 sum = 0;
    for (const PlaybackController::Segment &s : fast) {
        CHECK(s.localAtSourceMs(s.inMs) == 0);
        const qint64 clipLocal = whole.localAtSourceMs(s.inMs); // where it starts in the clip
        for (qint64 src : {s.inMs, s.inMs + 7, s.outMs - 1})
            CHECK(clipLocal + s.localAtSourceMs(src) == whole.localAtSourceMs(src));
        for (qint64 local : {qint64(0), qint64(5), s.timelineSpanMs() - 1})
            CHECK(s.sourceAtLocalMs(local) == whole.sourceAtLocalMs(clipLocal + local));
        sum += s.timelineSpanMs();
    }
    CHECK(fast.size() == 4 && sum == whole.timelineSpanMs());
}

// An export's titles and gauges are made on the GUI thread with their
// files' GPS and motion still to come (FieldSources::late): making them
// doesn't wait; the thread that renders waits, can stop and wait again, and
// then draws what titles and gauges made with the readings up front draw --
// the route too, though it's worked out from the whole timeline's GPS.
void testLateReadings()
{
    Timeline t;
    const int a = t.appendClip("/c/a.insv", 20000, 30.0);
    t.appendClip("/c/b.insv", 20000, 30.0);
    t.setClipTrimIn(a, 2000);
    t.setClipTrimOut(a, 10000); // 0..8 s; b without GPS 8..28 s
    const int v = t.addTrack(Track::Kind::Video, "Overlays");
    title::Style text;
    text.text = "{speed} {lean}";
    t.addTitleClip(v, 0, text, 12000);
    for (const gauge::Kind kind : {gauge::Kind::Dial, gauge::Kind::Lean, gauge::Kind::Route}) {
        gauge::Style style;
        style.kind = kind;
        const gauge::Range r = gauge::defaultRange(kind, style.reads, style.units);
        style.min = r.min;
        style.max = r.max;
        t.addGaugeClip(t.addTrack(Track::Kind::Video, "Gauge"), 0, style, 12000);
    }
    const auto gps = movingTelemetry();
    const auto motion = std::make_shared<const MotionTelemetry>(rampMotion(20));
    const PrivacyBlur privacy;

    renderjobs::FieldSources upFront;
    upFront.gps.insert("/c/a.insv", gps);
    upFront.motion.insert("/c/a.insv", motion);
    const auto expected = renderjobs::insetJobs(t, 1920, 1080, privacy, upFront);

    // a's read takes until `open`; b has nothing.
    std::atomic<bool> open{false};
    std::atomic<int> waits{0};
    renderjobs::FieldSources sources;
    sources.late = std::make_shared<title::LateReadings>();
    sources.late->add("/c/a.insv",
                      [&](const title::LateReadings::Progress &progress)
                          -> std::optional<title::LateReadings::Readings> {
                          ++waits;
                          for (double f = 0.0; !open; f = std::min(1.0, f + 0.01)) {
                              if (progress && !progress(f))
                                  return std::nullopt;
                              std::this_thread::sleep_for(std::chrono::milliseconds(1));
                          }
                          return title::LateReadings::Readings{gps, motion};
                      });
    sources.late->add(
        "/c/b.insv",
        [&](const title::LateReadings::Progress &) -> std::optional<title::LateReadings::Readings> {
            ++waits;
            return title::LateReadings::Readings{};
        });
    const auto jobs = renderjobs::insetJobs(t, 1920, 1080, privacy, sources);
    CHECK(waits == 0 && jobs.size() == expected.size() && jobs.size() == 4);
    if (jobs.size() != expected.size())
        return;
    CHECK(!renderjobs::titleClock(t, sources).gpsAt(1000)); // not read yet: none

    // Stopped while a's read runs: nothing filled, waited for again later.
    std::atomic<bool> stop{false};
    QStringList labels;
    bool filled = true;
    std::thread render([&] {
        filled = ReframeExportController::readOverlayData(
            sources.late, stop, [&](const QString &label) { labels << label; });
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    stop = true;
    render.join();
    CHECK(!filled && waits == 1 && !labels.isEmpty());
    CHECK(!labels.isEmpty() && labels.front().contains("file 1 of 2"));
    CHECK(!sources.late->at(0).gps);
    stop = false;
    open = true;
    render = std::thread(
        [&] { filled = ReframeExportController::readOverlayData(sources.late, stop, {}); });
    render.join();
    CHECK(filled && waits == 3 && sources.late->at(0).gps == gps);

    for (size_t i = 0; i < jobs.size(); ++i) {
        CHECK(jobs[i].still && expected[i].still);
        if (!jobs[i].still || !expected[i].still)
            continue;
        for (qint64 ms : {0, 1500, 4000, 7999, 9000}) {
            const exportpipe::Still got = jobs[i].still->at(ms);
            const exportpipe::Still want = expected[i].still->at(ms);
            CHECK(got.width == want.width && got.height == want.height);
            CHECK(got.rgba && want.rgba && *got.rgba == *want.rgba);
        }
    }
}

// Cancel pressed before the export's thread has got to run(): the export
// ends as cancelled, and a file already at its path is left as it is.
void testCancelBeforeStart(const QString &dir)
{
    const QString path = QDir(dir).filePath("earlier.mp4");
    const QByteArray before("an earlier export");
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly) && f.write(before) == before.size());
    f.close();

    ReframeExportController::Request req;
    req.outPath = path;
    req.outWidth = 640;
    req.outHeight = 360;
    ReframeExportController::ClipJob job;
    job.clipPath = QDir(dir).filePath("gone.insv");
    job.trimOutMs = 1000;
    req.clips << job;

    ReframeExportController worker;
    int finished = 0;
    bool ok = true;
    QString message;
    QObject::connect(&worker, &ReframeExportController::finished,
                     [&](bool o, const QString &m, const QString &, const QString &) {
                         ++finished;
                         ok = o;
                         message = m;
                     });
    worker.cancel();
    worker.run(req);
    CHECK(finished == 1 && !ok);
    CHECK(message.isEmpty()); // cancelled, not failed
    CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == before);
}

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv); // fonts, for the titles
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    testMix();
    testMissingSources();
    testSourceGaps();
    testOverlays();
    testManyOverlays();
    testManyTitles();
    testTitles();
    testTitleMotion();
    testTypeOn();
    testTypeOnFeedVsExport();
    testClockFields();
    testSourceTimeMap();
    testClock();
    testClockFeedVsExport();
    testGpsFields();
    testGpsClock();
    testGpsFeedVsExport();
    testMotionClock();
    testTelemetryCache();
    testTelemetryCacheTracks();
    testStabilizerCache();
    if (argc > 1)
        testTracksOnRealClips(argv[1]);
    testGaugeReadings();
    testOverlayTextRepeats();
    testMotionFields();
    testMotionGaugeReadings();
    testRoute();
    testRouteAhead();
    testGaugeSource();
    testMotionGaugesFeedVsExport();
    testLateReadings();
    testGaugeFeedVsExport();
    testTransitions();
    testLayerOverMainClip();
    testLayerRefusedFrames();
    testLayerFailedReads();
    testLayerCancelWhileWaiting();
    testClipJob(tmp.path());
    testCancelBeforeStart(tmp.path());
    testSuggestedPaths(tmp.path());
    testProjectFileAt(tmp.path());
    if (g_failures == 0)
        std::printf("render_jobs_test: all checks passed\n");
    else
        std::printf("render_jobs_test: %d check(s) failed\n", g_failures);
    return g_failures;
}
