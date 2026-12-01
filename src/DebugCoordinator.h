// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// DebugCoordinator — the debugger's hands on the machine.
//
// Three layers, on purpose:
//
//   DebugSession.h      what the debugger DECIDES (pure, no machine)
//   DebugCoordinator    what it DOES to the CPU, the memory and the rewind
//                       timeline to carry a decision out          <- this file
//   EmulationController  three one-line entry points
//
// It used to live inside EmulationController.cpp, which is the file every
// feature wants to grow: the controller's job is the thread, the locks and the
// pacing, not the anatomy of a Step Back. Same split as POM2's
// `DebugCoordinator` (same author).
//
// A friend of the controller rather than a client of its public face: carrying
// out a step needs the cycle counter, the rewind buffer and the counted-run
// path, and exporting those would widen a facade that is ratcheted NOT to grow.
// Header-only and included by EmulationController.cpp alone, so every binary
// that links the controller has it with no second source list to keep in step.
//
// Threading: every method REQUIRES the caller to follow the controller's own
// rules — `command()` takes `stateMutex` itself; `stoppedAfterSlice()` and the
// CPU hook run on the emulation thread with it already held.

#ifndef POM1_DEBUG_COORDINATOR_H
#define POM1_DEBUG_COORDINATOR_H

#include "CassetteDevice.h"
#include "DebugSession.h"
// EmulationController.h is NOT included here: this header is included by
// EmulationController.cpp, after it, and by nothing else.
#include "Logger.h"
#include "StepBack.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace pom1 {

class DebugCoordinator {
public:
    explicit DebugCoordinator(EmulationController& controller) : e_(controller) {}

    /// One structured command (EmulationController::debugCommand).
    void command(const debug::Command& command)
    {
        using Action = debug::Session::Action;
        const bool resumes = debug::resumes(command.verb);
        if (resumes || command.verb == debug::Verb::StepBack) e_.stopCpu();
        bool run = false;
        {
            std::lock_guard<PriorityMutex> lock(e_.stateMutex);
            const auto peek = peeker();
            if (resumes) e_.memory->clearWatchTrip();
            switch (session_.apply(command, regs(), peek(e_.cpu->getProgramCounter()), peek)) {
            case Action::Run:  run = true; break;
            case Action::SetPc:
                if (!e_.runRequested.load()) e_.cpu->setProgramCounter(command.bp.address);
                break;
            case Action::SingleStep:
                e_.cpu->step();
                e_.emulatedCycles_ += static_cast<uint64_t>(e_.cpu->getLastInstructionCycles());
                break;
            case Action::StepBack: stepBack(); break;
            case Action::None: break;
            }
            syncCpu();
            e_.publisher.publish(*e_.memory, *e_.cpu, e_.runRequested.load());
        }
        if (run && e_.deterministic_) {
            // No thread will run it: finish the step here, bounded.
            std::lock_guard<PriorityMutex> lock(e_.stateMutex);
            e_.cpu->start();
            for (uint64_t done = 0; done < 5'000'000 && !stoppedAfterSlice();) {
                const int actual = e_.runCpuCounted(kSliceCycles);
                if (actual <= 0) { stoppedAfterSlice(); break; }
                done += static_cast<uint64_t>(actual);
            }
            session_.cancelTransient();
            e_.publisher.publish(*e_.memory, *e_.cpu, e_.runRequested.load());
        } else if (run) {
            e_.startCpu();
        }
    }

    /// After a slice (stateMutex held): did the machine stop itself? A
    /// watchpoint that carries a value condition stops only when the byte there
    /// equals it — decided here, so the frozen Memory facade learns nothing new.
    bool stoppedAfterSlice()
    {
        Memory& memory = *e_.memory;
        const bool watchStops = memory.isWatchpointTripped() &&
            session_.watchStops(memory.watchHit().address,
                                memory.getMemoryPointer()[memory.watchHit().address]);
        if (memory.isWatchpointTripped() && !watchStops) memory.clearWatchTrip();
        if (!e_.cpu->isBreakpointTripped() && !watchStops) return false;
        if (watchStops) {
            session_.cancelTransient();                 // a step in flight ends here
            char line[64];
            std::snprintf(line, sizeof line, "watchpoint hit: %s $%04X at PC $%04X",
                          memory.watchHit().write ? "write" : "read",
                          static_cast<unsigned>(memory.watchHit().address),
                          static_cast<unsigned>(e_.cpu->getProgramCounter()));
            log().warn("CPU", line);
        }
        syncCpu();
        return true;
    }

    /// A Stop, a reset, a load: a Step Over / Out in flight ends with the machine.
    void cancelTransient() { session_.cancelTransient(); }

