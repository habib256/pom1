// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// DebugSession — what the debugger DECIDES, pure.
//
// POM1 had one PC breakpoint, owned by whoever set it last (the DevBench's line
// breakpoint clobbered the user's and back), a Step Over that assumed a JSR
// returns to PC+3 and held `stateMutex` on the UI thread for up to five million
// cycles while it waited, and no profile, no history, no Step Out.
//
// This is the model, ported from POM2's `Debugger` (same author) and cut down
// to a flat 64 KB machine: no bank qualifiers, no beam target, no OS-call
// trace. It owns
//
//   * up to kMaxBreakpoints breakpoints, each with an OWNER (the user's and the
//     DevBench's no longer share a slot), an optional register condition and a
//     pass count to ignore;
//   * the transient stop of Step Over / Step Out / Run-to, tracked by STACK
//     FRAME rather than by a return address (see StepTracker);
//   * value conditions on memory watchpoints — evaluated here, by the
//     controller, so the frozen `Memory` facade learns nothing new;
//   * an execution profile (visits and cycles per PC) and an instruction
//     history ring, both allocated only when armed.
//
// It is offered every instruction boundary through `offer()` — but only while
// `armed()`: the CPU's run loop keeps ONE gate branch, and an idle debugger
// costs what the single breakpoint cost before.
//
// No ImGui, no Memory, no M6502: memory is a `peek` callable. Pinned by
// `debug_session_smoke`.

#ifndef POM1_DEBUG_SESSION_H
#define POM1_DEBUG_SESSION_H

#include "AccessHeat.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace pom1::debug {

struct Regs {
    uint16_t pc = 0;
    uint8_t  a = 0, x = 0, y = 0, sp = 0, p = 0;
};

/// A breakpoint fires when PC matches AND the condition holds.
enum class Cond : uint8_t { Always, A, X, Y, SP, P };
enum class Owner : uint8_t { User, Bench };

struct Breakpoint {
    uint16_t address = 0;
    bool     enabled = true;
    Cond     cond = Cond::Always;
    uint8_t  value = 0;        // the register must EQUAL this
    uint32_t ignore = 0;       // matching passes to let through before stopping
    uint32_t passes = 0;       // matching passes seen since it was set
    Owner    owner = Owner::User;
};

/// "Stop on this access only when the byte there equals `value`."
struct WatchValue {
    uint16_t address = 0;
    uint8_t  value = 0;
};

enum class Stop : uint8_t { None, Breakpoint, StepOver, StepOut, RunTo, StepBack, RunBack };

enum class Verb : uint8_t {
    SetBreakpoint,      // bp (same address + owner replaces)
    ClearBreakpoint,    // bp.address, bp.owner
    ClearOwner,         // bp.owner
    Continue,           // step past the stop, then run
    StepOver,
    StepOut,
    RunTo,              // bp.address
    SetWatchValue,      // bp.address, bp.value
    ClearWatchValue,    // bp.address
    SetPc,              // bp.address — the CPU must be stopped
    Profile,            // on
    History,            // on
    ResetProfile,       // the profile
    Heat,               // on — record every access (AccessHeat.h), for the Memory Heatmap
    Trace,              // on — queue every instruction for a file
    StepBack,           // one instruction backwards, through the rewind timeline (StepBack.h)
    ClearHeat,          // forget the access heat recorded so far
    RunBack,            // backwards to the last instruction a breakpoint would have stopped at (StepBack.h)
};

struct Command {
    Verb       verb = Verb::Continue;
    Breakpoint bp{};
    bool       on = false;
    /// Verb::Trace only: let the queue grow instead of dropping past
    /// kTraceCapacity. For a cycle-bounded headless run, whose driver drains
    /// between runs it cannot interrupt; 8 bytes per instruction.
    bool       unbounded = false;
};

/// The two commands every caller writes: arm one breakpoint, drop an owner's.
inline Command breakAt(uint16_t address, Owner owner = Owner::User)
{
    Command c; c.verb = Verb::SetBreakpoint; c.bp.address = address; c.bp.owner = owner;
    return c;
}
/// Continue / Step Over / Step Out / Step Back / Run-to (address) / Set PC (address).
inline Command go(Verb verb, uint16_t address = 0)
{
    Command c; c.verb = verb; c.bp.address = address;
    return c;
}
inline Command clearOwned(Owner owner)
{
    Command c; c.verb = Verb::ClearOwner; c.bp.owner = owner;
    return c;
}

