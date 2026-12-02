// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// debugger_steps_smoke — the debugger against the REAL 6502, through the
// controller's one structured command.
//
// The program holds the two shapes the old Step Over got wrong:
//
//   $0300  JSR sub1        a plain call, with a nested call inside
//   $0303  JSR inline      a routine that pops its return address, skips two
//   $0306  .byte "HI"      bytes of inline data, calls sub2 FROM THE CALLER'S
//   $0308  NOP             STACK LEVEL, then pushes the new address and RTSes
//   $0309  JMP $0309       -> it returns to $0308, not to PC+3 = $0306.
//
// "Run until PC+3" never came back from the second one; "run until SP is back"
// stopped inside it, on sub2's RTS.

#include "DebugSession.h"
#include "EmulationController.h"
#include "SnapshotPack.h"
#include "AtomicFile.h"
#include "FileBytes.h"
#include "SnapshotIO.h"
#include "SnapshotRunState.h"
#include "Utf8Path.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace pom1::debug;

namespace {

using Mode = EmulationController::ExecutionMode;

struct Image { uint16_t at; std::vector<uint8_t> bytes; };
const Image kProgram[] = {
    {0x0300, {0x20, 0x10, 0x03,          // JSR sub1
              0x20, 0x20, 0x03,          // JSR inline
              0x48, 0x49,                // "HI"
              0xEA,                      // NOP          ($0308)
              0x4C, 0x09, 0x03}},        // JMP $0309
    {0x0310, {0x20, 0x18, 0x03,          // sub1: JSR sub2
              0xE8,                      //       INX    ($0313)
              0x60}},                    //       RTS
    {0x0318, {0xC8, 0x60}},              // sub2: INY ; RTS
    {0x0320, {0x68, 0x85, 0x10,          // inline: PLA ; STA $10   (low of return-1 = $05)
              0x68, 0x85, 0x11,          //         PLA ; STA $11
              0x18, 0xA5, 0x10, 0x69, 0x02, 0x85, 0x10,   // CLC ; LDA $10 ; ADC #2 ; STA $10 ($07)
              0x20, 0x18, 0x03,          //         JSR sub2  (at the caller's stack level)
              0xA5, 0x11, 0x48,          //         LDA $11 ; PHA
              0xA5, 0x10, 0x48,          //         LDA $10 ; PHA
              0x60}},                    //         RTS  -> $0308
};

std::unique_ptr<EmulationController> machine(Mode mode)
{
    auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, mode);
    std::vector<std::pair<uint16_t, uint8_t>> writes;
    for (const Image& image : kProgram)
        for (std::size_t i = 0; i < image.bytes.size(); ++i)
            writes.emplace_back(static_cast<uint16_t>(image.at + i), image.bytes[i]);
    emu->writeMemoryBatch(writes);
    emu->jumpToPaused(0x0300);
    return emu;
}

void go(EmulationController& emu, Verb verb, uint16_t address = 0)
{
    Command c; c.verb = verb; c.bp.address = address;
    emu.debugCommand(c);
}

std::unique_ptr<EmulationSnapshot> snap(EmulationController& emu)
{
    auto s = std::make_unique<EmulationSnapshot>();   // 260 KB: never on the stack
    emu.copySnapshot(*s);
    return s;
}

uint16_t pcOf(EmulationController& emu) { return snap(emu)->programCounter; }

} // namespace

