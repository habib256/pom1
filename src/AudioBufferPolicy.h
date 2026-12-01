// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud

// AudioBufferPolicy — how big the host audio device's buffer is, and when it
// grows. Ported from POM2's `src/AudioBufferPolicy.h` (same author).
//
// The sources already ride out a late PRODUCER: the A1-SID's ring holds
// ~370 ms, the cassette's pulse ring more. What they cannot ride out is a late
// CONSUMER — the host's audio thread not being scheduled before the device's
// buffer runs dry. That is a device underrun, audible as a crackle whatever
// the sources did, and the only lever against it is the size of that buffer.
//
// POM1 opened the device with 3 × 256 frames everywhere, and the one escape
// was `--audio-latency` — which a Raspberry Pi kiosk sets by hand
// (`packaging/raspberrypi`) precisely because that buffer underruns on every
// hitch there. So: a LADDER of period sizes, a platform-specific first rung,
// and a rule that climbs one rung when the device is caught underrunning. The
// device measures that itself, with no backend help, as a LATE CALLBACK — a gap
// between two data callbacks longer than the whole buffer, which can only mean
// the buffer emptied before the next request came (`callbackIsLate`). Three of
// those inside ten seconds climb a rung; the rung reached is remembered in
// `ini/ui.settings` so the next launch starts there. `--audio-latency` stays
// the explicit override: with it the device keeps the cushion it was asked
// for and the ladder never moves. The browser keeps its fixed 2048-frame
// ScriptProcessorNode (`AudioDevice.cpp`'s WASM path): it has no device to
// re-open.
//
// Pure functions, so `audio_buffer_policy` pins them with no device.
//
// [F] The rungs, the window and the threshold are POM2's judgement, not a
//     measurement on POM1. Settled by: a log of late callbacks on a Pi 4 / Pi 5
//     kiosk with and without the ladder.

#ifndef POM1_AUDIO_BUFFER_POLICY_H
#define POM1_AUDIO_BUFFER_POLICY_H

#include <cstdint>

namespace pom1 {

struct AudioBufferPolicy
{
    enum class Platform : std::uint8_t {
        Desktop,        ///< x86/ARM desktop and laptop: a real audio thread
        LinuxArm,       ///< Raspberry Pi and kin: PipeWire's 1024 quantum
    };

    /// Buffers per device: miniaudio's `periods`. Three is the usual
    /// triple-buffer, and what POM1 always opened with; the policy scales the
    /// PERIOD, not this.
    static constexpr std::uint32_t kPeriods = 3;

    /// The rungs: powers of two from 256 (5.3 ms at 48 kHz) to 2048 (43 ms).
    static constexpr std::uint32_t kMinPeriodFrames = 256;
    static constexpr std::uint32_t kMaxPeriodFrames = 2048;

    /// The first rung. A desktop starts at the 256 frames it always had; a
    /// Linux ARM board above PipeWire's 1024-frame quantum would be wasted
    /// below it.
    static constexpr std::uint32_t defaultPeriodFrames(Platform p)
    {
        return p == Platform::LinuxArm ? 1024 : 256;
    }

    /// A rung of the ladder: a power of two within the range.
    static constexpr bool isRung(std::uint32_t frames)
    {
        return frames >= kMinPeriodFrames && frames <= kMaxPeriodFrames &&
               (frames & (frames - 1)) == 0;
    }

    /// The rung a device opens on, from what an earlier run learned. A
    /// learned rung below the platform default is stale and dropped; one that
    /// is not a rung at all (a hand-edited file, an older ladder) too.
    static constexpr std::uint32_t startRung(Platform p, std::uint32_t learned)
    {
        const std::uint32_t def = defaultPeriodFrames(p);
        if (!isRung(learned)) return def;
        return learned > def ? learned : def;
    }

    /// The next rung up, or `current` at the top.
    static constexpr std::uint32_t nextPeriodFrames(std::uint32_t current)
    {
        const std::uint32_t next = current * 2;
        return next <= kMaxPeriodFrames ? next : current;
    }

    /// Seconds of audio the device holds at that period.
    static constexpr double bufferSeconds(std::uint32_t periodFrames,
                                          std::uint32_t sampleRate)
    {
        return sampleRate == 0
                   ? 0.0
                   : static_cast<double>(periodFrames) * kPeriods /
                         static_cast<double>(sampleRate);
    }

    /// A callback is LATE when the wall-clock gap since the previous one is
    /// longer than the whole buffer: the device cannot have had anything left
    /// to play, so the listener heard a hole. The factor absorbs the backends
    /// that ask in bursts (PulseAudio's `minreq`); anything past a second is a
    /// laptop lid or a suspended session, not an underrun worth a rung.
    static constexpr double kLateFactor    = 1.25;
    static constexpr double kLateGapMaxSec = 1.0;
    static constexpr bool callbackIsLate(double gapSec,
                                         std::uint32_t periodFrames,
                                         std::uint32_t sampleRate)
    {
        const double buffer = bufferSeconds(periodFrames, sampleRate);
        return buffer > 0.0 && gapSec > buffer * kLateFactor &&
               gapSec < kLateGapMaxSec;
    }

    /// The climb: `lateInWindow` late callbacks inside one window of
    /// `kWindowSec` move up one rung. Returns the new period, or `current`
    /// when nothing changes (too few, or already at the top).
    static constexpr double        kWindowSec      = 10.0;
    static constexpr std::uint32_t kLateToEscalate = 3;
    static constexpr std::uint32_t escalatedPeriodFrames(std::uint32_t current,
                                                         std::uint64_t lateInWindow)
    {
        if (lateInWindow < kLateToEscalate) return current;
        return nextPeriodFrames(current);
    }
};

} // namespace pom1

#endif // POM1_AUDIO_BUFFER_POLICY_H