/// Verbs that set the machine running again.
constexpr bool resumes(Verb v)
{
    return v == Verb::Continue || v == Verb::StepOver || v == Verb::StepOut || v == Verb::RunTo;
}

inline constexpr int kMaxBreakpoints = 32;
inline constexpr int kMaxWatchValues = 16;
inline constexpr std::size_t kHistorySize = 256;
/// Instructions the trace queue holds between two drains. At 1 MHz the CPU
/// retires ~300 000 a second and the UI drains sixty times a second; this is
/// thirteen frames of slack. Past it instructions are DROPPED and counted —
/// never the machine held: a trace must not change what it observes.
inline constexpr std::size_t kTraceCapacity = 1u << 16;

/// What debugReport() copies out. Set the `want` flags; the rest is filled.
struct Report {
    bool wantProfile = false, wantHistory = false, wantTrace = false;
    /// The caller's own AccessHeat to copy the recording into (1.8 MB, no
    /// allocation: same shape), or null. `heatCopied` says whether there was one.
    AccessHeat* heat = nullptr;
    bool heatCopied = false;
    std::vector<uint32_t> visits;        // per address
    std::vector<uint64_t> cycles;        // per address
    std::vector<Regs>     history;       // oldest first
    std::vector<Regs>     trace;         // everything queued since the last drain
    uint64_t              traceDropped = 0;   // total, since tracing was armed
};

/// What the UI reads back, by value.
struct State {
    std::array<Breakpoint, kMaxBreakpoints> breakpoints{};
    int        count = 0;
    std::array<WatchValue, kMaxWatchValues> watchValues{};
    int        watchValueCount = 0;
    Stop       stop = Stop::None;      // why the last halt happened
    uint16_t   stopAddress = 0;
    bool       stepping = false;       // a Step Over / Out / Run-to is in flight
    bool       profiling = false;
    bool       history = false;
    bool       heat = false;
    bool       tracing = false;
    /// Why the last command did nothing (a refused Step Back), or nullptr.
    const char* note = nullptr;

    /// The first enabled breakpoint of `owner`, or nullptr.
    const Breakpoint* first(Owner owner) const
    {
        for (int i = 0; i < count; ++i)
            if (breakpoints[static_cast<std::size_t>(i)].owner == owner)
                return &breakpoints[static_cast<std::size_t>(i)];
        return nullptr;
    }
    const Breakpoint* at(uint16_t address) const
    {
        for (int i = 0; i < count; ++i)
            if (breakpoints[static_cast<std::size_t>(i)].address == address)
                return &breakpoints[static_cast<std::size_t>(i)];
        return nullptr;
    }
};

// ---------------------------------------------------------------------------
// Step Over / Step Out by stack frame
// ---------------------------------------------------------------------------
//
// [D] POM2 Debugger.cpp @ v1.3.0 (same author) — the rules below are its bug
// hunts of 2026-10-23, 11-01, 11-07 and 11-18, restated for one address space.
//
// "Run until PC+3" is wrong for every routine that does not return there: an
// inline-string print (PLA PLA … PHA PHA RTS) returns past its text. And SP
// alone is wrong too: that same routine sits at the CALLER's stack level while
// it calls the character output, so the callee's RTS looked like the outer one.
//
// So: a nested JSR (or BRK) opens a frame, closed when SP climbs back to its
// level; the return that ends the step is the first RTS/RTI seen with NO frame
// open that pops to the level the step started from (Step Over) or above it
// (Step Out). Step Out additionally asks what the stack HELD when it began, to
// tell a return from an RTS used as a jump (push target-1, RTS).
class StepTracker {
public:
    bool active() const { return active_; }
    bool outMode() const { return outMode_; }
    void cancel() { active_ = false; }

    /// Armed AT the JSR being stepped over.
    void armOver(const Regs& r)
    {
        active_ = true; outMode_ = false; returning_ = false; frames_ = 0;
        skipFirst_ = true; jsrPc_ = r.pc; stack_ = startSp_ = r.sp;
    }

    template <class Peek>
    void armOut(const Regs& r, Peek&& peek)
    {
        armOver(r);
        skipFirst_ = false; outMode_ = true;
        for (int slot = r.sp + 1; slot <= 0xFF; ++slot)
            stackAtStart_[static_cast<std::size_t>(slot)] =
                peek(static_cast<uint16_t>(0x0100 + slot));
    }

