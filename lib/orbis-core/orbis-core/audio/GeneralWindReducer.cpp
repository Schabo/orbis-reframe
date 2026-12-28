// SPDX-License-Identifier: MIT OR Apache-2.0
#include <orbis-core/audio/GeneralWindReducer.h>
#include <orbis-core/audio/StftStream.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace orbiscore {

namespace {

constexpr int kFft = 2048;     // 23 Hz bins, ~43 ms at 48 kHz
constexpr int kHop = kFft / 4; // StftStream: sqrt-Hann in and out, 75 % overlap
constexpr int kBins = kFft / 2 + 1;
// A frame reads input up to start + kFft and no further.
constexpr int kLatency = kFft;

// The values below were swept on speech mixed with nine motorcycle rides and
// with made-up gusts, and checked on rides and speakers left out of that.

// Low cut: 85 Hz takes 10 dB or more off a ride below 80 Hz and ~1 dB off a
// deep voice's lowest tones (80-130 Hz); 95 Hz takes 2 dB off them.
constexpr float kLowCutHz = 85.0f;
constexpr float kLowCutOrder = 6.0f;
constexpr float kLowCutMaxDb = 40.0f;

constexpr float kFitLoHz = 80.0f; // the floor's slope is fitted over these
constexpr float kFitHiHz = 1000.0f;
constexpr float kSlopeNone = 3.0f;   // dB/octave of fall: not wind ...
constexpr float kSlopeFull = 7.0f;   // ... and surely wind
constexpr float kGustHz = 60.0f;     // the bins that tell a gust: below any voice
constexpr float kGustFromDb = 4.0f;  // above their quiet level: not a gust yet ...
constexpr float kGustFullDb = 10.0f; // ... and fully one
// How far back the quietest level is looked for; what lasts longer is the
// scene. 3 s took 0.3 dB more off made-up gusts, but every seek reads this
// much sound first, spread through an 8K file.
constexpr float kQuietSeconds = 1.5f;
// Steady noise's quietest level sits this far (power) below its mean.
constexpr float kQuietBias = 1.5f;
constexpr float kFadeFromHz = 600.0f; // the gust cut fades out
constexpr float kFadeToHz = 1500.0f;  // ... to nothing here
constexpr float kVoiceFromHz = 300.0f;
constexpr float kMaxCutDb = 24.0f;      // at strength 1, below kVoiceFromHz
constexpr float kMaxVoiceCutDb = 10.0f; // ... and above it
constexpr float kOverSubtract = 2.0f;   // at strength 1
// The floor is a minimum over ~7 bins of a noisy power estimate, which sits
// below the noise's mean; this brings it back up (measured on steady
// coloured noise).
constexpr float kFloorBias = 3.0f;

float fade(float hz)
{
    if (hz <= kFadeFromHz)
        return 1.0f;
    if (hz >= kFadeToHz)
        return 0.0f;
    return 0.5f + 0.5f * std::cos(std::numbers::pi_v<float> * (hz - kFadeFromHz) /
                                  (kFadeToHz - kFadeFromHz));
}

float fromDb(float db) { return std::pow(10.0f, db / 20.0f); }

} // namespace

struct GeneralWindReducer::Impl {
    const int channels;
    const float binHz;
    const float frameSec;
    const int usedBins; // up to kFadeToHz: only the low cut's gain above
    const int minHalf;  // floor: minimum over +-minHalf bins (~70 Hz)
    const int gustBins; // bins 1..gustBins tell a gust

    StftStream stft;

    std::vector<float> power, powerSm, floorP, floorSm, rawGain, gainSm;
    std::vector<float> lowCutDb, gain;
    bool primed = false; // powerSm and floorSm have a first frame
    float slopeSm = 0.0f;
    float gust = 0.0f;

    // The last kQuietSeconds of smoothed levels, a ring of frames: per frame
    // the floor in each used bin, then the gust bins' sum. Kept whole rather
    // than as a running estimate, so what came before it leaves no trace and
    // a seek sounds like playing through.
    const int quietFrames;
    const int quietStride;
    std::vector<float> quietRing;
    int quietCount = 0, quietNext = 0;
    std::vector<float> quiet; // its minimum per column

