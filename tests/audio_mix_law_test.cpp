// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// audio_mix_law — the master stage (AudioMix.h): volume, mute, clamp, meter.
// Pure first, then through the real AudioDevice::mixSources with no OS device.

#include "AudioDevice.h"
#include "AudioMix.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

struct Constant : AudioSource {
    float level = 0.5f;
    void fillAudioBuffer(float* out, int n) override { for (int i = 0; i < n; ++i) out[i] = level; }
};

float maxStep(const std::vector<float>& v, float previous)
{
    float worst = 0.0f;
    for (const float s : v) { worst = std::max(worst, std::fabs(s - previous)); previous = s; }
    return worst;
}

} // namespace

int main()
{
    using namespace pom1;
    const uint32_t rate = 44100;

    // 1. Unity gain is the identity, and the first buffer starts AT the target.
    {
        MixBusState st;
        std::vector<float> b(256, 0.25f);
        applyMasterStage(b.data(), 256, 1.0f, rate, st);
        for (const float s : b) assert(s == 0.25f);
        assert(std::fabs(st.peak.load() - 0.25f) < 1e-6f);

        MixBusState muted;
        std::vector<float> m(256, 0.25f);
        applyMasterStage(m.data(), 256, 0.0f, rate, muted);
        for (const float s : m) assert(s == 0.0f && "a session that starts muted starts silent");
    }

    // 2. A mute is a RAMP: 5 ms from full scale to silence, no step.
    {
        MixBusState st;
        std::vector<float> b(512, 1.0f);
        applyMasterStage(b.data(), 512, 1.0f, rate, st);
        std::fill(b.begin(), b.end(), 1.0f);
        applyMasterStage(b.data(), 512, 0.0f, rate, st);
        const float step = maxStep(b, 1.0f);
        const int rampSamples = static_cast<int>(kMasterRampSec * static_cast<float>(rate));
        std::printf("[2] mute: worst sample-to-sample step %.4f, silent after %d samples\n",
                    static_cast<double>(step), rampSamples);
        assert(step < 0.01f && "muting full scale in one sample is a click");
        assert(b[static_cast<std::size_t>(rampSamples) + 2] == 0.0f);
        assert(b[10] > 0.9f);
    }

    // 3. Gain before the clamp: x2 on a hot mix saturates, never wraps.
    {
        MixBusState st;
        std::vector<float> b(64, 0.8f);
        applyMasterStage(b.data(), 64, 2.0f, rate, st);
        for (const float s : b) assert(s == 1.0f);
        assert(clampMasterVolume(5.0f) == kMasterGainMax && clampMasterVolume(-1.0f) == 0.0f);
        assert(clampMasterVolume(std::nanf("")) == 1.0f);
    }

    // 4. The peak releases instead of dropping to zero.
    {
        MixBusState st;
        std::vector<float> loud(64, 0.9f), quiet(64, 0.0f);
        applyMasterStage(loud.data(), 64, 1.0f, rate, st);
        applyMasterStage(quiet.data(), 64, 1.0f, rate, st);
        assert(std::fabs(st.peak.load() - 0.9f * kPeakRelease) < 1e-5f);
    }

    // 5. Through the device: mute silences every source, volume scales them.
    {
        AudioDevice device(/*initializeHardware=*/false);
        Constant source;
        device.addSource(&source);
        std::vector<float> out(2048);
        device.mixSources(out.data(), 2048);
        assert(out[2047] == 0.5f);
        device.setMasterVolume(0.5f);
        device.mixSources(out.data(), 2048);
        assert(std::fabs(out[2047] - 0.25f) < 1e-6f);
        device.setMasterMuted(true);
        device.mixSources(out.data(), 2048);
        assert(out[2047] == 0.0f && device.masterMuted());
        for (int i = 0; i < 40; ++i) device.mixSources(out.data(), 2048);   // the meter releases
        assert(device.outputPeak() < 0.01f);
        device.setMasterMuted(false);
        device.mixSources(out.data(), 2048);
        assert(std::fabs(out[2047] - 0.25f) < 1e-6f && "unmuting returns to the volume, not to 1");
        device.removeSource(&source);
    }

    std::printf("audio_mix_law: OK\n");
    return 0;
}