    /// True when the instruction about to execute is where the step ends.
    template <class Peek>
    bool offer(const Regs& r, Peek&& peek)
    {
        if (!active_) return false;
        while (frames_ > 0 && r.sp >= frame_[static_cast<std::size_t>(frames_ - 1)]) --frames_;
        // The stepped JSR itself, offered again after an interrupt taken at its
        // boundary returned: it has not executed yet, so nothing returned.
        if (skipFirst_ && r.pc == jsrPc_ && r.sp == startSp_ && !outMode_) {
            returning_ = false; stack_ = startSp_;
            return false;
        }
        if (returning_ && r.sp == stack_) { active_ = false; return true; }
        const uint8_t op = peek(r.pc);
        if (op == 0x20 || op == 0x00) {                    // JSR, BRK: a nested call
            if (frames_ < static_cast<int>(frame_.size()))
                frame_[static_cast<std::size_t>(frames_++)] = r.sp;
        } else if ((op == 0x60 || op == 0x40) && frames_ == 0) {
            const int after = static_cast<int>(r.sp) + (op == 0x40 ? 3 : 2);
            const bool isReturn = outMode_
                ? (after > static_cast<int>(startSp_) && popIsAReturn(after, peek))
                : static_cast<uint8_t>(after) == stack_;
            if (isReturn) { returning_ = true; stack_ = static_cast<uint8_t>(after); }
        }
        return false;
    }

private:
    // Is the address this RTS/RTI pops the routine's RETURN, or a target the
    // routine pushed to jump through? The level cannot tell; what the stack
    // held when the step began can. [F] The last test is a judgement: a return
    // address pushed by hand does not look like one. Settled by: nothing short
    // of knowing the program.
    template <class Peek>
    bool popIsAReturn(int after, Peek&& peek) const
    {
        const int hiSlot = after, loSlot = after - 1;
        if (hiSlot > 0xFF) return true;                      // wrapped stack: no opinion
        if (loSlot <= static_cast<int>(startSp_)) return false;   // did not exist at the start
        const uint8_t lo0 = stackAtStart_[static_cast<std::size_t>(loSlot)];
        const uint8_t hi0 = stackAtStart_[static_cast<std::size_t>(hiSlot)];
        const uint8_t lo1 = peek(static_cast<uint16_t>(0x0100 + loSlot));
        const uint8_t hi1 = peek(static_cast<uint16_t>(0x0100 + hiSlot));
        if (lo0 == lo1 && hi0 == hi1) return true;           // untouched: a plain return
        // Rewritten: a return if what it held followed a JSR (inline parameters).
        const uint16_t pushed = static_cast<uint16_t>(lo0 | (hi0 << 8));
        return peek(static_cast<uint16_t>(pushed - 2)) == 0x20;
    }

    bool    active_ = false, outMode_ = false, returning_ = false, skipFirst_ = false;
    uint16_t jsrPc_ = 0;
    uint8_t stack_ = 0, startSp_ = 0;
    int     frames_ = 0;
    std::array<uint8_t, 128> frame_{};
    std::array<uint8_t, 256> stackAtStart_{};
};

// ---------------------------------------------------------------------------
// The session
// ---------------------------------------------------------------------------

class Session {
public:
    /// Does the CPU need to offer instructions at all?
    bool armed() const
    {
        return enabledCount_ > 0 || step_.active() || runToArmed_ || profiling_ || history_ ||
               tracing_ || replaying_;
    }