    debug::State state() const { return session_.state(); }
    void report(debug::Report& out) { session_.fill(out); }

private:
    debug::Regs regs() const
    {
        const M6502& cpu = *e_.cpu;
        return {cpu.getProgramCounter(), cpu.getAccumulator(), cpu.getXRegister(),
                cpu.getYRegister(), cpu.getStackPointer(), cpu.getStatusRegister()};
    }

    // Code and stack are peeked through the flat 64 KB image, which has no side
    // effects. Every card that serves executable ROM mirrors it there (CFFA1:
    // Memory::loadCFFA1Rom), so what the debugger reads is what the CPU fetches.
    struct Peek {
        const uint8_t* ram;
        uint8_t operator()(uint16_t a) const { return ram[a]; }
    };
    Peek peeker() const { return Peek{e_.memory->getMemoryPointer()}; }

    static bool hook(void* self, uint16_t, int lastCycles, bool interruptEntered)
    {
        auto& d = *static_cast<DebugCoordinator*>(self);
        return d.session_.offer(d.regs(), lastCycles, interruptEntered, d.peeker());
    }

    /// The CPU carries the hook and the heat counters only while they are armed.
    void syncCpu()
    {
        e_.cpu->setDebugHook(session_.armed() ? &DebugCoordinator::hook : nullptr, this);
        e_.cpu->setHeatCounters(session_.heatCounters());
    }

    // One instruction backwards (StepBack.h): restore the latest rewind frame
    // before "now", replay to count the instructions up to now, restore again
    // and stop one short. REQUIRES stateMutex held and the CPU stopped. A
    // refusal, or a replay that does not land back on "now", leaves the machine
    // where it was.
    void stepBack()
    {
        using RewindLock = std::lock_guard<RankedMutex<LockRank::Rewind>>;
        const uint64_t now = e_.emulatedCycles_;
        std::size_t pos = 0;
        TimelineStamp stamp;
        debug::StepBackInputs in;
        {
            RewindLock rlock(e_.rewindMutex);
            for (std::size_t i = e_.rewindBuffer.frameCount(); i-- > 0 && !in.frameBeforeNow;)
                if (e_.rewindBuffer.stampAt(i).cycles < now) {
                    pos = i; stamp = e_.rewindBuffer.stampAt(i); in.frameBeforeNow = true;
                }
        }
        in.rewindRecording = e_.rewindEnabled_.load();
        in.keysSinceFrame  = in.frameBeforeNow && stamp.keys != e_.keysDelivered_;
        in.movieActive     = e_.movie_.state() != movie::Session::State::Idle;
        in.tapeMoving      = e_.memory->getCassetteDevice().isPlaybackActive();
        in.telemetryArmed  = e_.memory->isTelemetryEnabled();
        in.cards           = e_.memory->enabledCards();
        if (const char* why = debug::stepBackRefusal(in)) { session_.setNote(why); return; }

        const std::vector<uint8_t> present = e_.memory->saveSnapshotToBuffer(e_.cpu.get());
        const uint64_t presentKeys = e_.keysDelivered_;
        // Replay `frame -> now`. True when it ended exactly on `now`.
        const auto replay = [&](bool stopArmed, uint64_t stopAt) {
            e_.rewindRestoreFrame(pos);
            session_.beginReplay(stopArmed, stopAt);
            e_.cpu->setDebugHook(&DebugCoordinator::hook, this);
            e_.cpu->start();
            while (e_.emulatedCycles_ < now && !e_.cpu->isBreakpointTripped()) {
                e_.memory->clearWatchTrip();       // a watchpoint must not stop a replay
                const uint64_t left = now - e_.emulatedCycles_;
                if (e_.runCpuCounted(static_cast<int>(std::min<uint64_t>(
                        left, static_cast<uint64_t>(kSliceCycles)))) <= 0)
                    break;
            }
            e_.memory->clearWatchTrip();
            return e_.emulatedCycles_ == now;
        };
        const bool landed = replay(false, 0);
        const uint64_t instructions = session_.endReplay();
        if (landed && instructions > 0) {
            replay(true, instructions - 1);
            session_.endReplay();
            // The frames after `pos` describe a future this machine no longer has.
            e_.rewindGeneration_.fetch_add(1);
            RewindLock rlock(e_.rewindMutex);
            e_.rewindBuffer.truncateAfter(pos);
            e_.publishRewindStatusLocked();
            return;
        }
        std::string err;
        e_.memory->loadSnapshotFromBuffer(present, err, e_.cpu.get());
        e_.emulatedCycles_ = now;
        e_.keysDelivered_ = presentKeys;
        session_.setNote("Step Back: the replay did not reproduce this instant - nothing was changed");
    }

    // A synchronous step or a replay runs in slices of this many cycles: short
    // enough that a stop is noticed promptly, long enough to cost nothing.
    static constexpr int kSliceCycles = 6000;

    EmulationController& e_;
    debug::Session session_;
};

} // namespace pom1

#endif // POM1_DEBUG_COORDINATOR_H
