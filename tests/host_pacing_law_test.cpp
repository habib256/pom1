// host_pacing_law -- the speed setting speeds up the WHOLE universe, sound
// included: under pacing k a source turns one EMULATED second into 1/k HOST
// seconds of samples, so one host second always yields what the device pulls.
// src/HostPacing.h is the law; this pins it on the two sources that obey it,
// with no audio device and no clock.
//
// What it replaces: both sources converted at the crystal's fixed rate. At x2
// the cassette's live queue filled twice as fast as it drained and the pacing
// loop's brake held the machine at x1 (measured_cpu_rate_smoke counts the ACI
// edges of that), and the A1-SID overran its ring and dropped every other
// sample.

#include "CassetteDevice.h"
#include "CpuClock.h"
#include "HostPacing.h"
#include "SID.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

constexpr uint32_t kHostRate = 44100;

// Seconds of live audio the cassette queues for 0.2 EMULATED seconds of ACI
// edges, with the pacer's clock at `pacedHz`.
double cassetteQueuedFor(uint32_t pacedHz, int edgePeriodCycles)
{
    CassetteDevice deck;
    deck.setAudioAvailable(true);
    deck.setAudioOutputSampleRate(kHostRate);
    deck.setAciActive(true);
    deck.setLiveAudioTimebaseHz(pacedHz);
    const long emulated = POM1_CPU_CLOCK_HZ / 5;
    for (long total = 0; total < emulated; total += edgePeriodCycles) {
        deck.advanceCycles(edgePeriodCycles);
        deck.toggleOutput();
    }
    return deck.getQueuedAudioSeconds();
}

// Samples the A1-SID hands the device for one EMULATED second of a sustained
// note, under pacing k. The ring is drained as it fills, so nothing is dropped.
long sidSamplesPerEmulatedSecond(double k)
{
    pom1::SID sid(static_cast<int>(kHostRate));
    sid.setHostPacing(k);
    sid.writeRegister(24, 0x0F);   // volume
    sid.writeRegister(1, 0x1C);    // voice 1 frequency (high byte)
    sid.writeRegister(5, 0x00);    // attack 0, decay 0
    sid.writeRegister(6, 0xF0);    // sustain 15
    sid.writeRegister(4, 0x21);    // sawtooth, gate on
    std::vector<float> buf(4096);
    long produced = 0;
    auto drain = [&] {
        sid.fillAudioBuffer(buf.data(), static_cast<int>(buf.size()));
        for (float v : buf) if (v != 0.0f) ++produced;   // an empty ring reads exactly 0
    };
    constexpr int kChunk = 5000;   // ~5 ms: far under the ring's capacity
    for (long done = 0; done < POM1_CPU_CLOCK_HZ; done += kChunk) {
        sid.advanceCycles(kChunk);
        drain();
    }
    return produced;
}

bool near(double value, double expected, double tolerance)
{
    return std::fabs(value - expected) <= expected * tolerance;
}

}  // namespace

int main()
{
    using namespace pom1;

    // ── the law itself ────────────────────────────────────────────────────
    assert(hostPacing(2.0, 1.0) == 2.0);
    assert(hostPacing(0.0, 1.0) == 1.0 && hostPacing(1.0, 0.0) == 1.0);   // refuses nonsense
    assert(hostPacingForCyclesPerFrame(POM1_CPU_CYCLES_PER_FRAME_1X_60HZ,
                                       POM1_CPU_CYCLES_PER_FRAME_1X_60HZ) == 1.0);
    // --speed 17045 against the menu's x1: one clock, k is EXACTLY 1.
    assert(hostPacingForCyclesPerFrame(17045, POM1_CPU_CYCLES_PER_FRAME_1X_60HZ) == 1.0);
    assert(near(hostPacingForCyclesPerFrame(POM1_CPU_CYCLES_PER_FRAME_2X_60HZ,
                                            POM1_CPU_CYCLES_PER_FRAME_1X_60HZ), 2.0, 0.001));
    // MAX is uncapped: k is unknown there, so it stays 1.
    assert(hostPacingForCyclesPerFrame(kUncappedCyclesPerFrame,
                                       POM1_CPU_CYCLES_PER_FRAME_1X_60HZ) == 1.0);
    assert(pacedRenderRate(kHostRate, 1.0) == kHostRate);
    assert(pacedRenderRate(kHostRate, 2.0) == kHostRate / 2);
    assert(pacedRenderRate(kHostRate, 0.5) == kHostRate * 2);
    assert(pacedRenderRate(kHostRate, 0.0) == kHostRate);                 // refuses nonsense

    // ── the cassette's live audio ─────────────────────────────────────────
    // 0.2 emulated seconds is 0.2 host seconds at x1 and 0.1 at x2, whatever
    // the edge rate. At the crystal's rate x2 queued 0.2 s -- twice what the
    // device drains in the 0.1 s the run took.
    for (int period : {7, 700, 20000}) {
        const double at1x = cassetteQueuedFor(POM1_CPU_CLOCK_HZ, period);
        const double at2x = cassetteQueuedFor(2 * POM1_CPU_CLOCK_HZ, period);
        std::printf("  cassette, an edge every %5d cycles: x1 queues %.4f s, x2 %.4f s\n",
                    period, at1x, at2x);
        assert(near(at1x, 0.2, 0.03));
        assert(near(at2x, 0.1, 0.03));
    }

    // ── the A1-SID ────────────────────────────────────────────────────────
    const long sid1x = sidSamplesPerEmulatedSecond(1.0);
    const long sid2x = sidSamplesPerEmulatedSecond(2.0);
    const long sidHalf = sidSamplesPerEmulatedSecond(0.5);
    std::printf("  SID, one emulated second: x1 %ld samples, x2 %ld, x0.5 %ld\n",
                sid1x, sid2x, sidHalf);
    assert(near(static_cast<double>(sid1x), kHostRate, 0.02));
    assert(near(static_cast<double>(sid2x), kHostRate / 2.0, 0.02));
    assert(near(static_cast<double>(sidHalf), kHostRate * 2.0, 0.02));

    std::puts("host_pacing_law: OK");
    return 0;
}