    // ── Step Back's replay ───────────────────────────────────────────────
    // The machine is re-executed from a rewind frame twice: once to COUNT the
    // instruction boundaries up to "now", once to stop one boundary short.
    // Counting instructions, not cycles, is what makes the stop exact whatever
    // a DRAM-refresh stall or an interrupt entry added to the cycle count.
    // While replaying nothing else is consulted: a breakpoint must not stop
    // the replay, and the profile and the trace must not see it twice.
    // Run Back searches the same way: the counting pass also notes the LAST
    // instruction a breakpoint would have stopped at (`watchBreakpoints`), and
    // the second pass stops there. Ignore counts are not replayed: a
    // breakpoint that holds counts as a place to run back to.
    void beginReplay(bool stopArmed, uint64_t stopAt, bool watchBreakpoints = false, Stop reason = Stop::StepBack)
    {
        replaying_ = true; replayCount_ = 0; replayStopArmed_ = stopArmed; replayStopAt_ = stopAt;
        replayWatch_ = watchBreakpoints; replayHit_ = false; replayHitAt_ = 0; replayReason_ = reason;
    }
    uint64_t endReplay() { replaying_ = false; return replayCount_; }
    /// After a counting pass that watched breakpoints: was one reached, and at
    /// which instruction (the last such).
    bool replayHit(uint64_t& at) const { at = replayHitAt_; return replayHit_; }
    /// A breakpoint that is enabled exists (Run Back has somewhere to go).
    bool anyBreakpointEnabled() const { return enabledCount_ > 0; }
    void setNote(const char* note) { note_ = note; }
    /// The recording the CPU feeds while heat is on, else null.
    AccessHeat* heat() { return heatOn_ ? heat_.get() : nullptr; }
    /// A stop the machine made on its own (not the Stop button).
    void noteStop(Stop why, uint16_t pc) { halt(why, pc); cancelTransient(); }

    // ── Editing (never on the CPU's path) ────────────────────────────────
    bool setBreakpoint(Breakpoint bp)
    {
        bp.passes = 0;
        for (int i = 0; i < count_; ++i) {
            Breakpoint& b = bps_[static_cast<std::size_t>(i)];
            if (b.address == bp.address && b.owner == bp.owner) { b = bp; rebuild(); return true; }
        }
        if (count_ >= kMaxBreakpoints) return false;
        bps_[static_cast<std::size_t>(count_++)] = bp;
        rebuild();
        return true;
    }
    void clearBreakpoint(uint16_t address, Owner owner)
    {
        removeIf([&](const Breakpoint& b) { return b.address == address && b.owner == owner; });
    }
    void clearOwner(Owner owner)
    {
        removeIf([&](const Breakpoint& b) { return b.owner == owner; });
    }
    bool setWatchValue(uint16_t address, uint8_t value)
    {
        for (int i = 0; i < watchValueCount_; ++i)
            if (watchValues_[static_cast<std::size_t>(i)].address == address) {
                watchValues_[static_cast<std::size_t>(i)].value = value;
                return true;
            }
        if (watchValueCount_ >= kMaxWatchValues) return false;
        watchValues_[static_cast<std::size_t>(watchValueCount_++)] = {address, value};
        return true;
    }
    void clearWatchValue(uint16_t address)
    {
        int out = 0;
        for (int i = 0; i < watchValueCount_; ++i)
            if (watchValues_[static_cast<std::size_t>(i)].address != address)
                watchValues_[static_cast<std::size_t>(out++)] = watchValues_[static_cast<std::size_t>(i)];
        watchValueCount_ = out;
    }

    // Resuming. The PC still points at the instruction that stopped the
    // machine, so each of these grants it one execution of AMNESTY — without
    // it the same breakpoint fires again at once and Run does nothing.
    void resume(const Regs& r) { cancelTransient(); stop_ = Stop::None; grantAmnesty(r); }
    void armRunTo(const Regs& r, uint16_t address) { resume(r); runToArmed_ = true; runTo_ = address; }
    void armStepOver(const Regs& r) { resume(r); step_.armOver(r); }
    template <class Peek>
    void armStepOut(const Regs& r, Peek&& peek) { resume(r); step_.armOut(r, peek); }
    /// Any user stop (Stop button, reset, a breakpoint) ends a step in flight.
    void cancelTransient() { runToArmed_ = false; step_.cancel(); amnesty_ = false; }

    void setProfiling(bool on)
    {
        if (on && visits_.empty()) { visits_.assign(0x10000, 0); cycles_.assign(0x10000, 0); }
        profiling_ = on;
        prevValid_ = false;
    }
    void resetProfile()
    {
        if (!visits_.empty()) { visits_.assign(0x10000, 0); cycles_.assign(0x10000, 0); }
        prevValid_ = false;
    }
    void setHistory(bool on)
    {
        if (on && historyRing_.empty()) historyRing_.assign(kHistorySize, Regs{});
        history_ = on;
    }

    /// What the controller must do to the CPU after a command was applied.
    enum class Action : uint8_t { None, Run, SingleStep, SetPc, StepBack, RunBack };

