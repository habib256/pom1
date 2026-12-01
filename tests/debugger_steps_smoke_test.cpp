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

#include <cassert>
#include <chrono>
#include <cstdio>
#include <memory>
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
        std::vector<uint32_t> visits; std::vector<uint64_t> cycles; std::vector<Regs> history;
        emu->debugReport(&visits, &cycles, &history);
        assert(visits[0x0318] == 2 && visits[0x0300] == 1 && visits[0x0306] == 0);
        assert(cycles[0x0318] == 4 && "INY, twice");
        assert(cycles[0x0300] == 6 && "JSR");
        assert(!history.empty() && history.front().pc == 0x0300 && history.back().pc == 0x0309);
        std::printf("[5] profile: sub2 visited %u times, %zu instructions of history\n",
                    visits[0x0318], history.size());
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

    std::printf("debugger_steps_smoke: OK\n");
    return 0;
}
