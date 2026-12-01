// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// MovieCoordinator — the input movie's hands on the machine.
//
// InputMovie.h is the format and the state machine, pure. This is what the
// controller does with it: take the start snapshot, hash the machine at each
// checkpoint, stop a replay exactly where the next key or checkpoint is due,
// judge it — and, new, CLOSE a movie when the machine is changed under it.
//
// WHY THE CUT. A movie holds a start state, keys and resets. A snapshot load,
// a program load, a memory edit or a card change is none of those: the movie
// does not carry it, so a replay ran straight through where it happened and
// ended on a different machine — "DIVERGED", announced at the very end of the
// replay, with no word of where or why. Now the recording is closed at the
// last instant it still described (`machineChanged`), kept, and the reason is
// said. A replay hit by the same thing stops without a verdict: it was not
// wrong, it was interrupted.
//
// Like DebugCoordinator: a friend of the controller, header-only, included by
// EmulationController.cpp alone. Methods that are entry points take
// `stateMutex` themselves; the rest REQUIRE it held, as noted.

#ifndef POM1_MOVIE_COORDINATOR_H
#define POM1_MOVIE_COORDINATOR_H

#include "A1IO_RTC.h"
#include "InputMovie.h"
#include "Logger.h"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace pom1 {

class MovieCoordinator {
public:
    using Session = movie::Session;

    explicit MovieCoordinator(EmulationController& controller) : e_(controller) {}

    Session& session() { return session_; }
    bool idle() const { return session_.state() == Session::State::Idle; }
    bool playing() const { return session_.state() == Session::State::Playing; }
    bool recording() const { return session_.state() == Session::State::Recording; }

    // ── The CPU's path (stateMutex held) ─────────────────────────────────
    /// Before a run of `budget` cycles: a replay types the keys that are due
    /// and may only run as far as its next key, checkpoint or end.
    int beforeRun(int budget)
    {
        if (!playing()) return budget;
        if (!replayStep()) return budget;
        return static_cast<int>(std::min<uint64_t>(static_cast<uint64_t>(budget),
                                                   session_.cyclesToNextStop(e_.movieClock())));
    }
    /// After it: a replay compares and types again; a recording notes a
    /// checkpoint when one is due (here, at an instruction boundary).
    void afterRun()
    {
        if (playing()) replayStep();
        else if (session_.checkpointDue(e_.movieClock()))
            session_.recordCheckpoint(e_.movieClock(), stateHash());
    }

    /// The machine is about to be changed by something a movie does not carry
    /// (stateMutex held, BEFORE the change). `why` finishes the sentence
    /// "... because <why>".
    void machineChanged(const char* why)
    {
        if (recording()) {
            const movie::Movie m = session_.finishRecording(e_.movieClock(), stateHash());
            cut_ = movie::serialize(m);
            note_ = std::string("recording closed at cycle ") + std::to_string(m.endCycle) +
                    " (" + std::to_string(m.keys.size()) + " keys kept): " + why;
            log().warn("Movie", note_);
        } else if (playing()) {
            session_.abort();
            note_ = std::string("replay stopped: ") + why;
            log().warn("Movie", note_);
        } else {
            return;
        }
        publishStatus();
    }

    /// The RESET key is about to be pressed, through `vector` (stateMutex held,
    /// BEFORE it acts). A recording notes it: RESET is input, and the movie goes
    /// through it. Anything else is hit by it like by any other change.
    void resetPressed(uint16_t vector)
    {
        if (recording()) session_.recordReset(e_.movieClock(), vector);
        else machineChanged("a reset");
    }

    /// A hard reset is about to happen (stateMutex held, BEFORE it acts). A
    /// recording goes through it — see powerCycled(); a replay is interrupted,
    /// and so is a recording with no room left for the snapshot it costs
    /// (closed here, before the reset, so what is kept is a faithful movie).
    void beforePowerCycle()
    {
        // [F] 1 MB: several times the largest snapshot a machine makes today.
        if (!recording()) machineChanged("a hard reset");
        else if (!session_.roomFor(1u << 20)) machineChanged("a hard reset, and the movie is full");
    }

