// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud

// AudioBufferLadder — the device-buffer ladder's STATE: when to climb a rung,
// what was learned, what a restart starts from. Ported from POM2's
// `src/AudioBufferLadder.h` (same author), with two POM1 differences:
//
//   * no PIN. POM1's explicit override is `--audio-latency` (a cushion in
//     milliseconds, not a rung), and `AudioDevice` simply never consults the
//     ladder when it was given one;
//   * a SETTLE period after every open. From POM2's `AudioWarmup.h` only its
//     idea is taken: start-up is when a host is least able to keep audio fed —
//     the window compiles shaders, uploads textures, loads ROMs — and a
//     start-up hiccup used to climb a rung that then stayed learned for good.
//     So the late callbacks of the first `kSettleSec` after an open (the
//     launch, a re-route, a climb) teach the ladder nothing.
//
// No device and no clock in here: `AudioDevice::maintain` feeds it the
// device's counters and applies the rung it answers. `audio_buffer_ladder`
// pins it.
//
// [F] `kSettleSec` is judgement, as POM2's warm-up constants are. Settled by: a
//     log of late callbacks over the first ten seconds on a Pi kiosk.

#ifndef POM1_AUDIO_BUFFER_LADDER_H
#define POM1_AUDIO_BUFFER_LADDER_H

#include "AudioBufferPolicy.h"

#include <algorithm>
#include <cstdint>

namespace pom1 {

class AudioBufferLadder
{
public:
    using Policy   = AudioBufferPolicy;
    using Platform = AudioBufferPolicy::Platform;

    /// Late callbacks in the first seconds after an open are not counted.
    static constexpr double kSettleSec = 3.0;

    /// A climb `poll` decided on, with what the log line says about it.
    struct Climb {
        std::uint32_t frames       = 0;   ///< 0 = stay
        std::uint64_t lateInWindow = 0;
        double        windowSec    = 0.0;
    };

    /// From the setting (`audio_buffer_learned`): the rung learned on an
    /// earlier run, when it is above the device's current one, so a Pi that
    /// climbed to 2048 frames yesterday does not crackle through the climb
    /// again today. 0 = nothing to apply. A value that is not a rung is stale
    /// and dropped.
    std::uint32_t restore(int learnedSetting, std::uint32_t currentFrames)
    {
        learned_ = static_cast<std::uint32_t>(std::max(0, learnedSetting));
        if (!Policy::isRung(learned_)) learned_ = 0;
        return learned_ > currentFrames ? learned_ : 0;
    }

    /// The device was opened (the launch, a new rung, a re-route): its late
    /// callbacks are not the old one's, and the first `kSettleSec` of the new
    /// one are start-up. The first poll after the settle opens a new window
    /// and takes the counter THEN as its baseline.
    void restartWindow(double nowSec)
    {
        windowStartSec_ = -1.0;
        settleUntilSec_ = nowSec + kSettleSec;
    }

    /// Once per UI frame. `lateNow` is the device's running count of late
    /// callbacks, `nowSec` any monotonic clock. Climbs one rung when the
    /// window saw `kLateToEscalate` of them; nothing while settling, or while
    /// no device is open.
    Climb poll(double nowSec, std::uint64_t lateNow, std::uint32_t currentFrames,
               bool available)
    {
        if (!available || nowSec < settleUntilSec_) return {};
        if (windowStartSec_ < 0.0 || nowSec - windowStartSec_ > Policy::kWindowSec) {
            windowStartSec_    = nowSec;
            lateAtWindowStart_ = lateNow;
            return {};
        }
        const std::uint64_t lateInWindow = lateNow - lateAtWindowStart_;
        const std::uint32_t next = Policy::escalatedPeriodFrames(currentFrames, lateInWindow);
        if (next == currentFrames) return {};
        return {next, lateInWindow, nowSec - windowStartSec_};
    }

    /// The device took `frames` (it re-opened there): from now on the start
    /// rung of a launch. Not done by `poll`, which only proposes — a rung that
    /// failed to open must not be remembered and tried again at every launch.
    void reached(std::uint32_t frames) { learned_ = std::max(learned_, frames); }

    std::uint32_t learned() const { return learned_; }

private:
    std::uint32_t learned_           = 0;   ///< highest rung the ladder reached
    std::uint64_t lateAtWindowStart_ = 0;
    double        windowStartSec_    = -1.0;
    double        settleUntilSec_    = 0.0;
};

} // namespace pom1

#endif // POM1_AUDIO_BUFFER_LADDER_H