    /// Apply one command. `opcode` is the byte under the PC (it decides
    /// whether Step Over is a single step or a tracked call).
    template <class Peek>
    Action apply(const Command& c, const Regs& r, uint8_t opcode, Peek&& peek)
    {
        note_ = nullptr;
        switch (c.verb) {
        case Verb::SetBreakpoint:   setBreakpoint(c.bp); break;
        case Verb::ClearBreakpoint: clearBreakpoint(c.bp.address, c.bp.owner); break;
        case Verb::ClearOwner:      clearOwner(c.bp.owner); break;
        case Verb::SetWatchValue:   setWatchValue(c.bp.address, c.bp.value); break;
        case Verb::ClearWatchValue: clearWatchValue(c.bp.address); break;
        case Verb::Profile:         setProfiling(c.on); break;
        case Verb::History:         setHistory(c.on); break;
        case Verb::ResetProfile:    resetProfile(); break;
        case Verb::Heat:
            if (c.on && !heat_) heat_ = std::make_unique<AccessHeat>();
            heatOn_ = c.on;
            break;
        case Verb::ClearHeat:
            if (heat_) heat_->clear();          // in place: the CPU holds the pointer
            break;
        case Verb::Trace:
            if (c.on && !tracing_) { trace_.clear(); trace_.reserve(kTraceCapacity); traceDropped_ = 0; }
            tracing_ = c.on;
            traceLimit_ = c.unbounded ? static_cast<std::size_t>(-1) : kTraceCapacity;
            break;
        case Verb::SetPc:           return Action::SetPc;
        case Verb::StepBack:        return Action::StepBack;
        case Verb::RunBack:         return Action::RunBack;
        case Verb::Continue:        resume(r); return Action::Run;
        case Verb::RunTo:           armRunTo(r, c.bp.address); return Action::Run;
        case Verb::StepOut:         armStepOut(r, peek); return Action::Run;
        case Verb::StepOver:
            if (opcode == 0x20) { armStepOver(r); return Action::Run; }
            resume(r);                       // not a JSR: an ordinary single step
            return Action::SingleStep;
        }
        return Action::None;
    }

    // ── The CPU's path ───────────────────────────────────────────────────
    /// Offered before each instruction while armed(). `lastCycles` is what the
    /// PREVIOUS instruction cost (the profile charges it there). True = halt
    /// before executing `r.pc`.
    /// `interruptEntered`: this is the first instruction of a handler the CPU
    /// just vectored to.
    template <class Peek>
    bool offer(const Regs& r, int lastCycles, bool interruptEntered, Peek&& peek)
    {
        if (replaying_) {
            if (replayStopArmed_ && replayCount_ == replayStopAt_) return halt(replayReason_, r.pc);
            if (replayWatch_ && breaksAt(r)) { replayHit_ = true; replayHitAt_ = replayCount_; }
            ++replayCount_;
            return false;
        }
        const bool stop = decide(r, lastCycles, interruptEntered, peek);
        // The trace lists what EXECUTED: the instruction a stop lands on has
        // not run, and is traced when the machine resumes through it.
        if (tracing_ && !stop) {
            if (trace_.size() < traceLimit_) trace_.push_back(r);
            else ++traceDropped_;
        }
        return stop;
    }

private:
    template <class Peek>
    bool decide(const Regs& r, int lastCycles, bool interruptEntered, Peek&& peek)
    {
        if (profiling_) {
            if (prevValid_ && lastCycles > 0) cycles_[prevPc_] += static_cast<uint64_t>(lastCycles);
            ++visits_[r.pc];
            prevPc_ = r.pc; prevValid_ = true;
        }
        if (history_) {
            historyRing_[historyHead_] = r;
            historyHead_ = (historyHead_ + 1) % kHistorySize;
            if (historyCount_ < kHistorySize) ++historyCount_;
        }
        if (step_.active()) {
            const bool out = step_.outMode();
            if (step_.offer(r, peek)) return halt(out ? Stop::StepOut : Stop::StepOver, r.pc);
        }
        // [D] POM2 Debugger.cpp @ v1.3.0, bug hunt 2026-11-01 (DBG-1): an
        // interrupt taken at the resume boundary runs its handler FIRST and the
        // stopped instruction is offered again after the RTI. An amnesty spent
        // on the first offer re-stopped Run having executed nothing — forever,
        // under a level-triggered IRQ. So the handler's instructions do not
        // count: the amnesty covers the one real execution of that instruction.
        bool pardoned = false;
        if (amnesty_) {
            if (interruptEntered && !amnestyInIsr_) { amnestyInIsr_ = true; amnestyIsrSp_ = r.sp; }
            else if (amnestyInIsr_ && r.sp > amnestyIsrSp_) amnestyInIsr_ = false;
            if (amnestyInIsr_) pardoned = false;                    // the handler is ordinary code
            else if (!amnestyUsed_ && r.pc == amnestyPc_) { amnestyUsed_ = true; pardoned = true; }
            else amnesty_ = false;
        }
        if (pardoned) return false;
        if (runToArmed_ && r.pc == runTo_) { runToArmed_ = false; return halt(Stop::RunTo, r.pc); }
        if (enabledCount_ > 0 && (pageMask_[r.pc >> 11] & (1u << ((r.pc >> 8) & 7)))) {
            for (int i = 0; i < count_; ++i) {
                Breakpoint& b = bps_[static_cast<std::size_t>(i)];
                if (!b.enabled || b.address != r.pc || !holds(b, r)) continue;
                if (b.passes++ < b.ignore) continue;
                cancelTransient();
                return halt(Stop::Breakpoint, r.pc);
            }
        }
        return false;
    }

public:
    /// A memory watchpoint tripped on `address`, which now holds `value`: is
    /// that a stop? No value condition on the address = yes.
    bool watchStops(uint16_t address, uint8_t value) const
    {
        for (int i = 0; i < watchValueCount_; ++i)
            if (watchValues_[static_cast<std::size_t>(i)].address == address)
                return watchValues_[static_cast<std::size_t>(i)].value == value;
        return true;
    }

