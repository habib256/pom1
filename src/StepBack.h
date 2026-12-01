// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// StepBack — when the debugger may run the machine BACKWARDS, pure.
//
// Step Back is not an inverse CPU: it restores the latest rewind frame before
// "now" and re-executes forward to the instruction before the current one. So
// everything the machine did since that frame HAPPENS AGAIN, and everything it
// read from outside is read again. That is only sound when the replayed stretch
// is deterministic and has no effect outside the machine:
//
//   * a card that talks to the host — sockets, files, the wall clock — would
//     send its bytes twice or read different ones. THE BARRIER: each such card
//     counts every use of its registers (`hostTouches()`), a rewind frame is
//     stamped with the total, and a stretch in which the total moved is not
//     replayed. A card that is plugged but was not used is no obstacle;
//   * keys typed since the frame are REPLAYED at the cycle they arrived at
//     (the coordinator remembers the last few); more than it remembers refuses;
//   * a movie owns the timeline while it records or plays;
//   * a moving tape is a stream whose position the snapshot does not carry.
//
// Each of those REFUSES the step, with the reason. A refusal changes nothing.
//
// [D] POM2 SessionDebugger @ v1.3.0 (same author) replays THROUGH host I/O by
// recording it. Refusing the stretch that contains any is the smaller, safer
// rule, and it never repeats a side effect.

#ifndef POM1_STEP_BACK_H
#define POM1_STEP_BACK_H


namespace pom1::debug {

struct StepBackInputs {
    bool    rewindRecording = false;   // the timeline is being captured
    bool    frameBeforeNow = false;    // a frame older than the current cycle exists
    bool    keysForgotten = false;     // keys typed since that frame, more than are remembered
    bool    movieActive = false;       // an input movie records or plays
    bool    tapeMoving = false;        // cassette playing or recording
    bool    telemetryArmed = false;    // the lock-step side channel
    bool    hostCardUsed = false;      // a host-facing card was used since that frame
};

/// nullptr = go. Otherwise why not, as a sentence for the status bar.
inline const char* stepBackRefusal(const StepBackInputs& in)
{
    if (!in.rewindRecording)
        return "Step Back needs the rewind timeline: enable it in the Rewind window";
    if (in.movieActive)   return "Step Back is off while an input movie records or plays";
    if (in.tapeMoving)    return "Step Back is off while the cassette is moving";
    if (in.telemetryArmed) return "Step Back is off while the telemetry side channel is armed";
    if (!in.frameBeforeNow) return "No rewind frame before this instruction yet: run a little first";
    if (in.hostCardUsed)
        return "The program used a card that talks to the host (microSD, CFFA1, IEC, Wi-Fi, "
               "Terminal Card, RTC or PR-40) since the last rewind frame: replaying it would repeat that";
    if (in.keysForgotten)   return "Too many keys were typed since the last rewind frame for Step Back to replay them";
    return nullptr;
}

} // namespace pom1::debug

#endif // POM1_STEP_BACK_H
