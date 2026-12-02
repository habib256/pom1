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

#include "A1IO_RTC.h"
#include "CFFA1.h"
#include "CassetteDevice.h"
#include "DebugSession.h"
// EmulationController.h is NOT included here: this header is included by
// EmulationController.cpp, after it, and by nothing else.
#include "Logger.h"
#include "MicroSD.h"
#include "PR40Printer.h"
#include "SID.h"
#include "StepBack.h"
#include "TerminalCard.h"
#include "WiFiModem.h"

#include <algorithm>
#include <array>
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
        if (resumes || command.verb == debug::Verb::StepBack || command.verb == debug::Verb::RunBack) e_.stopCpu();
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
            case Action::StepBack: stepBack(false); break;
            case Action::RunBack:  stepBack(true); break;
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

    /// Every use the program has made of the cards that talk to the host
    /// (StepBack.h). The IEC drive rides the microSD's VIA, so that count is its.
    uint64_t hostTouches() const
    {
        const Memory& m = *e_.memory;
        return m.getMicroSD().hostTouches() + m.getCFFA1().hostTouches() +
               m.getWiFiModem().hostTouches() + m.getTerminalCard().hostTouches() +
               m.getA1IO_RTC().hostTouches() + m.getPR40().hostTouches();
    }

    /// A key just reached the machine at `cycle` (stateMutex held). Step Back
    /// replays the recent ones at the cycle they arrived at.
    void noteKey(uint64_t cycle, char key)
    {
        keys_[keyHead_ % kKeyLog] = {cycle, key};
        ++keyHead_;
        if (keyCount_ < kKeyLog) ++keyCount_;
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

    /// The CPU carries the hook and the heat recording only while they are armed.
    void syncCpu()
    {
        e_.cpu->setDebugHook(session_.armed() ? &DebugCoordinator::hook : nullptr, this);
        e_.cpu->setHeat(session_.heat());
    }

    // One instruction backwards (StepBack.h): restore the latest rewind frame
    // before "now", replay to count the instructions up to now, restore again
    // and stop one short. REQUIRES stateMutex held and the CPU stopped. A
    // refusal, or a replay that does not land back on "now", leaves the machine
    // where it was.
    void stepBack(bool toBreakpoint)
    {
        using RewindLock = std::lock_guard<RankedMutex<LockRank::Rewind>>;
        const uint64_t now = e_.emulatedCycles_;
        std::size_t newest = 0;
        TimelineStamp stamp;
        debug::StepBackInputs in;
        const auto stampAt = [&](std::size_t i) {
            RewindLock rlock(e_.rewindMutex);
            return e_.rewindBuffer.stampAt(i);
        };
        {
            RewindLock rlock(e_.rewindMutex);
            for (std::size_t i = e_.rewindBuffer.frameCount(); i-- > 0 && !in.frameBeforeNow;)
                if (e_.rewindBuffer.stampAt(i).cycles < now) {
                    newest = i; stamp = e_.rewindBuffer.stampAt(i); in.frameBeforeNow = true;
                }
        }
        in.rewindRecording = e_.rewindEnabled_.load();
        const uint64_t presentKeys = e_.keysDelivered_;
        const uint64_t presentTouches = hostTouches();
        // Keys delivered since a frame are not in it: they are replayed, if
        // every one of them is still remembered.
        const auto keysSince = [&](const TimelineStamp& from, std::vector<Key>& keys) {
            const uint64_t typed = presentKeys - from.keys;
            keys.clear();
            if (typed > keyCount_) return false;
            for (uint64_t i = 0; i < typed; ++i) keys.push_back(keys_[(keyHead_ - typed + i) % kKeyLog]);
            return true;
        };
        std::vector<Key> keys;
        in.keysForgotten   = in.frameBeforeNow && !keysSince(stamp, keys);
        in.movieActive     = !e_.movies_->idle();
        in.tapeMoving      = e_.memory->getCassetteDevice().isPlaybackActive();
        in.telemetryArmed  = e_.memory->isTelemetryEnabled();
        in.hostCardUsed    = in.frameBeforeNow && stamp.hostTouches != presentTouches;
        if (const char* why = debug::stepBackRefusal(in)) { session_.setNote(why); return; }
        if (toBreakpoint && !session_.anyBreakpointEnabled()) {
            session_.setNote(debug::runBackNote(debug::RunBackEnd::NoBreakpoint));
            return;
        }

        const std::vector<uint8_t> present = e_.memory->saveSnapshotToBuffer(e_.cpu.get());
        // A replay is not the program running: nothing of it is heat (the
        // caller's syncCpu() hands the recording back).
        e_.cpu->setHeat(nullptr);
        // Replay `frame pos -> until`, typing each key at its cycle. True when
        // it ended exactly on `until`; `typedNow` is how many keys went in.
        std::size_t typedNow = 0;
        const auto type = [&](const Key& k) {
            e_.memory->setKeyPressed(k.key);
            ++e_.keysDelivered_;
            ++typedNow;
        };
        const debug::Stop reason = toBreakpoint ? debug::Stop::RunBack : debug::Stop::StepBack;
        const auto replay = [&](std::size_t pos, uint64_t until, bool stopArmed, uint64_t stopAt) {
            e_.rewindRestoreFrame(pos);
            typedNow = 0;
            session_.beginReplay(stopArmed, stopAt, toBreakpoint && !stopArmed, reason);
            e_.cpu->setDebugHook(&DebugCoordinator::hook, this);
            e_.cpu->start();
            while (e_.emulatedCycles_ < until && !e_.cpu->isBreakpointTripped()) {
                while (typedNow < keys.size() && keys[typedNow].cycle <= e_.emulatedCycles_)
                    type(keys[typedNow]);
                e_.memory->clearWatchTrip();       // a watchpoint must not stop a replay
                const uint64_t next = typedNow < keys.size() ? std::min(until, keys[typedNow].cycle) : until;
                const uint64_t left = next - e_.emulatedCycles_;
                if (e_.runCpuCounted(static_cast<int>(std::min<uint64_t>(
                        left, static_cast<uint64_t>(kSliceCycles)))) <= 0)
                    break;
            }
            if (!e_.cpu->isBreakpointTripped() && until == now)
                while (typedNow < keys.size()) type(keys[typedNow]);   // keys that arrived AT `now`
            e_.memory->clearWatchTrip();
            return e_.emulatedCycles_ == until;
        };
        // The A1-SID is clocked through the replay but not heard a second time.
        const bool sid = e_.memory->isSIDEnabled() || e_.memory->isSIDSpecialEditionEnabled();
        if (sid) e_.memory->getSID().setOutputDiscarded(true);
        struct Unmute {
            Memory& memory; bool on;
            ~Unmute() { if (on) memory.getSID().setOutputDiscarded(false); }
        } unmute{*e_.memory, sid};
        // The machine now stands before the instruction it was sent back to:
        // what was typed after that instant is typed again, and the frames
        // after `pos` describe a future this machine no longer has.
        const auto settle = [&](std::size_t pos) {
            for (std::size_t k = typedNow; k < keys.size(); ++k) e_.keyboard.queueKey(keys[k].key);
            keyHead_ -= keys.size() - typedNow;
            keyCount_ -= keys.size() - typedNow;
            e_.rewindGeneration_.fetch_add(1);
            RewindLock rlock(e_.rewindMutex);
            e_.rewindBuffer.truncateAfter(pos);
            e_.publishRewindStatusLocked();
        };
        const auto giveUp = [&](const char* why) {
            std::string err;
            e_.memory->loadSnapshotFromBuffer(present, err, e_.cpu.get());
            e_.emulatedCycles_ = now;
            e_.keysDelivered_ = presentKeys;
            session_.setNote(why);
        };

        if (!toBreakpoint) {
            const bool landed = replay(newest, now, false, 0);
            const uint64_t instructions = session_.endReplay();
            if (landed && instructions > 0) {
                replay(newest, now, true, instructions - 1);
                session_.endReplay();
                return settle(newest);
            }
            return giveUp("Step Back: the replay did not reproduce this instant - nothing was changed");
        }

        // Run Back: one stretch at a time, newest first. A stretch is searched
        // by re-executing it ONCE (to the next frame, not to now), so going far
        // back costs what running that far forward cost, not its square.
        debug::RunBackEnd end = debug::RunBackEnd::TimelineStart;
        uint64_t until = now;
        for (std::size_t pos = newest, searched = 0;; --pos, ++searched) {
            const TimelineStamp from = stampAt(pos);
            if (from.hostTouches != presentTouches) { end = debug::RunBackEnd::HostCardUsed; break; }
            if (!keysSince(from, keys)) { end = debug::RunBackEnd::KeysForgotten; break; }
            replay(pos, until, false, 0);
            uint64_t hit = 0;
            const bool found = session_.replayHit(hit);
            session_.endReplay();
            if (found) {
                replay(pos, until, true, hit);
                session_.endReplay();
                return settle(pos);
            }
            if (pos == 0) break;
            if (searched >= kRunBackFrames) { end = debug::RunBackEnd::TooFar; break; }
            until = from.cycles;
        }
        giveUp(debug::runBackNote(end));
    }

    // [F] 240 frames: a minute of the timeline at its four captures a second —
    // about what a person will wait for a search that found nothing.
    static constexpr std::size_t kRunBackFrames = 240;

    // A synchronous step or a replay runs in slices of this many cycles: short
    // enough that a stop is noticed promptly, long enough to cost nothing.
    static constexpr int kSliceCycles = 6000;

    // The last keys delivered, with the cycle each arrived at. [F] 64 is a
    // judgement: a rewind frame is at most a quarter of a second old.
    struct Key { uint64_t cycle = 0; char key = 0; };
    static constexpr std::size_t kKeyLog = 64;
    std::array<Key, kKeyLog> keys_{};
    std::size_t keyHead_ = 0, keyCount_ = 0;

    EmulationController& e_;
    debug::Session session_;
};

} // namespace pom1

#endif // POM1_DEBUG_COORDINATOR_H