    /// The hard reset is done (stateMutex held, the machine complete: RAM
    /// reseeded, ROMs back, cards reset). A power cycle is not reproducible —
    /// its noise comes from the host — so the recording carries the machine it
    /// left, and the replay restores that on the same cycle.
    void powerCycled()
    {
        if (!recording()) return;
        session_.recordReset(e_.movieClock(), EmulationController::kDefaultResetVector,
                             e_.memory->saveSnapshotToBuffer(e_.cpu.get()));
        // The reset returned the RTC to the host clock: back on movie time.
        pinClock(session_.clockStart(), session_.elapsed(e_.movieClock()));
    }

    /// REQUIRES stateMutex. A rewind frame was just restored: the movie follows.
    void followRewind(const std::vector<uint8_t>& frame)
    {
        using R = Session::Rewind;
        switch (session_.rewindTo(e_.movieClock(), frame)) {
        case R::Followed:
            // The frame's snapshot unpinned the RTC: put it back on movie time.
            pinClock(session_.clockStart(), session_.elapsed(e_.movieClock()));
            break;
        case R::Restarted:
            log().warn("Movie", "rewound to before the recording started: the "
                                "recording restarts from this frame");
            break;
        case R::Stopped:
            log().warn("Movie", "rewound to before the replay's start: replay stopped");
            break;
        case R::Unaffected:
            return;
        }
        publishStatus();
    }

    void publishStatus()
    {
        if (idle()) e_.memory->getA1IO_RTC().endMovieTime();   // no movie: back to the host clock
        e_.publisher.setMovieStatus(static_cast<uint8_t>(session_.state()),
                                    static_cast<uint8_t>(session_.verdict()),
                                    session_.elapsed(e_.movieClock()), session_.length(),
                                    static_cast<uint32_t>(session_.keys()),
                                    static_cast<uint32_t>(session_.keysPlayed()));
        e_.publisher.setMovieNote(!cut_.empty(), note_);
    }

    // ── Entry points (take stateMutex) ───────────────────────────────────
    bool startRecording(std::string& error)
    {
        std::lock_guard<PriorityMutex> lock(e_.stateMutex);
        switch (session_.state()) {
        case Session::State::Recording:
            error = "an input movie is already recording";
            return false;
        case Session::State::Playing:
            // Take over a replay: what has played so far becomes the start of a
            // new recording from the same snapshot -- a branch off the movie.
            session_.takeOver();
            e_.keyboard.clear();                // nothing typed during the replay leaks in
            log().info("Movie", "took over the replay at " +
                                std::to_string(session_.keys()) + " keys: recording from here");
            break;
        default: {
            // Pin the clock BEFORE the snapshot is taken: the movie starts on it.
            const uint64_t clock = pinClock(0, 0);
            session_.startRecording(e_.memory->saveSnapshotToBuffer(e_.cpu.get()), e_.movieClock());
            session_.setClockStart(clock);
        }
        }
        cut_.clear();
        note_.clear();
        publishStatus();
        return true;
    }

    /// Stop recording (the movie lands in `recorded`) or stop a replay. With
    /// nothing running, hands over a recording the machine closed by itself.
    bool stop(std::vector<uint8_t>* recorded)
    {
        std::lock_guard<PriorityMutex> lock(e_.stateMutex);
        switch (session_.state()) {
        case Session::State::Recording: {
            const movie::Movie m = session_.finishRecording(e_.movieClock(), stateHash());
            if (recorded) *recorded = movie::serialize(m);
            break;
        }
        case Session::State::Playing:
            session_.abort();
            break;
        default:
            if (cut_.empty()) return false;
            if (recorded) recorded->swap(cut_);
            cut_.clear();
        }
        publishStatus();
        return true;
    }

    bool play(const std::vector<uint8_t>& bytes, std::string& error)
    {
        movie::Movie m;
        if (!movie::parse(bytes.data(), bytes.size(), m, error)) return false;
        {
            std::lock_guard<PriorityMutex> lock(e_.stateMutex);
            if (recording()) {
                error = "stop recording before playing a movie";
                return false;
            }
            if (!e_.memory->loadSnapshotFromBuffer(m.snapshot, error, e_.cpu.get())) return false;
            e_.keyboard.clear();
            const uint64_t clock = m.clockStart;
            session_.startPlaying(std::move(m), e_.movieClock());
            pinClock(clock, 0);                 // after the snapshot: a restore unpins the card
            note_.clear();
            e_.cpu->start();
            e_.runRequested.store(true);
            e_.publisher.publish(*e_.memory, *e_.cpu, e_.runRequested.load());
            publishStatus();
        }
        e_.wakeCv.notify_all();
        return true;
    }