int main()
{
    // ---- 1: Step Over ---------------------------------------------------------
    {
        auto emu = machine(Mode::Deterministic);
        const uint64_t before = snap(*emu)->emulatedCycles;
        go(*emu, Verb::StepOver);
        auto s = snap(*emu);
        assert(s->programCounter == 0x0303 && "stepped over sub1 and its nested call");
        assert(s->xRegister == 1 && s->yRegister == 1);
        assert(emu->debugState().stop == Stop::StepOver && !emu->debugState().stepping);
        // JSR 6 + JSR 6 + INY 2 + RTS 6 + INX 2 + RTS 6: the stopwatch saw them all.
        std::printf("[1] step over sub1: %llu cycles\n",
                    static_cast<unsigned long long>(s->emulatedCycles - before));
        assert(s->emulatedCycles - before == 28);

        go(*emu, Verb::StepOver);
        s = snap(*emu);
        std::printf("    step over the inline-data routine: PC=$%04X\n", s->programCounter);
        assert(s->programCounter == 0x0308 && "it returns past its data, and the step followed");
        assert(s->yRegister == 2 && "the nested call at the caller's level ran to its end");

        go(*emu, Verb::StepOver);                       // NOP: an ordinary step
        assert(pcOf(*emu) == 0x0309);
    }

    // ---- 2: Step Out ----------------------------------------------------------
    {
        auto emu = machine(Mode::Deterministic);
        emu->stepCpu(2);                                // into sub1, then into sub2
        assert(pcOf(*emu) == 0x0318);
        go(*emu, Verb::StepOut);
        assert(pcOf(*emu) == 0x0313 && "out of sub2, back in sub1");
        assert(emu->debugState().stop == Stop::StepOut);
        go(*emu, Verb::StepOut);
        assert(pcOf(*emu) == 0x0303 && "out of sub1");
        // Out of the inline routine, from its entry: it rewrites its own return
        // address, and what the stack held when the step began says so.
        emu->stepCpu(1);                                // JSR inline
        assert(pcOf(*emu) == 0x0320);
        go(*emu, Verb::StepOut);
        std::printf("[2] step out of the inline-data routine: PC=$%04X\n", pcOf(*emu));
        assert(pcOf(*emu) == 0x0308);
        // (Begun AFTER its two PLAs the routine has no return address left on
        // the stack: Step Out then looks for the caller's caller. Known limit.)
    }

    // ---- 3: breakpoints, conditions, run-to -----------------------------------
    {
        auto emu = machine(Mode::Deterministic);
        Command bp = breakAt(0x0318);
        bp.bp.ignore = 1;                               // let the first call through
        emu->debugCommand(bp);
        emu->debugCommand(breakAt(0x0313, Owner::Bench));   // the DevBench's own, same machine
        Command never = breakAt(0x0314);
        never.bp.cond = Cond::X; never.bp.value = 0x55;
        emu->debugCommand(never);
        assert(emu->debugState().count == 3);

        go(*emu, Verb::Continue);
        assert(pcOf(*emu) == 0x0313 && "the Bench's breakpoint; sub2's first pass was skipped");
        go(*emu, Verb::Continue);
        auto s = snap(*emu);
        assert(s->programCounter == 0x0318 && s->yRegister == 1 && "second pass of sub2");
        assert(emu->debugState().at(0x0318)->passes == 2);
        assert(emu->debugState().stop == Stop::Breakpoint);

        emu->debugCommand(clearOwned(Owner::Bench));
        assert(emu->debugState().count == 2 && emu->debugState().at(0x0318));

        // Resume ON the breakpoint, to a cursor further on.
        go(*emu, Verb::RunTo, 0x0308);
        assert(pcOf(*emu) == 0x0308 && emu->debugState().stop == Stop::RunTo);
        std::printf("[3] owners, pass count, condition, run-to\n");
    }

    // ---- 4: a watchpoint with a value -------------------------------------------
    {
        auto emu = machine(Mode::Deterministic);
        emu->setCpuWatchpoint(0x0010, false, true);
        Command value; value.verb = Verb::SetWatchValue; value.bp.address = 0x0010; value.bp.value = 0x07;
        emu->debugCommand(value);
        go(*emu, Verb::Continue);
        auto s = snap(*emu);
        std::printf("[4] watch $0010 == $07: stopped at PC=$%04X with $0010=$%02X\n",
                    s->programCounter, s->memory[0x0010]);
        assert(s->memory[0x0010] == 0x07 && "the first write ($05) did not stop the machine");
        assert(s->programCounter == 0x032D && "just after the second STA $10");
        assert(emu->isCpuWatchpointTripped());
    }

    // ---- 5: profile and history ------------------------------------------------
    {
        auto emu = machine(Mode::Deterministic);
        Command on; on.verb = Verb::Profile; on.on = true;
        emu->debugCommand(on);
        on.verb = Verb::History;
        emu->debugCommand(on);
        go(*emu, Verb::RunTo, 0x0309);
        Report report;
        report.wantProfile = report.wantHistory = true;
        emu->debugReport(report);
        const auto& visits = report.visits; const auto& cycles = report.cycles;
        const auto& history = report.history;
        assert(visits[0x0318] == 2 && visits[0x0300] == 1 && visits[0x0306] == 0);
        assert(cycles[0x0318] == 4 && "INY, twice");
        assert(cycles[0x0300] == 6 && "JSR");
        assert(!history.empty() && history.front().pc == 0x0300 && history.back().pc == 0x0309);
        std::printf("[5] profile: sub2 visited %u times, %zu instructions of history\n",
                    visits[0x0318], history.size());
    }

    // ---- 5b: access heat and the continuous trace --------------------------------
    {
        auto emu = machine(Mode::Deterministic);
        Command on; on.on = true;
        on.verb = Verb::Heat;  emu->debugCommand(on);
        on.verb = Verb::Trace; emu->debugCommand(on);
        go(*emu, Verb::RunTo, 0x0309);
        Report report;
        auto heat = std::make_unique<pom1::AccessHeat>();    // 1.8 MB: not on the stack
        report.heat = heat.get();
        report.wantTrace = true;
        emu->debugReport(report);
        assert(report.heatCopied);
        using H = pom1::AccessHeat;
        const uint32_t* reads = heat->count[H::Read].data();
        const uint32_t* writes = heat->count[H::Write].data();
        const uint32_t* execs = heat->count[H::Exec].data();
        std::printf("[5b] heat: $0010 read %u, written %u; trace of %zu instructions, %llu dropped\n",
                    reads[0x0010], writes[0x0010], report.trace.size(),
                    static_cast<unsigned long long>(report.traceDropped));
        assert(writes[0x0010] == 2 && reads[0x0010] == 2 && "STA, LDA, STA, LDA on $10");
        assert(writes[0x0011] == 1 && reads[0x0011] == 1);
        assert(execs[0x0318] == 2 && reads[0x0318] == 0 && "a fetch is an execution, not a read");
        assert(execs[0x0301] == 1 && "and so is an operand byte");
        // Who touched it last, and when: stamps follow the recording's clock.
        assert(heat->who[H::Write][0x0010] >= 0x0300 && heat->who[H::Write][0x0010] < 0x0340);
        assert(heat->stamp[H::Write][0x0010] != 0 && heat->stamp[H::Write][0x0010] <= heat->now());
        assert(heat->stamp[H::Write][0x0300] == 0 && heat->cycles > 0);
        Command clear; clear.verb = Verb::ClearHeat; emu->debugCommand(clear);
        Report after; after.heat = heat.get(); emu->debugReport(after);
        assert(execs[0x0318] == 0 && writes[0x0010] == 0 && "ClearHeat forgets the heat");
        assert(writes[0x0300] == 0 && reads[0x0306] == 0 && "the inline data is never touched");
        // The trace is every instruction, in order, taken once.
        assert(report.trace.size() == 24 && report.traceDropped == 0);
        assert(report.trace.front().pc == 0x0300 && report.trace.back().pc == 0x0308);
        assert(report.trace[1].pc == 0x0310 && report.trace[2].pc == 0x0318);
        Report again;
        again.wantTrace = true;
        emu->debugReport(again);
        assert(again.trace.empty() && "drained");
        char line[64];
        traceLine(report.trace[2], line, sizeof line);
        assert(std::string(line).rfind("0318  A=", 0) == 0);
    }

    // ---- 6: on the emulation thread ---------------------------------------------
    {
        auto emu = machine(Mode::Live);
        go(*emu, Verb::StepOver);                       // returns at once; the thread runs it
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (emu->debugState().stop != Stop::StepOver &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        auto s = snap(*emu);
        assert(emu->debugState().stop == Stop::StepOver);
        assert(s->programCounter == 0x0303 && !s->cpuRunning && "parked where the step ended");
        std::printf("[6] live: Step Over ran on the emulation thread and parked at $%04X\n",
                    s->programCounter);
    }

    // ---- 7: Step Back -------------------------------------------------------------
    // A live machine with the rewind timeline on runs a counter; stopped, it is
    // stepped forward once and back once, and must be EXACTLY where it was:
    // registers, the 64 KB, and the cycle count.
    {
        auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        emu->stopCpu();
        // $0400  INC $10 ; BNE $0400 ; INC $11 ; JSR $0410 ; JMP $0400     $0410  INX ; RTS
        emu->writeMemoryBatch({{uint16_t{0x0400}, uint8_t{0xE6}}, {uint16_t{0x0401}, uint8_t{0x10}},
                               {uint16_t{0x0402}, uint8_t{0xD0}}, {uint16_t{0x0403}, uint8_t{0xFC}},
                               {uint16_t{0x0404}, uint8_t{0xE6}}, {uint16_t{0x0405}, uint8_t{0x11}},
                               {uint16_t{0x0406}, uint8_t{0x20}}, {uint16_t{0x0407}, uint8_t{0x10}},
                               {uint16_t{0x0408}, uint8_t{0x04}}, {uint16_t{0x0409}, uint8_t{0x4C}},
                               {uint16_t{0x040A}, uint8_t{0x00}}, {uint16_t{0x040B}, uint8_t{0x04}},
                               {uint16_t{0x0410}, uint8_t{0xE8}}, {uint16_t{0x0411}, uint8_t{0x60}}});

        // Refused without a timeline, and the refusal says why and changes nothing.
        emu->jumpToPaused(0x0400);
        emu->stepCpu(3);
        const auto untouched = snap(*emu);
        go(*emu, Verb::StepBack);
        assert(emu->debugState().note != nullptr);
        assert(snap(*emu)->programCounter == untouched->programCounter);
        assert(snap(*emu)->emulatedCycles == untouched->emulatedCycles);

        emu->setRewindEnabled(true);
        emu->jumpTo(0x0400);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (emu->getRewindStatus().frameCount < 3 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        emu->stopCpu();
        assert(emu->getRewindStatus().frameCount >= 3);

        const auto here = snap(*emu);
        emu->stepCpu(1);
        const auto ahead = snap(*emu);
        assert(ahead->emulatedCycles > here->emulatedCycles);
        go(*emu, Verb::StepBack);
        const auto back = snap(*emu);
        if (emu->debugState().note) std::printf("    note: %s\n", emu->debugState().note);
        std::printf("[7] step back: $%04X -> $%04X -> back to $%04X, cycles %llu -> %llu -> %llu\n",
                    here->programCounter, ahead->programCounter, back->programCounter,
                    static_cast<unsigned long long>(here->emulatedCycles),
                    static_cast<unsigned long long>(ahead->emulatedCycles),
                    static_cast<unsigned long long>(back->emulatedCycles));
        assert(emu->debugState().note == nullptr && emu->debugState().stop == Stop::StepBack);
        assert(back->programCounter == here->programCounter && back->emulatedCycles == here->emulatedCycles);
        assert(back->accumulator == here->accumulator && back->xRegister == here->xRegister &&
               back->stackPointer == here->stackPointer && back->statusRegister == here->statusRegister);
        assert(back->memory == here->memory && "the whole 64 KB");
        assert(!back->cpuRunning);

        // Twice more, then forward again: the same two instructions, the same place.
        go(*emu, Verb::StepBack);
        go(*emu, Verb::StepBack);
        assert(emu->debugState().note == nullptr);
        assert(snap(*emu)->emulatedCycles < here->emulatedCycles);
        emu->stepCpu(2);
        const auto again = snap(*emu);
        assert(again->programCounter == here->programCounter &&
               again->emulatedCycles == here->emulatedCycles && again->memory == here->memory);

        // A key typed since the frame is replayed at the cycle it arrived at:
        // stepping back across it lands on the same machine, key included.
        emu->queueKey('A');
        emu->deliverQueuedKeys();
        const auto typed = snap(*emu);
        assert(typed->keyReady && "the key is in the machine");
        emu->stepCpu(2);
        go(*emu, Verb::StepBack);
        go(*emu, Verb::StepBack);
        if (emu->debugState().note) std::printf("    note: %s\n", emu->debugState().note);
        const auto retyped = snap(*emu);
        assert(emu->debugState().note == nullptr);
        assert(retyped->emulatedCycles == typed->emulatedCycles && retyped->keyReady &&
               retyped->lastKey == typed->lastKey && retyped->memory == typed->memory);
        std::printf("    a key typed since the frame was replayed at its cycle\n");

        // A user breakpoint between the frame and now does not stop the replay.
        emu->debugCommand(breakAt(0x0400));
        emu->stepCpu(1);
        go(*emu, Verb::StepBack);
        assert(emu->debugState().note == nullptr && snap(*emu)->emulatedCycles == here->emulatedCycles);
    }

    // ---- 7b: Run Back ---------------------------------------------------------------
    // "How did I get here?" — backwards to the last instruction a breakpoint
    // would have stopped at. The machine it lands on is the machine that WAS
    // there: the whole 64 KB, the registers and the cycle count.
    {
        auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        emu->stopCpu();
        // $0400  INC $10 ; BNE $0400 ; INC $11 ; JSR $0410 ; JMP $0400     $0410  INX ; RTS
        emu->writeMemoryBatch({{uint16_t{0x0400}, uint8_t{0xE6}}, {uint16_t{0x0401}, uint8_t{0x10}},
                               {uint16_t{0x0402}, uint8_t{0xD0}}, {uint16_t{0x0403}, uint8_t{0xFC}},
                               {uint16_t{0x0404}, uint8_t{0xE6}}, {uint16_t{0x0405}, uint8_t{0x11}},
                               {uint16_t{0x0406}, uint8_t{0x20}}, {uint16_t{0x0407}, uint8_t{0x10}},
                               {uint16_t{0x0408}, uint8_t{0x04}}, {uint16_t{0x0409}, uint8_t{0x4C}},
                               {uint16_t{0x040A}, uint8_t{0x00}}, {uint16_t{0x040B}, uint8_t{0x04}},
                               {uint16_t{0x0410}, uint8_t{0xE8}}, {uint16_t{0x0411}, uint8_t{0x60}}});
        const auto waitStopped = [&emu] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (snap(*emu)->cpuRunning && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            assert(!snap(*emu)->cpuRunning);
        };
        const auto runFor = [&emu](std::size_t frames) {
            const std::size_t base = emu->getRewindStatus().frameCount;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
            while (emu->getRewindStatus().frameCount < base + frames && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            assert(emu->getRewindStatus().frameCount >= base + frames);
        };
        const auto same = [](const EmulationSnapshot& a, const EmulationSnapshot& b) {
            return a.programCounter == b.programCounter && a.emulatedCycles == b.emulatedCycles &&
                   a.accumulator == b.accumulator && a.xRegister == b.xRegister && a.yRegister == b.yRegister &&
                   a.stackPointer == b.stackPointer && a.statusRegister == b.statusRegister && a.memory == b.memory;
        };
        emu->setRewindEnabled(true);
        emu->jumpTo(0x0400);
        runFor(3);
        emu->stopCpu();

        // No breakpoint: nowhere to run back to, and nothing moves.
        const auto untouched = snap(*emu);
        go(*emu, Verb::RunBack);
        assert(emu->debugState().note && std::string(emu->debugState().note).find("breakpoint") != std::string::npos);
        assert(same(*snap(*emu), *untouched));

        // Two stops at $0404, a few instructions on, then back: B, then A.
        emu->debugCommand(breakAt(0x0404));
        go(*emu, Verb::Continue);
        waitStopped();
        const auto a = snap(*emu);
        go(*emu, Verb::Continue);
        waitStopped();
        const auto b = snap(*emu);
        assert(a->programCounter == 0x0404 && b->programCounter == 0x0404 && b->emulatedCycles > a->emulatedCycles);
        emu->stepCpu(3);
        go(*emu, Verb::RunBack);
        if (emu->debugState().note) std::printf("    note: %s\n", emu->debugState().note);
        assert(emu->debugState().note == nullptr && emu->debugState().stop == Stop::RunBack);
        assert(same(*snap(*emu), *b) && "back on the last stop, the same machine");
        assert(!snap(*emu)->cpuRunning);
        go(*emu, Verb::RunBack);
        assert(emu->debugState().note == nullptr && same(*snap(*emu), *a) && "and the one before it");
        // Before A the program ran free: the breakpoint was not set yet, but it
        // would have stopped there, one pass of the outer loop earlier.
        const uint64_t period = b->emulatedCycles - a->emulatedCycles;
        go(*emu, Verb::RunBack);
        const auto earlier = snap(*emu);
        assert(emu->debugState().note == nullptr && earlier->programCounter == 0x0404);
        assert(earlier->emulatedCycles == a->emulatedCycles - period);
        // Forward again from there: the same two stops.
        go(*emu, Verb::Continue);
        waitStopped();
        assert(same(*snap(*emu), *a) && "the timeline it rejoined is the one it left");
        std::printf("[7b] run back: B, A, one pass earlier (period %llu cycles), then forward to A again\n",
                    static_cast<unsigned long long>(period));

        // A breakpoint that holds once in 256 passes (X == 5) is half a second
        // apart: the search crosses rewind frames to find it.
        Command rare = breakAt(0x0404);
        rare.bp.cond = Cond::X;
        rare.bp.value = 5;
        emu->debugCommand(rare);                  // same address, same owner: replaces
        go(*emu, Verb::Continue);
        waitStopped();
        const auto first = snap(*emu);
        assert(first->programCounter == 0x0404 && first->xRegister == 5);
        go(*emu, Verb::Continue);
        waitStopped();
        const auto second = snap(*emu);
        assert(second->xRegister == 5 && second->emulatedCycles - first->emulatedCycles == 256 * period);
        const std::size_t framesBetween = emu->getRewindStatus().frameCount;
        emu->stepCpu(40);
        go(*emu, Verb::RunBack);
        assert(emu->debugState().note == nullptr && same(*snap(*emu), *second));
        go(*emu, Verb::RunBack);
        if (emu->debugState().note) std::printf("    note: %s\n", emu->debugState().note);
        assert(emu->debugState().note == nullptr && same(*snap(*emu), *first) && "across the frames in between");
        std::printf("     a rare breakpoint, %llu cycles apart, found across the timeline (%zu frames held)\n",
                    static_cast<unsigned long long>(256 * period), framesBetween);

        // A breakpoint the program never reached: the search ends, says so, and
        // leaves the machine where it was.
        Command never = breakAt(0x0404);
        never.verb = Verb::ClearBreakpoint;
        emu->debugCommand(never);
        emu->debugCommand(breakAt(0x0500));
        const auto here = snap(*emu);
        go(*emu, Verb::RunBack);
        assert(emu->debugState().note && std::string(emu->debugState().note).find("nothing was changed") != std::string::npos);
        assert(same(*snap(*emu), *here));
        std::printf("     nothing to find: \"%s\"\n", emu->debugState().note);
    }

    // ---- 8: the host-card barrier ---------------------------------------------------
    // A card that talks to the host no longer forbids Step Back by being
    // plugged: only a stretch in which the program USED it is not replayed.
    {
        auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        emu->stopCpu();
        emu->setCardEnabled(pom1::CardId::MicroSD, true);
        // $0400  INC $10 ; JMP $0400          (never touches the card)
        // $0420  LDA $A000 ; JMP $0420        (reads the microSD's VIA, forever)
        emu->writeMemoryBatch({{uint16_t{0x0400}, uint8_t{0xE6}}, {uint16_t{0x0401}, uint8_t{0x10}},
                               {uint16_t{0x0402}, uint8_t{0x4C}}, {uint16_t{0x0403}, uint8_t{0x00}},
                               {uint16_t{0x0404}, uint8_t{0x04}},
                               {uint16_t{0x0420}, uint8_t{0xAD}}, {uint16_t{0x0421}, uint8_t{0x00}},
                               {uint16_t{0x0422}, uint8_t{0xA0}}, {uint16_t{0x0423}, uint8_t{0x4C}},
                               {uint16_t{0x0424}, uint8_t{0x20}}, {uint16_t{0x0425}, uint8_t{0x04}}});
        emu->setRewindEnabled(true);
        const auto runUntilFrames = [&emu](uint16_t at, std::size_t more) {
            const std::size_t base = emu->getRewindStatus().frameCount;
            emu->jumpTo(at);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (emu->getRewindStatus().frameCount < base + more &&
                   std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            emu->stopCpu();
            assert(emu->getRewindStatus().frameCount >= base + more);
        };

        runUntilFrames(0x0400, 3);
        const auto here = snap(*emu);
        emu->stepCpu(1);
        go(*emu, Verb::StepBack);
        if (emu->debugState().note) std::printf("    note: %s\n", emu->debugState().note);
        assert(emu->debugState().note == nullptr && "plugged but unused: no obstacle");
        assert(snap(*emu)->emulatedCycles == here->emulatedCycles);

        runUntilFrames(0x0420, 3);
        const auto used = snap(*emu);
        emu->stepCpu(1);
        const auto ahead = snap(*emu);
        go(*emu, Verb::StepBack);
        assert(emu->debugState().note != nullptr && "the stretch used the card: not replayed");
        assert(snap(*emu)->emulatedCycles == ahead->emulatedCycles && "and nothing moved");
        (void)used;
        std::printf("[8] host-card barrier: idle microSD steps back, a used one refuses\n");
    }

    // ---- 9: a snapshot taken stopped comes back stopped ------------------------------
    // Stopped on a breakpoint, saved, reloaded: the machine came back RUNNING —
    // the file held the machine and not whether it was going (SnapshotRunState.h).
    {
        namespace fs = std::filesystem;
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path dir = fs::temp_directory_path() / pom1::fsPath("pom1_runstate_" + std::to_string(nonce));
        fs::create_directories(dir);
        const auto file = [&dir](const char* name) { return pom1::utf8(dir / pom1::fsPath(name)); };
        const auto running = [](EmulationController& emu) { return snap(emu)->cpuRunning; };
        const auto program = [](EmulationController& emu, uint8_t seed) {
            emu.writeMemoryBatch({{uint16_t{0x0280}, uint8_t{0xE6}}, {uint16_t{0x0281}, uint8_t{0x10}},
                                  {uint16_t{0x0282}, uint8_t{0x4C}}, {uint16_t{0x0283}, uint8_t{0x80}},
                                  {uint16_t{0x0284}, uint8_t{0x02}}, {uint16_t{0x0012}, seed}});
            emu.jumpTo(0x0280);
        };
        const auto readAll = [](const std::string& path) {
            std::vector<uint8_t> bytes;
            std::string error;
            const bool ok = pom1::readFileBounded(path, pom1::kMaxSnapshotBytes, "snapshot", bytes, error);
            assert(ok);
            return bytes;
        };
        std::string err;
        std::vector<uint8_t> blob = {1, 2, 3};
        assert(!pom1::readRunState(blob));
        pom1::appendRunState(blob, false);
        assert(blob.size() == 3 + pom1::kRunStateBytes && pom1::readRunState(blob) == false);
        blob.resize(3);
        pom1::appendRunState(blob, true);
        assert(pom1::readRunState(blob) == true);
        blob.back() = 0; blob[blob.size() - 2] = 9;          // a length that is not 1
        assert(!pom1::readRunState(blob));

        auto stopped = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        program(*stopped, 1);
        stopped->stopCpu();
        assert(stopped->saveSnapshot(file("stopped.snap"), err));
        auto going = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        program(*going, 2);
        assert(running(*going));
        assert(going->saveSnapshot(file("going.snap"), err));

        assert(going->loadSnapshot(file("stopped.snap"), err));
        assert(!running(*going) && "taken stopped, comes back stopped");
        assert(stopped->loadSnapshot(file("going.snap"), err));
        assert(running(*stopped) && "taken running, comes back running");

        // A file without the section — every snapshot written before it — loads
        // and leaves the run state alone.
        std::vector<uint8_t> old = readAll(file("going.snap"));
        old.resize(old.size() - pom1::kRunStateBytes);
        assert(pom1::writeFileAtomic(file("old.snap"), old.data(), old.size(), err));
        stopped->stopCpu();
        assert(stopped->loadSnapshot(file("old.snap"), err) && !running(*stopped));
        assert(going->loadSnapshot(file("going.snap"), err) && running(*going));
        assert(going->loadSnapshot(file("old.snap"), err) && running(*going));

        // A PACKED snapshot file (SnapshotPack.h) loads like a raw one, run state
        // and all; a damaged one is refused whole and changes nothing.
        const std::vector<uint8_t> rawFile = readAll(file("stopped.snap"));
        std::vector<uint8_t> packedFile = pom1::snappack::pack(rawFile);
        assert(packedFile.size() * 3 < rawFile.size());
        assert(pom1::writeFileAtomic(file("packed.snap"), packedFile.data(), packedFile.size(), err));
        assert(running(*going) && going->loadSnapshot(file("packed.snap"), err));
        assert(!running(*going) && "the packed copy of a stopped machine comes back stopped");
        packedFile.resize(packedFile.size() - 7);       // cut short: not a whole blob any more
        assert(pom1::writeFileAtomic(file("damaged.snap"), packedFile.data(), packedFile.size(), err));
        const auto before = snap(*going);
        assert(!going->loadSnapshot(file("damaged.snap"), err) && err.find("packed snapshot") != std::string::npos);
        assert(snap(*going)->memory == before->memory && snap(*going)->programCounter == before->programCounter);
        std::error_code ec;
        fs::remove_all(dir, ec);
        std::printf("[9] run state: stopped stays stopped, running stays running, old files unchanged\n");
    }

    std::printf("debugger_steps_smoke: OK\n");
    return 0;
}