    Impl(int r, int ch)
        : channels(std::max(1, ch))
        , binHz(static_cast<float>(r) / kFft)
        , frameSec(static_cast<float>(kHop) / static_cast<float>(r))
        , usedBins(std::min(kBins, static_cast<int>(kFadeToHz / binHz) + 2))
        , minHalf(std::max(1, static_cast<int>(std::lround(70.0f / binHz))))
        , gustBins(std::max(2, static_cast<int>(std::lround(kGustHz / binHz))))
        , stft(kFft, kLatency, channels)
        , quietFrames(std::max(1, static_cast<int>(std::lround(kQuietSeconds / frameSec))))
        , quietStride(usedBins + 1)
    {
        power.assign(usedBins, 0.0f);
        powerSm.assign(usedBins, 0.0f);
        floorP.assign(usedBins, 0.0f);
        floorSm.assign(quietStride, 0.0f);
        rawGain.assign(usedBins, 1.0f);
        gainSm.assign(usedBins, 1.0f);
        gain.assign(kBins, 1.0f);
        quiet.assign(quietStride, 0.0f);
        quietRing.assign(static_cast<size_t>(quietFrames) * quietStride, 0.0f);
        lowCutDb.resize(kBins);
        for (int k = 0; k < kBins; ++k) {
            const float hz = std::max(static_cast<float>(k), 0.5f) * binHz;
            const float db =
                -10.0f * std::log10(1.0f + std::pow(kLowCutHz / hz, 2.0f * kLowCutOrder));
            lowCutDb[k] = std::max(db, -kLowCutMaxDb);
        }
    }

    // Back to input frame 0, the quiet levels kept.
    void rewind()
    {
        stft.reset();
        std::fill(gainSm.begin(), gainSm.end(), 1.0f);
        primed = false;
        slopeSm = 0.0f;
        gust = 0.0f;
    }

    void reset()
    {
        rewind();
        quietCount = 0;
        quietNext = 0;
    }

    // The floor's slope in dB per octave: a weighted least-squares line over
    // kFitLoHz..kFitHiHz, each octave weighted alike.
    float floorSlope() const
    {
        double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
        const int k0 = std::max(1, static_cast<int>(std::ceil(kFitLoHz / binHz)));
        const int k1 = std::min(usedBins - 1, static_cast<int>(kFitHiHz / binHz));
        for (int k = k0; k <= k1; ++k) {
            const double f = k * binHz;
            const double w = 1.0 / f;
            const double x = std::log2(f);
            const double y = 10.0 * std::log10(floorP[k] + 1e-20);
            sw += w;
            sx += w * x;
            sy += w * y;
            sxx += w * x * x;
            sxy += w * x * y;
        }
        const double d = sw * sxx - sx * sx;
        if (sw <= 0 || std::fabs(d) < 1e-12)
            return 0.0f;
        return static_cast<float>((sw * sxy - sx * sy) / d);
    }

    void rememberLevels()
    {
        std::copy(floorSm.begin(), floorSm.end(),
                  quietRing.begin() + static_cast<ptrdiff_t>(quietNext) * quietStride);
        quietNext = (quietNext + 1) % quietFrames;
        quietCount = std::min(quietCount + 1, quietFrames);
        std::copy_n(quietRing.begin(), quietStride, quiet.begin());
        for (int i = 1; i < quietCount; ++i) {
            const float *row = quietRing.data() + static_cast<size_t>(i) * quietStride;
            for (int k = 0; k < quietStride; ++k)
                quiet[k] = std::min(quiet[k], row[k]);
        }
    }