    uint64_t stateHash() const
    {
        const M6502& cpu = *e_.cpu;
        return movie::stateHash(e_.memory->getMemoryPointer(), cpu.getProgramCounter(),
                                cpu.getAccumulator(), cpu.getXRegister(), cpu.getYRegister(),
                                cpu.getStackPointer(), cpu.getStatusRegister());
    }

private:
    /// Put the A1-IO RTC on movie time (A1IO_RTC::setMovieTime). `reading` 0 =
    /// take the card's current wall-clock reading (a recording starts). Returns
    /// the reading pinned, 0 when the machine has no RTC.
    uint64_t pinClock(uint64_t reading, uint64_t cyclesSince)
    {
        if (!e_.memory->isA1IO_RTCEnabled()) return 0;
        A1IO_RTC& rtc = e_.memory->getA1IO_RTC();
        if (reading == 0) reading = static_cast<uint64_t>(rtc.wallClockReading());
        rtc.setMovieTime(static_cast<std::time_t>(reading), cyclesSince);
        return reading;
    }

    /// One step of a replay at the current instant: compare the checkpoints
    /// that have come, type the keys that are due, close at the end. False
    /// once the replay is over.
    bool replayStep()
    {
        if (!session_.checkpointsHold(e_.movieClock(), [this] { return stateHash(); })) {
            const auto [good, bad] = session_.divergedBetween();
            note_ = "replay DIVERGED between cycle " + std::to_string(good) + " and cycle " +
                    std::to_string(bad) + ": something the movie does not carry happened there";
            log().warn("Movie", note_);
            publishStatus();
            return false;
        }
        std::string why;
        if (!session_.resetsDue(e_.movieClock(), [this, &why](const movie::ResetEvent& r) {
                if (r.power.empty()) {
                    e_.memory->configureResetVectors(r.vector);   // what softReset() does, no more
                    e_.cpu->softReset();
                    return true;
                }
                // A power cycle: the machine the recording came out of it with.
                // Keys typed just before it count on the timeline, and are wiped.
                session_.deliverBefore(r, [this](uint8_t) { ++e_.keysDelivered_; });
                if (!e_.memory->loadSnapshotFromBuffer(r.power, why, e_.cpu.get())) return false;
                e_.keyboard.clear();                              // as hardReset() does
                e_.preferredSoftResetVector = r.vector;
                e_.programGeneration_.fetch_add(1, std::memory_order_relaxed);
                pinClock(session_.clockStart(), session_.elapsed(e_.movieClock()));
                e_.cpu->start();
                return true;
            })) {
            session_.abort();
            note_ = "replay stopped: a power cycle in the movie could not be restored (" + why + ")";
            log().warn("Movie", note_);
            publishStatus();
            return false;
        }
        session_.deliverDue(e_.movieClock(), [this](uint8_t key) {
            e_.memory->setKeyPressed(static_cast<char>(key));
            ++e_.keysDelivered_;
        });
        if (!session_.reachedEnd(e_.movieClock())) return true;
        const std::size_t keys = session_.keys();
        session_.finishPlaying(stateHash());
        if (session_.verdict() == Session::Verdict::Verified) {
            log().info("Movie", "replay verified: " + std::to_string(keys) +
                                " keys, same machine state at the end");
        } else {
            note_ = "replay DIVERGED after cycle " + std::to_string(session_.divergedBetween().first) +
                    ": the machine state at the end differs from the recording's";
            log().warn("Movie", note_);
        }
        publishStatus();
        return false;
    }

    EmulationController& e_;
    Session session_;
    std::vector<uint8_t> cut_;   // a recording the machine closed, waiting to be collected
    std::string note_;           // the last thing worth telling the user
};

} // namespace pom1

#endif // POM1_MOVIE_COORDINATOR_H
