// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud

// SidRingLead — how full the A1-SID's sample ring is kept, and why. Pure.
//
// The ring sits between the emulation thread, which produces samples as it
// clocks the chip, and the OS audio callback, which pulls them. It had no
// target: its level was whatever history left there. Simulated over a 30 s
// listen (`sid_ring_lead`, the figures are in its header):
//
//   * with perfect clocks it hovered around one callback's worth, so any
//     hitch of the emulation thread was a hole in the sound;
//   * an audio device whose crystal runs 0.3 % fast drained it for good — a
//     short silence in almost every callback, the "crackle that never ends";
//   * one that runs 0.3 % slow filled it at 130 samples a second, towards the
//     370 ms the ring holds, then dropped samples.
//
// Three rules, one per side plus a bound:
//
//   PRIME   (consumer)  nothing is played until the ring holds the target
//           lead, and after it has run dry it primes again. A hitch is then
//           ONE gap, not a stutter of half-filled callbacks.
//   STEER   (producer)  the chip's render rate is nudged by at most
//           `kMaxCorrection` towards the target — 0.4 %, seven cents, below
//           what an ear places — so two crystals that disagree no longer walk
//           the ring to either end.
//   BOUND   (consumer)  a backlog past `kSnapLeads` leads (a long stall caught
//           up in one burst) is skipped down to the target: latency is never
//           more than that, where it used to reach the whole ring.
//
// [F] The lead (60 ms), the gain and the bound are judgement backed by that
//     simulation, not by a measurement on a real output. Settled by: the
//     underrun and overflow counters on a Raspberry Pi over a long listen.
#ifndef POM1_SID_RING_LEAD_H
#define POM1_SID_RING_LEAD_H

#include <cstddef>
#include <cstdint>

namespace pom1::sidlead {

/// The cushion the ring is steered to.
inline constexpr double kLeadSeconds = 0.060;
/// Largest relative change of the render rate (STEER).
inline constexpr double kMaxCorrection = 0.004;
/// Distance from the target, as a fraction of the lead, at which the
/// correction saturates. A quarter: a 0.3 % disagreement between two crystals
/// then settles a fifth of a lead away from the target, not three quarters.
inline constexpr double kFullCorrectionAt = 0.25;
/// Corrections are applied in steps of this size: the resampler is rebuilt on
/// a change, and a ring level that only wobbles must not rebuild it.
inline constexpr double kCorrectionStep = 0.0005;
/// Backlog, in leads, past which the consumer skips down to one lead (BOUND).
inline constexpr double kSnapLeads = 3.0;

constexpr std::size_t targetSamples(std::uint32_t hostRate)
{
    return static_cast<std::size_t>(kLeadSeconds * static_cast<double>(hostRate));
}

/// STEER: the factor to apply to the render rate for a (smoothed) ring level.
/// Above the target the chip renders FEWER samples per cycle, below it more;
/// proportional, saturating at ±kMaxCorrection when the level is
/// kFullCorrectionAt of a lead away, and quantised to kCorrectionStep.
/// Exactly 1.0 at the target.
constexpr double renderCorrection(double smoothedLevel, std::size_t target)
{
    if (target == 0) return 1.0;
    double error = (static_cast<double>(target) - smoothedLevel) /
                   (static_cast<double>(target) * kFullCorrectionAt);
    if (error > 1.0) error = 1.0;
    if (error < -1.0) error = -1.0;
    const double raw = error * kMaxCorrection;
    const double steps = raw / kCorrectionStep;
    const long long rounded = static_cast<long long>(steps >= 0.0 ? steps + 0.5 : steps - 0.5);
    return 1.0 + static_cast<double>(rounded) * kCorrectionStep;
}

/// PRIME: may the consumer start (or go on) playing?
constexpr bool primed(bool wasPrimed, std::size_t level, std::size_t target)
{
    return wasPrimed ? level > 0 : level >= target;
}

/// BOUND: samples the consumer must skip before playing, 0 when in range.
constexpr std::size_t samplesToSkip(std::size_t level, std::size_t target)
{
    const double limit = kSnapLeads * static_cast<double>(target);
    return static_cast<double>(level) > limit ? level - target : 0;
}

}  // namespace pom1::sidlead

#endif  // POM1_SID_RING_LEAD_H