    // ── Reading ──────────────────────────────────────────────────────────
    State state() const
    {
        State s;
        s.breakpoints = bps_; s.count = count_;
        s.watchValues = watchValues_; s.watchValueCount = watchValueCount_;
        s.stop = stop_; s.stopAddress = stopAddress_;
        s.stepping = step_.active() || runToArmed_;
        s.profiling = profiling_; s.history = history_;
        s.heat = heatOn_; s.tracing = tracing_;
        s.note = note_;
        return s;
    }
    /// Copy out what `report` asks for. The trace is DRAINED: taken once.
    void fill(Report& report)
    {
        if (report.wantProfile) { report.visits = visits_; report.cycles = cycles_; }
        if (report.wantHistory) report.history = history();
        report.heatCopied = report.heat && heat_;
        if (report.heatCopied) *report.heat = *heat_;
        if (report.wantTrace) {
            report.trace.clear();
            report.trace.swap(trace_);
            trace_.reserve(kTraceCapacity);
            report.traceDropped = traceDropped_;
        }
    }
    const std::vector<uint32_t>& visits() const { return visits_; }
    const std::vector<uint64_t>& cycles() const { return cycles_; }
    /// The history, oldest first.
    std::vector<Regs> history() const
    {
        std::vector<Regs> out;
        out.reserve(historyCount_);
        const std::size_t start = (historyHead_ + kHistorySize - historyCount_) % kHistorySize;
        for (std::size_t i = 0; i < historyCount_; ++i)
            out.push_back(historyRing_[(start + i) % kHistorySize]);
        return out;
    }

private:
    /// An enabled breakpoint sits on `r.pc` and its condition holds.
    bool breaksAt(const Regs& r) const
    {
        if (enabledCount_ == 0 || !(pageMask_[r.pc >> 11] & (1u << ((r.pc >> 8) & 7)))) return false;
        for (int i = 0; i < count_; ++i) {
            const Breakpoint& b = bps_[static_cast<std::size_t>(i)];
            if (b.enabled && b.address == r.pc && holds(b, r)) return true;
        }
        return false;
    }
    static bool holds(const Breakpoint& b, const Regs& r)
    {
        switch (b.cond) {
            case Cond::A:  return r.a == b.value;
            case Cond::X:  return r.x == b.value;
            case Cond::Y:  return r.y == b.value;
            case Cond::SP: return r.sp == b.value;
            case Cond::P:  return r.p == b.value;
            case Cond::Always: break;
        }
        return true;
    }
    bool halt(Stop why, uint16_t pc)
    {
        stop_ = why; stopAddress_ = pc; prevValid_ = false; amnesty_ = false;
        return true;
    }
    void grantAmnesty(const Regs& r)
    {
        amnesty_ = true; amnestyUsed_ = false; amnestyInIsr_ = false; amnestyPc_ = r.pc;
    }
    template <class Pred>
    void removeIf(Pred&& pred)
    {
        int out = 0;
        for (int i = 0; i < count_; ++i)
            if (!pred(bps_[static_cast<std::size_t>(i)]))
                bps_[static_cast<std::size_t>(out++)] = bps_[static_cast<std::size_t>(i)];
        count_ = out;
        rebuild();
    }
    void rebuild()
    {
        pageMask_.fill(0);
        enabledCount_ = 0;
        for (int i = 0; i < count_; ++i) {
            const Breakpoint& b = bps_[static_cast<std::size_t>(i)];
            if (!b.enabled) continue;
            ++enabledCount_;
            pageMask_[b.address >> 11] = static_cast<uint8_t>(
                pageMask_[b.address >> 11] | (1u << ((b.address >> 8) & 7)));
        }
    }

