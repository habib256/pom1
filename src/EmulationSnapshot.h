// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// EmulationSnapshot — immutable picture of the emulator state, sized for
// lock-free reads by the UI thread. Populated by SnapshotPublisher under
// EmulationController::stateMutex and copied out under its internal
// snapshotMutex. Kept in its own header so SnapshotPublisher and
// EmulationController can share the type without creating an include cycle.

#ifndef EMULATIONSNAPSHOT_H
#define EMULATIONSNAPSHOT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "CardTypes.h"        // pom1::CardSet — the attached topology
#include "Gen2FieldRing.h"
#include "Gen2VideoScanner.h"
#include "M6502.h"
#include "SID.h"
#include "TMS9918.h"
#include "WiFiModem.h"
#include "TerminalCard.h"
#include "TelemetryPort.h"
#include "A1IO_RTC.h"
#include "JukeBox.h"
#include "CodeTank.h"
#include "PR40Printer.h"
#include "GT6144.h"

struct EmulationSnapshot
{
    std::vector<uint8_t> memory = std::vector<uint8_t>(0x10000, 0);
    uint16_t programCounter = 0;
    uint8_t accumulator = 0;
    uint8_t xRegister = 0;
    uint8_t yRegister = 0;
    uint8_t stackPointer = 0;
    uint8_t statusRegister = 0;
    uint64_t emulatedCycles = 0;     // every cycle the CPU has run (the debugger's stopwatch)
    bool cpuRunning = false;
    bool keyReady = false;
    char lastKey = 0;
    bool writeInRom = false;
    int ramSizeKB = 0;
    bool oorStrictMode = false;
    uint64_t vdpDroppedWrites = 0;   // TMS9918 silicon-strict drops since last toggle/reset
    bool cassetteLoadedTape = false;
    bool cassetteRecordedTape = false;
    bool cassettePlaybackActive = false;
    bool cassettePlaybackArmed = false;
    bool cassetteRewinding = false;
    bool cassetteAudioAvailable = false;
    bool cassettePlaybackPaused = false;
    bool cassetteAudioStreamMode = false;
    double cassetteQueuedAudioSeconds = 0.0;
    double cassettePlaybackPositionSeconds = 0.0;
    double cassettePlaybackTotalSeconds = 0.0;
    size_t cassetteLoadedTransitionCount = 0;
    size_t cassetteRecordedTransitionCount = 0;
    float  cassetteVolume = 1.0f;
    std::string cassetteLoadedTapePath;
    std::string cassetteLoadInfo;
    TMS9918::Snapshot tms9918;
    // The attached topology, as ONE value. The per-card bools below predate it
    // and stay because peripherals hang their own sub-snapshot off them; this
    // is what the UI reads to know what is plugged (see
    // StagedCardConfiguration::effectiveCards).
    pom1::CardSet cards;
    bool sidEnabled = false;
    bool sidSpecialEditionEnabled = false;
    pom1::SID::ChipModel sidChipModel = pom1::SID::ChipModel::MOS6581;
    bool microSDEnabled = false;
    bool wifiModemEnabled = false;
    WiFiModem::Snapshot wifiModem;
    bool terminalCardEnabled = false;
    TerminalCard::Snapshot terminalCard;
    bool telemetryEnabled = false;
    TelemetryPort::Snapshot telemetry;
    bool a1ioRtcEnabled = false;
    A1IO_RTC::Snapshot a1ioRtc;
    bool jukeBoxEnabled = false;
    JukeBox::Snapshot jukeBox;
    bool codeTankEnabled = false;
    CodeTank::Snapshot codeTank;
    bool pr40Enabled = false;
    PR40Printer::Snapshot pr40;
    bool gt6144Enabled = false;
    GT6144::Snapshot gt6144;
    // Uncle Bernie GEN2 release card — beam-raced rendering inputs. The UI
    // feeds these to GraphicsCard::render(): the soft-switch state at the
    // start of the last completed video frame, the soft-switch flips
    // journaled during it (raster positions re-derived from emuCycle), and
    // the latch state now (fast path / fallback). Memory republishes the set
    // at each video-frame rollover, so re-rendering the same events at the
    // UI's own frame rate is safe.
    bool gen2Enabled = false;
    bool gen2FiftyHz = false;
    Gen2VideoScanner::DisplayState gen2DisplayState{};
    Gen2VideoScanner::DisplayState gen2FrameStartState{};
    std::vector<Gen2VideoScanner::Event> gen2VideoEvents;
    // Every field completed recently, oldest first (Gen2FieldRing.h): the GEN2
    // window shows one per refresh through a Gen2FieldPacer instead of whichever
    // happens to be the latest -- which is what made a fine scroll stagger.
    pom1::Gen2FieldRing gen2Fields;

    // Input movie (InputMovie.h): 0 idle, 1 recording, 2 playing; the verdict
    // of the last replay (0 none, 1 verified, 2 diverged); cycles elapsed in
    // the movie; keys recorded, or played so far and in total.
    uint8_t  movieState = 0;
    uint8_t  movieVerdict = 0;
    uint64_t movieCycles = 0;
    uint64_t movieLength = 0;
    uint32_t movieKeys = 0;
    uint32_t movieKeysPlayed = 0;
    // A recording was closed by the machine itself (a reset, a load…) and
    // waits for stopInputMovie() to collect it; and why, or where a replay
    // diverged (MovieCoordinator.h).
    bool        movieCutPending = false;
    std::string movieNote;
};

#endif // EMULATIONSNAPSHOT_H
