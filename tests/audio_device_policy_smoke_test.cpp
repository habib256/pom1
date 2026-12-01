// audio_device_policy_smoke -- the three pure policies behind
// AudioDevice::maintain: how big the device buffer is and when it grows
// (AudioBufferPolicy.h), what the ladder remembers (AudioBufferLadder.h), and
// when a lost output is re-opened (AudioDeviceWatch.h). No device, no clock.
#include "AudioBufferLadder.h"
#include "AudioBufferPolicy.h"
#include "AudioDeviceWatch.h"

#include <cassert>
#include <cstdio>

int main()
{
    using Policy = pom1::AudioBufferPolicy;
    using Platform = Policy::Platform;

    // ── the rungs ─────────────────────────────────────────────────────────
    static_assert(Policy::defaultPeriodFrames(Platform::Desktop) == 256, "what POM1 always opened with");
    static_assert(Policy::defaultPeriodFrames(Platform::LinuxArm) == 1024, "PipeWire's quantum");
    static_assert(Policy::isRung(256) && Policy::isRung(2048), "");
    static_assert(!Policy::isRung(300) && !Policy::isRung(128) && !Policy::isRung(4096), "");
    static_assert(Policy::nextPeriodFrames(256) == 512 && Policy::nextPeriodFrames(2048) == 2048, "");
    static_assert(Policy::startRung(Platform::Desktop, 1024) == 1024, "a learned rung is kept");
    static_assert(Policy::startRung(Platform::LinuxArm, 512) == 1024, "one below the default is stale");
    static_assert(Policy::startRung(Platform::Desktop, 300) == 256, "not a rung: dropped");
    // A callback is late when the gap exceeds the whole buffer (x1.25), and a
    // gap past a second is a suspended session, not an underrun.
    static_assert(!Policy::callbackIsLate(0.010, 256, 44100), "17 ms of buffer, 10 ms gap");
    static_assert(Policy::callbackIsLate(0.030, 256, 44100), "30 ms gap: it ran dry");
    static_assert(!Policy::callbackIsLate(1.5, 256, 44100), "a laptop lid");
    static_assert(Policy::escalatedPeriodFrames(256, 2) == 256, "two is not a pattern");
    static_assert(Policy::escalatedPeriodFrames(256, 3) == 512, "three is");
    volatile double gap = 0.030;   // and at run time
    assert(Policy::callbackIsLate(gap, 256, 44100));
    volatile unsigned late = 3;
    assert(Policy::escalatedPeriodFrames(256, late) == 512);

    // ── the ladder ────────────────────────────────────────────────────────
    {
        pom1::AudioBufferLadder ladder;
        assert(ladder.restore(1024, 256) == 1024);   // yesterday's rung, above today's
        assert(ladder.restore(256, 1024) == 0);      // nothing to raise
        assert(ladder.restore(300, 256) == 0 && ladder.learned() == 0);   // stale: dropped

        // Start-up hiccups teach nothing: the first seconds after an open are settle.
        ladder.restartWindow(0.0);
        assert(ladder.poll(1.0, 50, 256, true).frames == 0);
        assert(ladder.poll(pom1::AudioBufferLadder::kSettleSec + 0.1, 50, 256, true).frames == 0);   // opens the window
        // Two late callbacks in the window: nothing. A third: one rung.
        assert(ladder.poll(4.0, 52, 256, true).frames == 0);
        const auto climb = ladder.poll(5.0, 53, 256, true);
        assert(climb.frames == 512 && climb.lateInWindow == 3);
        // poll() only proposes; the rung is remembered once the device took it.
        assert(ladder.learned() == 0);
        ladder.reached(512);
        assert(ladder.learned() == 512);
        // No device: nothing to learn from.
        ladder.restartWindow(10.0);
        assert(ladder.poll(20.0, 99, 512, false).frames == 0);
        // The top rung stays the top rung.
        ladder.restartWindow(30.0);
        assert(ladder.poll(34.0, 100, 2048, true).frames == 0);
        assert(ladder.poll(35.0, 200, 2048, true).frames == 0);
    }

    // ── the watch ─────────────────────────────────────────────────────────
    {
        using Watch = pom1::AudioDeviceWatch;
        using Reason = Watch::Reason;
        Watch watch;
        Watch::Input in;
        in.hostMode = true;
        in.available = true;

        // Callbacks arrive: nothing to do.
        in.nowSec = 0.0; in.callbacks = 10;
        assert(watch.poll(in) == Reason::None);
        in.nowSec = 1.0; in.callbacks = 200;
        assert(watch.poll(in) == Reason::None);
        // They stop arriving: a stall, once kStallSec has passed.
        in.nowSec = 2.5;
        assert(watch.poll(in) == Reason::None);
        in.nowSec = 1.0 + Watch::kStallSec + 0.1;
        assert(watch.poll(in) == Reason::Stalled);

        // The re-open failed: retried with a back-off, not every frame.
        watch.reopened(false, in.nowSec);
        assert(watch.failures() == 1);
        in.available = false;
        in.nowSec += 0.5;
        assert(watch.poll(in) == Reason::None);
        in.nowSec += Watch::kRetryMinSec;
        assert(watch.poll(in) == Reason::Unavailable);
        watch.reopened(false, in.nowSec);
        const double second = in.nowSec;
        in.nowSec = second + Watch::kRetryMinSec + 0.1;     // the delay has doubled
        assert(watch.poll(in) == Reason::None);
        in.nowSec = second + 2.0 * Watch::kRetryMinSec + 0.1;
        assert(watch.poll(in) == Reason::Unavailable);

        // It came back: failures forgotten, and a fresh device counts from zero.
        watch.reopened(true, in.nowSec);
        assert(watch.failures() == 0);
        in.available = true; in.callbacks = 3;
        in.nowSec += Watch::kRetryMinSec + 0.1;
        assert(watch.poll(in) == Reason::None);

        // The backend says the device stopped and POM1 did not ask.
        in.stopped = true;
        in.nowSec += 0.1; in.callbacks = 4;
        assert(watch.poll(in) == Reason::Stopped);

        // An offline mixer is never re-opened.
        Watch offline;
        Watch::Input off;
        off.hostMode = false; off.nowSec = 100.0;
        assert(offline.poll(off) == Reason::None);
    }

    std::puts("audio_device_policy_smoke: OK");
    return 0;
}