    std::array<Breakpoint, kMaxBreakpoints> bps_{};
    int count_ = 0, enabledCount_ = 0;
    std::array<uint8_t, 32> pageMask_{};          // one bit per 256-byte page
    std::array<WatchValue, kMaxWatchValues> watchValues_{};
    int watchValueCount_ = 0;
    StepTracker step_;
    bool runToArmed_ = false;
    uint16_t runTo_ = 0;
    bool amnesty_ = false, amnestyUsed_ = false, amnestyInIsr_ = false;
    uint16_t amnestyPc_ = 0;
    uint8_t amnestyIsrSp_ = 0;
    Stop stop_ = Stop::None;
    uint16_t stopAddress_ = 0;
    bool profiling_ = false, history_ = false, prevValid_ = false;
    uint16_t prevPc_ = 0;
    std::vector<uint32_t> visits_;
    std::vector<uint64_t> cycles_;
    bool replaying_ = false, replayStopArmed_ = false, replayWatch_ = false, replayHit_ = false;
    uint64_t replayHitAt_ = 0;
    Stop replayReason_ = Stop::StepBack;
    uint64_t replayCount_ = 0, replayStopAt_ = 0;
    const char* note_ = nullptr;
    std::unique_ptr<AccessHeat> heat_;
    bool heatOn_ = false, tracing_ = false;
    std::vector<Regs> trace_;
    uint64_t traceDropped_ = 0;
    std::size_t traceLimit_ = kTraceCapacity;
    std::vector<Regs> historyRing_;
    std::size_t historyHead_ = 0, historyCount_ = 0;
};

// ---------------------------------------------------------------------------
// Profile export
// ---------------------------------------------------------------------------

/// The profile as a callgrind file (KCachegrind / QCachegrind read it): one
/// cost line per executed address, grouped under the function `nameOf(pc)`
/// returns — a symbol when the caller has them, else the 256-byte page.
template <class NameOf>
std::string callgrindText(const std::vector<uint32_t>& visits,
                          const std::vector<uint64_t>& cycles, NameOf&& nameOf)
{
    std::string out = "# callgrind format\nversion: 1\ncreator: POM1\n"
                      "positions: instr\nevents: Cycles Visits\n\nfl=apple1\n";
    std::string current;
    char line[96];
    for (std::size_t pc = 0; pc < visits.size() && pc < cycles.size(); ++pc) {
        if (!visits[pc]) continue;
        const std::string fn = nameOf(static_cast<uint16_t>(pc));
        if (fn != current) { out += "fn=" + fn + "\n"; current = fn; }
        std::snprintf(line, sizeof line, "0x%04zx %llu %u\n", pc,
                      static_cast<unsigned long long>(cycles[pc]), visits[pc]);
        out += line;
    }
    return out;
}

/// One trace line: "0300  A=00 X=00 Y=00 SP=FD P=24". The caller appends the
/// mnemonic if it has a disassembler. Returns the length written.
inline int traceLine(const Regs& r, char* out, std::size_t size)
{
    return std::snprintf(out, size, "%04X  A=%02X X=%02X Y=%02X SP=%02X P=%02X",
                         static_cast<unsigned>(r.pc), static_cast<unsigned>(r.a),
                         static_cast<unsigned>(r.x), static_cast<unsigned>(r.y),
                         static_cast<unsigned>(r.sp), static_cast<unsigned>(r.p));
}

/// Default grouping: the page.
inline std::string pageName(uint16_t pc)
{
    char name[16];
    std::snprintf(name, sizeof name, "page_%02X", pc >> 8);
    return name;
}

} // namespace pom1::debug

#endif // POM1_DEBUG_SESSION_H
