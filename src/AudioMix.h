// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// AudioMix — the master stage of the mix: volume, mute, clamp, meter.
//
// Ported from POM2's `src/AudioMix.h` (same author) and cut down to what an
// Apple-1 bus needs: POM2 mixes interleaved stereo with a per-source pan law;
// POM1 is MONO end to end (the SID, the ACI tape, the beeper preview), so the
// pan, the mono fold-down and the per-source meters are gone. What stays is the
// part a listener touches:
//
//   * a master GAIN in [0, 2] and a MUTE, resolved by the caller into one
//     target per buffer (`muted ? 0 : volume`);
//   * reached by a RAMP, never a step — muting or dragging the slider during a
//     sustained SID note stepped the whole mix by up to full scale at a buffer
//     boundary in POM2 (its bug hunt #19). 5 ms: instant to the hand,
//     inaudible to the ear;
//   * applied BEFORE the clamp, so a gain of 2 on a hot mix saturates at full
//     scale instead of wrapping, and the clamp is still the last word;
//   * a post-clamp PEAK with a short release (x0.85 per buffer), which is what
//     the OS actually plays — the toolbar's Sound meter.
//
// The first buffer PRIMES the ramp at the target: a session that starts muted
// starts silent, and one at 60 % does not fade in from zero.
//
// Pure, allocation-free, no lock: it runs on the OS audio thread inside
// `AudioDevice::mixSources`, after the sources are summed. `audio_mix_law`
// pins it with no device.

#ifndef POM1_AUDIO_MIX_H
#define POM1_AUDIO_MIX_H

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace pom1 {

/// What the master stage carries from one buffer to the next. One per bus.
/// `peak` is atomic because the UI thread reads it while the audio thread
/// writes it; the rest is audio-thread-only.
struct MixBusState {
    float masterGainRamp   = 0.0f;
    bool  masterGainPrimed = false;
    std::atomic<float> peak{0.0f};
};

inline constexpr float kMasterGainMax  = 2.0f;
inline constexpr float kMasterRampSec  = 0.005f;
inline constexpr float kPeakRelease    = 0.85f;

/// Clamp a user-supplied master volume into [0, kMasterGainMax]; NaN → 1.
inline float clampMasterVolume(float v)
{
    if (std::isnan(v)) return 1.0f;
    return std::max(0.0f, std::min(kMasterGainMax, v));
}

/// Apply the master gain (ramped toward `targetGain`), clamp to [-1, +1] and
/// update the post-clamp peak, in place over `frameCount` mono samples.
inline void applyMasterStage(float* output, int frameCount, float targetGain,
                             uint32_t sampleRate, MixBusState& st)
{
    if (!output || frameCount <= 0) return;
    const float target = clampMasterVolume(targetGain);
    const float step = 1.0f / (kMasterRampSec * static_cast<float>(sampleRate > 0 ? sampleRate : 44100));
    if (!st.masterGainPrimed) { st.masterGainRamp = target; st.masterGainPrimed = true; }
    float peak = 0.0f;
    for (int i = 0; i < frameCount; ++i) {
        if (st.masterGainRamp < target)
            st.masterGainRamp = std::min(target, st.masterGainRamp + step);
        else if (st.masterGainRamp > target)
            st.masterGainRamp = std::max(target, st.masterGainRamp - step);
        const float v = std::max(-1.0f, std::min(1.0f, output[i] * st.masterGainRamp));
        output[i] = v;
        const float a = std::fabs(v);
        if (a > peak) peak = a;
    }
    const float prev = st.peak.load(std::memory_order_relaxed);
    st.peak.store(peak > prev * kPeakRelease ? peak : prev * kPeakRelease,
                  std::memory_order_relaxed);
}

} // namespace pom1

#endif // POM1_AUDIO_MIX_H
