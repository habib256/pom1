// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// StepBack — when the debugger may run the machine BACKWARDS, pure.
//
// Step Back is not an inverse CPU: it restores the latest rewind frame before
// "now" and re-executes forward to the instruction before the current one. So
// everything the machine did since that frame HAPPENS AGAIN, and everything it
// read from outside is read again. That is only sound when the replay is
// deterministic and has no effect outside the machine:
//
//   * a card that talks to the host — sockets, files, the wall clock — would
//     send its bytes twice or read different ones;
//   * keys typed since the frame are REPLAYED at the cycle they arrived at
//     (the coordinator remembers the last few); more than it remembers refuses;
//   * a movie owns the timeline while it records or plays;
//   * a moving tape is a stream whose position the snapshot does not carry.
//
// Each of those REFUSES the step, with the reason. A refusal changes nothing.
// What is not refused but is heard: the A1-SID plays the replayed stretch (up
// to a quarter of a second) once more.
//
// [D] POM2 SessionDebugger @ v1.3.0 (same author) places I/O barriers instead
// and replays through them. Refusing is the smaller, safer first step.

#ifndef POM1_STEP_BACK_H
#define POM1_STEP_BACK_H

#include "CardTypes.h"

namespace pom1::debug {

struct StepBackInputs {
    bool    rewindRecording = false;   // the timeline is being captured
    bool    frameBeforeNow = false;    // a frame older than the current cycle exists
    bool    keysForgotten = false;     // keys typed since that frame, more than are remembered
    bool    movieActive = false;       // an input movie records or plays
    bool    tapeMoving = false;        // cassette playing or recording
    bool    telemetryArmed = false;    // the lock-step side channel
    CardSet cards;                     // what is plugged
};

/// nullptr = go. Otherwise why not, as a sentence for the status bar.
inline const char* stepBackRefusal(const StepBackInputs& in)
{
    if (!in.rewindRecording)
        return "Step Back needs the rewind timeline: enable it in the Rewind window";
    if (in.movieActive)   return "Step Back is off while an input movie records or plays";
    if (in.tapeMoving)    return "Step Back is off while the cassette is moving";
    if (in.telemetryArmed) return "Step Back is off while the telemetry side channel is armed";
    struct Barrier { CardId card; const char* why; };
    static constexpr Barrier kBarriers[] = {
        {CardId::MicroSD,      "Step Back is off with the microSD card plugged: it would repeat file operations"},
        {CardId::Cffa1,        "Step Back is off with the CFFA1 plugged: it would repeat disk writes"},
        {CardId::Iec,          "Step Back is off with the IEC drive plugged: it would repeat disk operations"},
        {CardId::WifiModem,    "Step Back is off with the Wi-Fi modem plugged: it would send its bytes twice"},
        {CardId::TerminalCard, "Step Back is off with the Terminal Card plugged: it would send its bytes twice"},
        {CardId::A1IoRtc,      "Step Back is off with the A1-IO RTC plugged: it reads the host clock"},
        {CardId::Pr40,         "Step Back is off with the PR-40 plugged: it would print twice"},
    };
    for (const Barrier& b : kBarriers)
        if (in.cards.contains(b.card)) return b.why;
    if (!in.frameBeforeNow) return "No rewind frame before this instruction yet: run a little first";
    if (in.keysForgotten)   return "Too many keys were typed since the last rewind frame for Step Back to replay them";
    return nullptr;
}

} // namespace pom1::debug

#endif // POM1_STEP_BACK_H