    // The gains for the frame in stft.spectra(), which starts at `start`.
    const float *frameGains(int64_t start, float strength)
    {
        const auto &spec = stft.spectra();
        std::fill(power.begin(), power.end(), 0.0f);
        for (int c = 0; c < channels; ++c) {
            for (int k = 0; k < usedBins; ++k)
                power[k] += spec[c][k].re * spec[c][k].re + spec[c][k].im * spec[c][k].im;
        }

        const float smA = std::exp(-frameSec / 0.03f);   // power: ~30 ms
        const float levelA = std::exp(-frameSec / 0.1f); // levels compared over seconds
        const float slopeA = std::exp(-frameSec / 0.05f);
        const float atkA = std::exp(-frameSec / 0.01f); // gain: cut in ~10 ms
        const float relA = std::exp(-frameSec / 0.06f); // ... recover in ~60 ms
        for (int k = 0; k < usedBins; ++k) {
            const float p = power[k] / static_cast<float>(channels);
            powerSm[k] = primed ? smA * powerSm[k] + (1 - smA) * p : p;
        }

        // The floor between tones, and the gust bins' level.
        for (int k = 0; k < usedBins; ++k) {
            float m = powerSm[k];
            for (int j = std::max(0, k - minHalf); j <= std::min(usedBins - 1, k + minHalf); ++j)
                m = std::min(m, powerSm[j]);
            floorP[k] = m * kFloorBias;
            floorSm[k] = primed ? levelA * floorSm[k] + (1 - levelA) * floorP[k] : floorP[k];
        }
        float low = 0.0f;
        for (int k = 1; k <= gustBins; ++k)
            low += powerSm[k];
        floorSm[usedBins] = primed ? levelA * floorSm[usedBins] + (1 - levelA) * low : low;
        primed = true;
        // The frames before input frame 0 are part silence.
        if (start >= 0)
            rememberLevels();

        const float slope =
            std::clamp((-floorSlope() - kSlopeNone) / (kSlopeFull - kSlopeNone), 0.0f, 1.0f);
        slopeSm = slopeA * slopeSm + (1 - slopeA) * slope;
        gust = 0.0f;
        if (quietCount > 0) {
            const float over =
                10.0f * std::log10((low + 1e-20f) / (quiet[usedBins] + 1e-20f)) - kGustFromDb;
            gust = slopeSm * std::clamp(over / (kGustFullDb - kGustFromDb), 0.0f, 1.0f);
        }

        const float minLow = fromDb(-kMaxCutDb * strength);
        const float minVoice = fromDb(-kMaxVoiceCutDb * strength);
        for (int k = 0; k < usedBins; ++k) {
            const float hz = k * binHz;
            const float w = std::max(floorP[k] - kQuietBias * quiet[k], 0.0f) * gust * fade(hz);
            // Power subtraction; the gain on the amplitude is its root.
            const float g = 1.0f - kOverSubtract * strength * w / (powerSm[k] + 1e-20f);
            rawGain[k] =
                std::max(std::sqrt(std::max(g, 0.0f)), hz < kVoiceFromHz ? minLow : minVoice);
        }
        // Each bin gets the largest gain of itself and its neighbours: a
        // tone spreads over ~3 bins, and cutting its sides cuts the tone.
        // Then smoothed over time.
        for (int k = 0; k < usedBins; ++k) {
            const float l = rawGain[std::max(0, k - 1)];
            const float r = rawGain[std::min(usedBins - 1, k + 1)];
            const float g = std::max({l, rawGain[k], r});
            const float a = g < gainSm[k] ? atkA : relA;
            gainSm[k] = a * gainSm[k] + (1 - a) * g;
        }

        const float lowCut = std::min(strength / kDefaultStrength, 1.0f);
        for (int k = 0; k < kBins; ++k)
            gain[k] = (k < usedBins ? gainSm[k] : 1.0f) * fromDb(lowCutDb[k] * lowCut);
        return gain.data();
    }
};

GeneralWindReducer::GeneralWindReducer(int sampleRate, int channels)
    : m_impl(std::make_unique<Impl>(sampleRate, channels))
{
}

GeneralWindReducer::~GeneralWindReducer() = default;

void GeneralWindReducer::setStrength(float strength)
{
    m_strength = std::clamp(strength, 0.0f, 1.0f);
}

void GeneralWindReducer::reset() { m_impl->reset(); }

void GeneralWindReducer::rewind() { m_impl->rewind(); }

int GeneralWindReducer::latency() const { return kLatency; }

float GeneralWindReducer::lastGust() const { return m_impl->gust; }

void GeneralWindReducer::process(const float *in, float *out, int frames)
{
    StftStream &stft = m_impl->stft;
    if (!stft.ok()) { // no FFT (never seen): silence
        std::fill(out, out + static_cast<size_t>(frames) * m_impl->channels, 0.0f);
        return;
    }
    stft.input().push(in, frames);
    stft.run([&](int64_t start) { return m_impl->frameGains(start, m_strength); });
    stft.pop(out, frames);
}

} // namespace orbiscore
