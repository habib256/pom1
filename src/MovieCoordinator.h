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
// WHEN THE MACHINE IS CHANGED UNDER A MOVIE. A hard reset, a program or
// snapshot load, a memory edit, a card change, a jump: none of those is a key,
// and a replay that ran straight through where one happened ended on a
// different machine — "DIVERGED", with no word of where or why. A RECORDING now
// goes through them: `machineChanged` marks the instant, and when the CPU next
// runs the movie takes the machine AS IT STANDS — a snapshot, in the same
// ordered list as the RESET key — which the replay restores on that cycle.
// Taken when the CPU resumes rather than after each call, so a load followed by
// a jump, or a burst of memory edits, costs one snapshot, and so that no
// mutating entry point needs a second hook. A hard reset is the case that
// forces the design: its RAM noise comes from the host, it cannot be re-done.
// A movie with no room left for the snapshot is closed BEFORE the change, kept,
// and the reason said. A REPLAY hit by a change stops without a verdict: it was
// not wrong, it was interrupted.
//
// Like DebugCoordinator: a friend of the controller, header-only, included by
// EmulationController.cpp alone. Methods that are entry points take
// `stateMutex` themselves; the rest REQUIRE it held, as noted.

#ifndef POM1_MOVIE_COORDINATOR_H
#define POM1_MOVIE_COORDINATOR_H

#include "A1IO_RTC.h"
#include "InputMovie.h"
#include "SnapshotPack.h"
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
        if (changed_ || !edits_.empty()) noteChange();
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
            // [F] 1 MB: several times the largest snapshot a machine makes today.
            if (session_.roomFor(1u << 20)) {
                changed_ = true;                 // taken when the CPU resumes: noteChange()
                changedAt_ = e_.emulatedCycles_;
                return;
            }
            noteChange();                        // an earlier change on this cycle is still owed
            const movie::Movie m = session_.finishRecording(e_.movieClock(), stateHash());
            cut_ = movie::serialize(m);
            note_ = std::string("recording closed at cycle ") + std::to_string(m.endCycle) +
                    " (" + std::to_string(m.keys.size()) + " keys kept): the movie is full, at " + why;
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

    /// Memory is about to be edited by hand — the Memory Viewer, an editor's
    /// brush (stateMutex held, BEFORE the writes). A recording carries the
    /// BYTES: the replay deposits them again on the same cycle. They fall back
    /// to a machine snapshot when one is owed on this cycle anyway (it holds
    /// them), or when there are so many that a snapshot is the lighter of the two.
    void memoryEdited(const std::vector<movie::Edit>& writes)
    {
        const uint64_t now = e_.emulatedCycles_;
        if (!recording() || !session_.roomFor(1u << 20) || (changed_ && changedAt_ == now))
            return machineChanged("a memory edit");
        if (editsAt_ != now) edits_.clear();     // a rewind took the earlier ones away
        if (edits_.empty()) editsKeys_ = session_.keys();
        editsAt_ = now;
        edits_.insert(edits_.end(), writes.begin(), writes.end());
        // [F] 30 000 edits = 90 KB, about what a snapshot costs.
        if (edits_.size() > 30000) machineChanged("a memory edit");
    }

    /// The RESET key is about to be pressed, through `vector` (stateMutex held,
    /// BEFORE it acts). A recording notes it: RESET is input, and the movie goes
    /// through it. A replay is hit by it like by any other change.
    void resetPressed(uint16_t vector)
    {
        if (!recording()) return machineChanged("a reset");
        noteChange();                            // a change just before it comes first
        session_.recordReset(e_.movieClock(), vector);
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
            session_.startRecording(snappack::pack(e_.memory->saveSnapshotToBuffer(e_.cpu.get())), e_.movieClock());
            session_.setClockStart(clock);
        }
        }
        cut_.clear();
        note_.clear();
        changed_ = false;
        edits_.clear();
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
            noteChange();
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
            // Packed in the file since format v5 (SnapshotPack.h); raw in an older one.
            if (!snappack::unpackInPlace(m.snapshot, error) ||
                !e_.memory->loadSnapshotFromBuffer(m.snapshot, error, e_.cpu.get())) return false;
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
                if (r.machine.empty()) {
                    e_.memory->configureResetVectors(r.vector);   // what softReset() does, no more
                    e_.cpu->softReset();
                    return true;
                }
                if (movie::isEdits(r.machine)) {
                    // Memory edits: the keys typed before them first, then the
                    // same deposits the edit made.
                    session_.deliverBefore(r, [this](uint8_t key) {
                        e_.memory->setKeyPressed(static_cast<char>(key));
                        ++e_.keysDelivered_;
                    });
                    std::vector<movie::Edit> edits;
                    if (!movie::unpackEdits(r.machine, edits)) { why = "damaged memory edits"; return false; }
                    e_.applyMemoryEdits(edits);
                    return true;
                }
                // A changed machine: the one the recording carried on with.
                // Keys from before it count on the timeline; the machine holds them.
                session_.deliverBefore(r, [this](uint8_t) { ++e_.keysDelivered_; });
                std::vector<uint8_t> machine = r.machine;
                if (!snappack::unpackInPlace(machine, why) ||
                    !e_.memory->loadSnapshotFromBuffer(machine, why, e_.cpu.get())) return false;
                e_.preferredSoftResetVector = r.vector;
                e_.programGeneration_.fetch_add(1, std::memory_order_relaxed);
                pinClock(session_.clockStart(), session_.elapsed(e_.movieClock()));
                e_.cpu->start();
                return true;
            })) {
            session_.abort();
            note_ = "replay stopped: a machine change in the movie could not be restored (" + why + ")";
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

    /// Recording: the machine was changed and the movie has not taken it yet.
    /// Records it if the machine is still on the cycle of the change — a rewind
    /// to an earlier frame since then took the change away with it.
    void noteChange()
    {
        const bool onCycle = recording() && changedAt_ == e_.emulatedCycles_;
        const bool snapshot = changed_ && onCycle;
        // Edits alone are carried as bytes — unless a key reached the machine
        // between them and now: bytes cannot say which came first, a snapshot can.
        const bool editsHere = !edits_.empty() && recording() && editsAt_ == e_.emulatedCycles_;
        if (editsHere && !snapshot && session_.keys() == editsKeys_)
            session_.recordReset(e_.movieClock(), e_.preferredSoftResetVector, movie::packEdits(edits_));
        const bool owed = snapshot || (editsHere && session_.keys() != editsKeys_);
        edits_.clear();
        changed_ = false;
        if (!owed) return;
        session_.recordReset(e_.movieClock(), e_.preferredSoftResetVector,
                             snappack::pack(e_.memory->saveSnapshotToBuffer(e_.cpu.get())));
        // A reset or a restore returned the RTC to the host clock: back on movie time.
        pinClock(session_.clockStart(), session_.elapsed(e_.movieClock()));
    }

    EmulationController& e_;
    bool changed_ = false;       // recording: a change the movie still owes a snapshot for
    uint64_t changedAt_ = 0;     // the emulated cycle it happened on
    std::vector<movie::Edit> edits_;   // recording: memory edits the movie still owes
    uint64_t editsAt_ = 0;             // the emulated cycle they were made on
    std::size_t editsKeys_ = 0;        // the keys the machine had received at the first of them
    Session session_;
    std::vector<uint8_t> cut_;   // a recording the machine closed, waiting to be collected
    std::string note_;           // the last thing worth telling the user
};

} // namespace pom1

#endif // POM1_MOVIE_COORDINATOR_H
