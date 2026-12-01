// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// HostPacing — the speed setting's factor k, and the law a sound source obeys
// under it. Ported from POM2's `src/HostPacing.h` (same author, same ruling:
// "at x2 it is the time of the WHOLE universe that speeds up").
//
// The speed setting (x1, x2, `--speed`, MAX) is HOST PACING: it changes how
// many emulated seconds pass per host second, nothing else, and the guest
// cannot tell. So what one hears under pacing k is the x1 machine played k
// times faster — a tape played fast: k times the tempo AND k times the pitch.
//
// One mechanism. A source renders in EMULATED time (the A1-SID is clocked by
// the Apple-1's own crystal, cycle by cycle) and k enters only where emulated
// time becomes host samples: rendering the emulated signal at a host rate of
// `hostRate / k` (`pacedRenderRate`) means one host second — k emulated
// seconds — yields exactly `hostRate` samples, which is what the device pulls.
//
// What this fixes — two sources, one cause.
//
//   * `SID.cpp` configured libresidfp for `POM1_CPU_CLOCK_HZ` → `hostRate`
//     whatever the speed: at x2 the emulation thread produced twice the samples
//     the device consumed, the 16 384-sample ring filled in ~370 ms, and from
//     then on the producer dropped the newest sample every other one.
//   * The cassette's live `$C0xx` audio was converted at the CRYSTAL's rate
//     too. The paced clock was handed to it on every slice
//     (`CassetteDevice::setLiveAudioTimebaseHz`) but only used behind a switch
//     nothing ever turned on. At x2 its queue filled twice as fast as the
//     device drained it, the pacing loop's audio-lead brake held the emulation
//     thread — and the machine ran at x1 for as long as the ACI made sound,
//     while the status bar went on reporting x2. Measured, not inferred:
//     `measured_cpu_rate_smoke` counts ACI edges.
//
// MAX is uncapped: k is unknown there (the host runs as fast as it can), so k
// stays 1 and each source drops what the host cannot play in time — its own
// backlog rule, exactly as before. Within 1 % of x1 the two clocks are ONE
// number (`--speed 17045` against the menu's 17 062), so k is exactly 1.0 and
// every source is bit for bit what it was.
//
// Pure: no device, no clock, no POM1 type — `host_pacing_law` reaches it
// without a machine.

#ifndef POM1_HOST_PACING_H
#define POM1_HOST_PACING_H

#include <cmath>
#include <cstdint>

namespace pom1 {

/// The speed menu's MAX sentinel, in cycles per frame (`--cpu-max`, the
/// toolbar's Max). Anything at or above it is uncapped, not paced.
inline constexpr int kUncappedCyclesPerFrame = 1000000;

/// k: emulated seconds per host second, from the paced clock and the machine
/// clock. 1.0 when either is unknown, and EXACTLY 1.0 when the two are one
/// number (x/x is 1 in IEEE arithmetic).
inline double hostPacing(double pacedHz, double machineHz)
{
    if (!(pacedHz > 0.0) || !(machineHz > 0.0) ||
        !std::isfinite(pacedHz) || !std::isfinite(machineHz)) return 1.0;
    return pacedHz / machineHz;
}

/// k for POM1's speed unit (cycles per frame, the value the speed menu and
/// `--speed` store). `cpf1x` is POM1_CPU_CYCLES_PER_FRAME_1X_60HZ; passed in
/// so this header stays free of POM1 includes. Uncapped (MAX) and anything
/// within 1 % of x1 give exactly 1.0.
inline double hostPacingForCyclesPerFrame(int cyclesPerFrame, int cpf1x)
{
    if (cyclesPerFrame <= 0 || cpf1x <= 0 || cyclesPerFrame >= kUncappedCyclesPerFrame)
        return 1.0;
    const double k = hostPacing(static_cast<double>(cyclesPerFrame),
                                static_cast<double>(cpf1x));
    return std::fabs(k - 1.0) < 0.01 ? 1.0 : k;
}

/// The host rate a source renders EMULATED time at so that one host second
/// plays k emulated seconds: `hostRate / k`. `hostRate` itself, bit for bit,
/// at k == 1. Clamped to [1, 2^31].
inline uint32_t pacedRenderRate(uint32_t hostRate, double k)
{
    if (k == 1.0 || !(k > 0.0) || !std::isfinite(k)) return hostRate;
    const double r = static_cast<double>(hostRate) / k;
    if (r < 1.0) return 1;
    if (r > 2147483648.0) return 2147483648u;
    return static_cast<uint32_t>(r + 0.5);
}

} // namespace pom1

#endif // POM1_HOST_PACING_H
