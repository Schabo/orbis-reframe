// SPDX-License-Identifier: MIT OR Apache-2.0
#pragma once

#include <orbis-core/audio/NoiseFilter.h>

#include <memory>

namespace orbiscore {

// "Wind reduction": wind noise reduction for any sound, engine or not (the
// motorcycle-specific one, which keeps an engine's harmonics, is
// WindReducer). A streaming STFT filter over interleaved float PCM, short
// enough for speech (2048 points, ~43 ms at 48 kHz). Two parts, one gain per
// bin from the channels' average, applied to every channel:
//  - a low cut (85 Hz, steep): most of a wind's energy is a rumble below any
//    voice. It is on all the time -- followed by how windy it is, it pumps
//    and lets the start of each gust through. Complete at the default
//    strength;
//  - gusts, up to ~1 kHz: wind swings within a fraction of a second where a
//    road, an engine or a room stays level. The floor between tones (a
//    minimum over ~+-70 Hz of the lightly smoothed power; a voice's or an
//    engine's harmonics stand above it) is compared with its own quietest
//    level of the last 1.5 s, and what it has gained since is taken out by
//    power subtraction -- only while the lowest bins, below any voice, are
//    well above their quiet level too, and the floor falls with frequency as
//    steeply as wind's does. Never by more than 24 dB x strength, 10 dB from
//    300 Hz up, where voices are.
// Steady sound above the low cut passes unchanged.
class GeneralWindReducer : public NoiseFilter {
public:
    static constexpr float kDefaultStrength = NoiseReduction::kDefaultStrength;

    GeneralWindReducer(int sampleRate, int channels);
    ~GeneralWindReducer() override;
    GeneralWindReducer(const GeneralWindReducer &) = delete;
    GeneralWindReducer &operator=(const GeneralWindReducer &) = delete;

    void setStrength(float strength) override;
    float strength() const { return m_strength; }
    void reset() override;
    void rewind() override;
    int latency() const override;
    // The quietest level of the last 1.5 s, and the smoothing before it.
    double warmupSeconds() const override { return 2.0; }
    void process(const float *in, float *out, int frames) override;

    // How much of a gust the last frame was, 0..1 (tests, diagnostics).
    float lastGust() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    float m_strength = kDefaultStrength;
};

} // namespace orbiscore
