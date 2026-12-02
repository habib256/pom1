// Pom1 Apple 1 Emulator — CLI parser + machine-preset table smoke test.
//
// This is the fifth of the July-2026 test holes, and the one that stayed open
// the longest for a purely structural reason: `parseCli()` is a pure function
// over argv, but `CliDispatcher.cpp` used to `#include "MainWindow_ImGui.h"`
// for two static accessors (`getPresetCount` / `getPresetName`), so linking a
// unit test dragged in the whole UI layer — ImGui, GLFW, every render path.
// Splitting the preset table into the UI-free `MachinePresets.{h,cpp}` is what
// makes this binary linkable; keep it that way. If a future edit re-introduces
// a UI dependency into CliDispatcher.cpp, THIS TEST STOPS LINKING — which is
// exactly the alarm we want, and why the assertions below deliberately cover
// preset lookup (the path that used to reach through MainWindow).
//
// Scope: argv → CliPlan decisions, plus the one Phase-C invariant that cannot
// be established by parsing alone: `--run X --step N` must never start the
// asynchronous CPU between the jump and the first synchronous step.

#include "CliDispatcher.h"
#include "Utf8Path.h"
#include "PresetFile.h"
#include "EmulationController.h"
#include "EmulationSnapshot.h"
#include "MachinePresets.h"

#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using pom1::CliAction;
using pom1::CliCard;
using pom1::CliPlan;
using pom1::CliSaveTapeFormat;

namespace {

// parseCli takes `char* argv[]`, so the literals need writable storage.
std::optional<CliPlan> parse(std::vector<std::string> args, bool* cleanExitOut = nullptr)
{
    std::vector<std::string> owned;
    owned.reserve(args.size() + 1);
    owned.emplace_back("POM1");                 // argv[0], skipped by the parser
    for (auto& a : args) owned.push_back(a);

    std::vector<char*> argv;
    argv.reserve(owned.size());
    for (auto& s : owned) argv.push_back(s.data());

    bool cleanExit = false;
    auto plan = pom1::parseCli(static_cast<int>(argv.size()), argv.data(), cleanExit);
    if (cleanExitOut) *cleanExitOut = cleanExit;
    return plan;
}

int countActions(const CliPlan& p, CliAction::Kind k)
{
    int n = 0;
    for (const auto& a : p.deferredActions) if (a.kind == k) ++n;
    return n;
}

// ---------------------------------------------------------------------------
// A — the preset table, read WITHOUT the UI layer.
// ---------------------------------------------------------------------------
void testPresetTable()
{
    const int n = pom1::machinePresetCount();
    assert(n == pom1::kMachinePresetCount);
    // CLAUDE.md + the README preset table pin this at 13 (indices 0-12).
    // A preset added or removed without updating both is the bug this catches.
    assert(n == 13);

    for (int i = 0; i < n; ++i) {
        const char* name = pom1::machinePresetName(i);
        assert(name != nullptr);
        assert(name[0] != '\0');
        assert(pom1::kMachinePresets[i].description != nullptr);
        // Layout entries must be self-consistent: layoutCount indexes a fixed
        // array of 8, and every listed entry must carry a window name.
        assert(pom1::kMachinePresets[i].layoutCount >= 0);
        assert(pom1::kMachinePresets[i].layoutCount <= 8);
        for (int j = 0; j < pom1::kMachinePresets[i].layoutCount; ++j)
            assert(pom1::kMachinePresets[i].layout[j].name != nullptr);
    }

    // Out-of-range lookups return nullptr rather than reading past the table —
    // `--preset` validates against the count, but the accessor must be safe on
    // its own since the CLI is not its only caller.
    assert(pom1::machinePresetName(-1) == nullptr);
    assert(pom1::machinePresetName(n) == nullptr);
    assert(pom1::machinePresetName(n + 100) == nullptr);
    assert(n == pom1::presetIndex(pom1::PresetId::Count));
    assert(pom1::presetIdFromIndex(-1) == pom1::PresetId::Invalid);
    assert(pom1::presetIdFromIndex(n) == pom1::PresetId::Invalid);
    assert(pom1::machinePreset(pom1::kDefaultPresetId) ==
           &pom1::kMachinePresets[pom1::presetIndex(pom1::kDefaultPresetId)]);
    assert(pom1::isFantasyPreset(pom1::PresetId::PLabFantasy));
    assert(!pom1::isFantasyPreset(pom1::PresetId::Gen2Color));
    std::string presetError;
    assert(pom1::validateMachinePresets(presetError));
    assert(presetError.empty());

    const std::array<pom1::CardSet, 13> expectedCards{{
        pom1::CardSet{pom1::CardId::Aci},
        pom1::CardSet{pom1::CardId::Tms9918} | pom1::CardSet{pom1::CardId::CodeTank},
        pom1::CardSet{pom1::CardId::Gen2} | pom1::CardSet{pom1::CardId::Aci} |
            pom1::CardSet{pom1::CardId::ExtendedAci},
        {},
        pom1::CardSet{pom1::CardId::Aci},
        pom1::CardSet{pom1::CardId::Pr40} | pom1::CardSet{pom1::CardId::Aci} |
            pom1::CardSet{pom1::CardId::Gt6144},
        pom1::CardSet{pom1::CardId::Aci} | pom1::CardSet{pom1::CardId::ExtendedAci},
        pom1::CardSet{pom1::CardId::Cffa1},
        pom1::CardSet{pom1::CardId::MicroSD},
        pom1::CardSet{pom1::CardId::Tms9918} | pom1::CardSet{pom1::CardId::CodeTank},
        pom1::CardSet{pom1::CardId::Sid} | pom1::CardSet{pom1::CardId::Tms9918} |
            pom1::CardSet{pom1::CardId::A1IoRtc} | pom1::CardSet{pom1::CardId::WifiModem} |
            pom1::CardSet{pom1::CardId::TerminalCard} | pom1::CardSet{pom1::CardId::CodeTank},
        pom1::CardSet{pom1::CardId::Gen2} | pom1::CardSet{pom1::CardId::Aci} |
            pom1::CardSet{pom1::CardId::ExtendedAci},
        pom1::CardSet{pom1::CardId::MicroSD} | pom1::CardSet{pom1::CardId::Sid} |
            pom1::CardSet{pom1::CardId::WifiModem} | pom1::CardSet{pom1::CardId::TerminalCard} |
            pom1::CardSet{pom1::CardId::Aci} | pom1::CardSet{pom1::CardId::ExtendedAci},
    }};
    for (int i = 0; i < n; ++i)
        assert(pom1::kMachinePresets[i].enabledCards() == expectedCards[static_cast<std::size_t>(i)]);

    // The named indices other subsystems depend on by position (DevBench
    // targets in kP1Targets[]) must stay inside the table.
    assert(pom1::kPresetCC65Bench < n);
    assert(pom1::kPresetTMS9918Bench < n);
    assert(pom1::kPresetGen2Bench < n);
    assert(pom1::kPresetIntegerCassette < n);
    assert(pom1::kPresetMicroSD < n);
    assert(pom1::kPresetTMS9918Card < n);
    assert(pom1::kPresetGen2Color < n);

    // Daughterboard rule (CLAUDE.md, Parmigiani): CodeTank has no edge
    // connector — a preset may never advertise it without its TMS9918 host.
    // Same for the Extended ACI, a daughter PROM page of the ACI, and the IEC
    // daughterboard, which rides microSD's spare VIA pins.
    for (int i = 0; i < n; ++i) {
        const auto& c = pom1::kMachinePresets[i];
        const auto cards = c.enabledCards();
        if (cards.contains(pom1::CardId::CodeTank))
            assert(cards.contains(pom1::CardId::Tms9918));
        if (cards.contains(pom1::CardId::ExtendedAci))
            assert(cards.contains(pom1::CardId::Aci));
        if (cards.contains(pom1::CardId::Iec))
            assert(cards.contains(pom1::CardId::MicroSD));
    }
}

// ---------------------------------------------------------------------------
// B — preset selection by index and by name.
// ---------------------------------------------------------------------------
void testPresetSelection()
{
    // No flags: default plan, preset unset (-1 = "use the boot preference").
    auto def = parse({});
    assert(def.has_value());
    assert(def->presetIndex == -1);
    assert(def->deferredActions.empty());
    assert(def->cardOverrides.empty());
    assert(!def->headless);
    assert(!def->fullscreen);

    // Numeric index.
    auto byIdx = parse({"--preset", "4"});
    assert(byIdx.has_value());
    assert(byIdx->presetIndex == 4);

    // Index 0 is a real preset (the CC65 bench), not a "unset" sentinel.
    auto zero = parse({"--preset", "0"});
    assert(zero.has_value());
    assert(zero->presetIndex == 0);

    // Last index is in range.
    const int last = pom1::machinePresetCount() - 1;
    auto lastPlan = parse({"--preset", std::to_string(last)});
    assert(lastPlan.has_value());
    assert(lastPlan->presetIndex == last);

    // Out-of-range and negative indices are rejected, not clamped — a typo
    // must not silently boot a different machine.
    assert(!parse({"--preset", std::to_string(pom1::machinePresetCount())}).has_value());
    assert(!parse({"--preset", "-1"}).has_value());

    // Case-insensitive substring match on the preset name. Resolve the
    // expectation from the table itself so the test survives a preset reorder.
    int expected = -1;
    for (int i = 0; i < pom1::machinePresetCount(); ++i) {
        std::string lower = pom1::machinePresetName(i);
        for (auto& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (lower.find("fantasy") != std::string::npos) { expected = i; break; }
    }
    assert(expected >= 0 && "no preset with 'fantasy' in its name");
    auto byName = parse({"--preset", "FaNtAsY"});
    assert(byName.has_value());
    assert(byName->presetIndex == expected);

    // An unmatched name is an error, not a fallback to preset 0.
    assert(!parse({"--preset", "no-such-machine-anywhere"}).has_value());

    // Missing argument.
    assert(!parse({"--preset"}).has_value());

    // --list-presets sets the flag and returns nullopt ("clean exit").
    bool listed = false;
    auto lp = parse({"--list-presets"}, &listed);
    assert(!lp.has_value());
    assert(listed);

    // Any other run leaves the flag clear.
    bool notListed = true;
    parse({"--headless"}, &notListed);
    assert(!notListed);
}

// ---------------------------------------------------------------------------
// C — deferred actions and their argument validation.
// ---------------------------------------------------------------------------
void testDeferredActions()
{
    auto load = parse({"--load", "0300:prog.bin"});
    assert(load.has_value());
    assert(load->deferredActions.size() == 1);
    assert(load->deferredActions[0].kind == CliAction::Kind::Load);
    assert(load->deferredActions[0].addressI == 0x0300);
    assert(load->deferredActions[0].pathS == "prog.bin");

    // Malformed --load: no colon, and a non-hex address.
    assert(!parse({"--load", "prog.bin"}).has_value());
    assert(!parse({"--load", "ZZZZ:prog.bin"}).has_value());

    auto run = parse({"--run", "E000"});
    assert(run.has_value());
    assert(run->deferredActions.size() == 1);
    assert(run->deferredActions[0].kind == CliAction::Kind::Run);
    assert(run->deferredActions[0].addressI == 0xE000);

    // Order is preserved — Phase C replays the list as written, so a
    // --load after a --run must stay after it.
    auto ordered = parse({"--run", "0300", "--load", "0280:a.bin", "--step", "5"});
    assert(ordered.has_value());
    assert(ordered->deferredActions.size() == 3);
    assert(ordered->deferredActions[0].kind == CliAction::Kind::Run);
    assert(ordered->deferredActions[1].kind == CliAction::Kind::Load);
    assert(ordered->deferredActions[2].kind == CliAction::Kind::Step);
    assert(ordered->deferredActions[2].countI == 5);

    // Repeated verbs accumulate rather than overwrite.
    auto twice = parse({"--load", "0300:a.bin", "--load", "0400:b.bin"});
    assert(twice.has_value());
    assert(countActions(*twice, CliAction::Kind::Load) == 2);
    assert(twice->deferredActions[1].addressI == 0x0400);
}

// ---------------------------------------------------------------------------
// D — execution invariant: --run followed by --step is fully synchronous.
//
// The first fix called jumpTo() (which starts the worker) and then stopCpu().
// The second made Run itself paused, but Load still started the worker before
// Run could stop it. TSan scheduled both intervals in successive CI runs. This
// program increments $0000 once; after one requested step it must be parked at
// $0302 forever, independent of host load or sanitizer scheduling.
// ---------------------------------------------------------------------------
void testRunThenStepNeverStartsAsyncCpu()
{
    EmulationController emu(nullptr);
    emu.stopCpu();
    emu.writeMemory(0x0000, 0x00);

    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path binary =
        std::filesystem::temp_directory_path() /
        pom1::fsPath(("pom1_cli_load_run_step_" + std::to_string(nonce) + ".bin"));
    {
        const unsigned char program[] = {
            0xE6, 0x00,                         // INC $00
            0x4C, 0x00, 0x03                    // JMP $0300
        };
        std::ofstream out(binary, std::ios::binary);
        out.write(reinterpret_cast<const char*>(program), sizeof(program));
        assert(out.good());
    }

    CliAction load;
    load.kind = CliAction::Kind::Load;
    load.addressI = 0x0300;
    load.pathS = pom1::utf8(binary);
    CliAction run;
    run.kind = CliAction::Kind::Run;
    run.addressI = 0x0300;
    CliAction step;
    step.kind = CliAction::Kind::Step;
    step.countI = 1;
    pom1::runDeferredActions({load, run, step}, emu);

    EmulationSnapshot first;
    emu.copySnapshot(first);
    assert(!first.cpuRunning);
    assert(first.programCounter == 0x0302);
    assert(first.memory[0x0000] == 0x01);

    // Give a mistakenly-started worker ample opportunity to expose itself.
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    EmulationSnapshot later;
    emu.copySnapshot(later);
    assert(!later.cpuRunning);
    assert(later.programCounter == first.programCounter);
    assert(later.memory[0x0000] == first.memory[0x0000]);

    std::error_code ec;
    std::filesystem::remove(binary, ec);
}

// ---------------------------------------------------------------------------
// D1b — cross-development: a binary loaded AFTER a snapshot is patched into the
// restored machine. The load used to reset it, which threw the snapshot away:
// here the snapshot holds $55 at $0010 and a stack pointer the reset would have
// replaced, and both must survive `--snapshot-load S --load A:f --run X --step 1`.
// ---------------------------------------------------------------------------
void testLoadAfterSnapshotPatchesTheMachine()
{
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path dir = std::filesystem::temp_directory_path();
    const std::filesystem::path snapFile = dir / pom1::fsPath("pom1_cli_xdev_" + std::to_string(nonce) + ".snap");
    const std::filesystem::path binary   = dir / pom1::fsPath("pom1_cli_xdev_" + std::to_string(nonce) + ".bin");
    {
        const unsigned char program[] = {0xE6, 0x10, 0x4C, 0x02, 0x04};   // INC $10 ; JMP $0402
        std::ofstream out(binary, std::ios::binary);
        out.write(reinterpret_cast<const char*>(program), sizeof(program));
        assert(out.good());
    }
    uint8_t snapshotSp = 0;
    {
        // The machine the snapshot is taken of: three bytes pushed, $55 at $0010.
        auto emu = std::make_unique<EmulationController>(nullptr);
        emu->stopCpu();
        emu->writeMemoryBatch({{uint16_t{0x0300}, uint8_t{0x48}}, {uint16_t{0x0301}, uint8_t{0x48}},
                               {uint16_t{0x0302}, uint8_t{0x48}}, {uint16_t{0x0010}, uint8_t{0x55}}});
        emu->jumpToPaused(0x0300);
        emu->stepCpu(3);
        auto s = std::make_unique<EmulationSnapshot>();
        emu->copySnapshot(*s);
        snapshotSp = s->stackPointer;
        std::string err;
        assert(emu->saveSnapshot(pom1::utf8(snapFile), err));
    }

    auto emu = std::make_unique<EmulationController>(nullptr);
    CliAction restore; restore.kind = CliAction::Kind::SnapshotLoad; restore.pathS = pom1::utf8(snapFile);
    CliAction load;    load.kind = CliAction::Kind::Load; load.addressI = 0x0400; load.pathS = pom1::utf8(binary);
    CliAction run;     run.kind = CliAction::Kind::Run;  run.addressI = 0x0400;
    CliAction step;    step.kind = CliAction::Kind::Step; step.countI = 1;
    pom1::runDeferredActions({restore, load, run, step}, *emu);

    auto s = std::make_unique<EmulationSnapshot>();
    emu->copySnapshot(*s);
    assert(!s->cpuRunning);
    assert(s->programCounter == 0x0402 && "one instruction of the patched program");
    assert(s->memory[0x0010] == 0x56 && "the snapshot's RAM, incremented once");
    assert(s->memory[0x0300] == 0x48 && "the snapshot's own program is still there");
    assert(s->stackPointer == snapshotSp && "the stack is the snapshot's, not a reset's");

    std::error_code ec;
    std::filesystem::remove(binary, ec);
    std::filesystem::remove(snapFile, ec);
}

// ---------------------------------------------------------------------------
// D2 — stepCpu(N) is N calls to stepCpu(), only cheaper.
//
// `--step N` and the command port's `step N` used to call stepCpu() N times,
// each publishing the whole snapshot twice. On a GEN2 machine under TSan that
// was ~95 µs per instruction, and t39_c_line.c (9 M steps) and t41_c_sprmask.c
// ran into the micro-test timeout every night. The batch publishes once per
// 1 000 instructions; 2 503 steps cross two chunk boundaries and end inside a
// third, so an off-by-one at a boundary shows up as a different PC or RAM.
// Both controllers on the heap (261 KB each, against Windows' stack reserve)
// and Deterministic: a Live worker runs the Monitor's reset for however long
// the host takes to build the second machine, and the two then start apart.
// ---------------------------------------------------------------------------
void testBatchedStepMatchesSingleSteps()
{
    const unsigned char program[] = {
        0xE6, 0x00,             // $0300 INC $00
        0xA6, 0x00,             // $0302 LDX $00
        0x9D, 0x00, 0x04,       // $0304 STA $0400,X
        0x69, 0x07,             // $0307 ADC #$07
        0xC8,                   // $0309 INY
        0xD0, 0xF4,             // $030A BNE $0300
        0xE6, 0x01,             // $030C INC $01
        0x4C, 0x00, 0x03        // $030E JMP $0300
    };
    constexpr uint64_t kSteps = 2503;

    constexpr auto kMode = EmulationController::ExecutionMode::Deterministic;
    auto single  = std::make_unique<EmulationController>(nullptr, false, nullptr, kMode);
    auto batched = std::make_unique<EmulationController>(nullptr, false, nullptr, kMode);
    for (EmulationController* emu : {single.get(), batched.get()}) {
        emu->stopCpu();
        for (std::size_t k = 0; k < sizeof program; ++k)
            emu->writeMemory(static_cast<uint16_t>(0x0300 + k), program[k]);
        emu->writeMemory(0x0000, 0x00);
        emu->writeMemory(0x0001, 0x00);
        emu->jumpToPaused(0x0300);
    }
    for (uint64_t k = 0; k < kSteps; ++k) single->stepCpu();
    batched->stepCpu(kSteps);

    auto a = std::make_unique<EmulationSnapshot>();
    auto b = std::make_unique<EmulationSnapshot>();
    single->copySnapshot(*a);
    batched->copySnapshot(*b);
    assert(!a->cpuRunning && !b->cpuRunning);
    assert(a->programCounter == b->programCounter);
    assert(a->accumulator    == b->accumulator);
    assert(a->xRegister      == b->xRegister);
    assert(a->yRegister      == b->yRegister);
    assert(a->stackPointer   == b->stackPointer);
    assert(a->statusRegister == b->statusRegister);
    assert(a->memory == b->memory);
    assert(b->memory[0x0001] != 0x00);  // the loop really wrapped Y at least once

    // A zero count executes nothing.
    const uint16_t pc = b->programCounter;
    batched->stepCpu(0);
    batched->copySnapshot(*b);
    assert(b->programCounter == pc);
}

// ---------------------------------------------------------------------------
// E — card overrides and bounded numeric flags.
// ---------------------------------------------------------------------------
void testOverridesAndBounds()
{
    // CSV list, mixed enable/disable.
    auto cards = parse({"--enable", "sid,tms9918", "--disable", "aci"});
    assert(cards.has_value());
    assert(cards->cardOverrides.size() == 3);
    assert(cards->cardOverrides[0].card == CliCard::Sid);
    assert(cards->cardOverrides[0].enable);
    assert(cards->cardOverrides[1].card == CliCard::Tms9918);
    assert(cards->cardOverrides[1].enable);
    assert(cards->cardOverrides[2].card == CliCard::Aci);
    assert(!cards->cardOverrides[2].enable);

    // An unknown card name fails the whole parse.
    assert(!parse({"--enable", "flux-capacitor"}).has_value());

    // --audio-latency is documented as [20, 250]; both ends are inclusive and
    // anything outside is rejected (a silently clamped value would make a Pi
    // kiosk's crackle impossible to diagnose from the command line).
    auto lo = parse({"--audio-latency", "20"});
    assert(lo.has_value() && lo->audioLatencyMs.value() == 20);
    auto hi = parse({"--audio-latency", "250"});
    assert(hi.has_value() && hi->audioLatencyMs.value() == 250);
    assert(!parse({"--audio-latency", "19"}).has_value());
    assert(!parse({"--audio-latency", "251"}).has_value());

    // --speed wants a positive cycles-per-frame count.
    auto spd = parse({"--speed", "6000"});
    assert(spd.has_value() && spd->executionSpeed.value() == 6000);
    assert(!parse({"--speed", "0"}).has_value());
    assert(!parse({"--speed", "abc"}).has_value());

    // Tri-state flags: unset by default, and both spellings reachable.
    auto none = parse({});
    assert(!none->siliconStrictModeOverride.has_value());
    assert(!none->dramRefreshOverride.has_value());
    auto on  = parse({"--silicon-strict", "--dram-refresh"});
    assert(on->siliconStrictModeOverride.value() && on->dramRefreshOverride.value());
    auto off = parse({"--no-silicon-strict", "--no-dram-refresh"});
    assert(!off->siliconStrictModeOverride.value() && !off->dramRefreshOverride.value());

    // The last spelling on the line wins.
    auto lastWins = parse({"--silicon-strict", "--no-silicon-strict"});
    assert(lastWins->siliconStrictModeOverride.has_value());
    assert(!lastWins->siliconStrictModeOverride.value());

    // Unknown flags are a hard error — never ignored.
    assert(!parse({"--not-a-real-flag"}).has_value());
    assert(!parse({"--headless", "--not-a-real-flag"}).has_value());
}

// ---------------------------------------------------------------------------
// F — save-tape format resolution (pure helper, no emulator needed).
// ---------------------------------------------------------------------------
void testSaveTapePath()
{
    // A recognised extension already on the path wins over the hint.
    assert(pom1::resolveSaveTapePath("out.wav", CliSaveTapeFormat::Aci) == "out.wav");
    assert(pom1::resolveSaveTapePath("out.aci", CliSaveTapeFormat::Wav) == "out.aci");
    // No extension: the hint supplies one.
    assert(pom1::resolveSaveTapePath("out", CliSaveTapeFormat::Aci) == "out.aci");
    assert(pom1::resolveSaveTapePath("out", CliSaveTapeFormat::Wav) == "out.wav");
    // No hint, no extension: left untouched for CassetteDevice's own default.
    assert(pom1::resolveSaveTapePath("out", CliSaveTapeFormat::NoHint) == "out");

    auto fmt = parse({"--save-tape", "t.bin", "--save-tape-format", "aci"});
    assert(fmt.has_value());
    assert(fmt->saveTapeFormat == CliSaveTapeFormat::Aci);
    assert(!parse({"--save-tape-format", "mp3"}).has_value());

    // AIFF: the phone container. A path already ending in .aiff/.aif keeps it.
    assert(pom1::resolveSaveTapePath("out", CliSaveTapeFormat::Aiff) == "out.aiff");
    assert(pom1::resolveSaveTapePath("out.AIF", CliSaveTapeFormat::Wav) == "out.AIF");
    assert(pom1::resolveSaveTapePath("out.aiff", CliSaveTapeFormat::Aci) == "out.aiff");
    auto aiff = parse({"--save-tape", "t", "--save-tape-format", "aiff"});
    assert(aiff.has_value() && aiff->saveTapeFormat == CliSaveTapeFormat::Aiff);

    // --save-tape-profile: Auto unless given; phone/smartphone/computer parse.
    auto noProfile = parse({"--save-tape", "t.wav"});
    assert(noProfile.has_value() &&
           noProfile->saveTapeProfile == pom1::TapeExportProfile::Auto);
    auto phone = parse({"--save-tape", "t.wav", "--save-tape-profile", "phone"});
    assert(phone.has_value() &&
           phone->saveTapeProfile == pom1::TapeExportProfile::Smartphone);
    auto smart = parse({"--save-tape-profile", "Smartphone"});
    assert(smart.has_value() &&
           smart->saveTapeProfile == pom1::TapeExportProfile::Smartphone);
    auto computer = parse({"--save-tape-profile", "computer"});
    assert(computer.has_value() &&
           computer->saveTapeProfile == pom1::TapeExportProfile::Computer);
    assert(!parse({"--save-tape-profile", "loud"}).has_value());
    assert(!parse({"--save-tape-profile"}).has_value());
}

// ---------------------------------------------------------------------------
// G — the print-and-exit flags.
//
// --help and --list-presets both return nullopt, exactly like a PARSE ERROR
// does, and only `cleanExitOut` tells main() whether to exit 0 or 1. Getting
// that backwards would make `POM1 --help` an error exit — or, worse, make a
// typo'd flag look like success. The unknown-flag case is the control: same
// nullopt, cleanExit false.
// ---------------------------------------------------------------------------
void testPrintAndExitFlags()
{
    for (const char* flag : {"--help", "-h", "--list-presets"}) {
        bool cleanExit = false;
        auto plan = parse({flag}, &cleanExit);
        assert(!plan.has_value());
        assert(cleanExit);
    }

    bool cleanExit = true;                       // seeded wrong on purpose
    auto bad = parse({"--no-such-flag"}, &cleanExit);
    assert(!bad.has_value());
    assert(!cleanExit);
}

// The external preset format (src/PresetFile.h) accepts card names, and they
// must be `--enable`'s — including its aliases. Two spellings of the same card
// set is the drift this project keeps catching, and a file format is the worst
// place to discover it. Asserted HERE rather than in preset_file_smoke because
// this is where the real CLI parser is already linked; that test stays pure.
void testPresetFileCardVocabulary()
{
    for (std::string_view name : pom1::presetfile::knownCardNames()) {
        bool cleanExit = false;
        auto plan = parse({"--enable", std::string(name)}, &cleanExit);
        assert(plan.has_value());
        assert(plan->cardOverrides.size() == 1);
        assert(plan->cardOverrides[0].enable);
    }
    // …and in the other direction, every card `--enable` names that IS a card
    // (Krusader is a ROM payload with no CardId) is a name the format takes.
    for (const char* name : {"aci", "sid", "sid-se", "microsd", "sdcard", "tms9918",
                             "tms", "a1io-rtc", "a1io", "rtc", "hgr", "gen2", "cffa1",
                             "cffa", "wifi", "modem", "terminal", "jukebox", "codetank",
                             "pr40", "printer", "gt6144", "swtpc", "iec", "xaci",
                             "extended-aci", "aci2"})
        assert(pom1::presetfile::cardIdFromName(name) != pom1::CardId::Invalid);
}

} // namespace

// --ui-event / --ui-script: the GUI test channel. The specs are read at the
// command line AND from a script file a test rewrites, by one function.
void testUiEvents()
{
    using K = pom1::CliUiEvent::Kind;
    pom1::CliUiEvent e;
    assert(pom1::parseUiEvent("120:click:10.5:20", e) && e.kind == K::Click && e.frame == 120 && e.x == 10.5f && e.y == 20.0f);
    assert(pom1::parseUiEvent("5:rclick:1:2", e) && e.kind == K::RightClick);
    assert(pom1::parseUiEvent("5:wheel:1:2:-3", e) && e.kind == K::Wheel && e.wheel == -3.0f);
    assert(pom1::parseUiEvent("5:drag:1:2:30:40", e) && e.kind == K::Drag && e.x2 == 30.0f && e.y2 == 40.0f);
    assert(pom1::parseUiEvent("5:sdrag:1:2:30:40", e) && e.kind == K::ShiftDrag);
    assert(pom1::parseUiEvent("5:text:0300.03FF:R", e) && e.kind == K::Text && e.text == "0300.03FF:R" && "a text keeps its colons");
    assert(pom1::parseUiEvent("5:enter", e) && e.kind == K::Enter);
    assert(pom1::parseUiEvent("5:home", e) && e.kind == K::Home);
    assert(pom1::parseUiEvent("5:key:301:0", e) && e.kind == K::Key && e.x == 301.0f);
    assert(pom1::parseUiEvent("1:deaf", e) && e.kind == K::Deaf && e.frame == 1);
    assert(pom1::parseUiEvent("0:quit", e) && e.kind == K::Quit && e.frame == 0);
    assert(pom1::parseUiEvent("7:shot:t_zoom-2", e) && e.kind == K::Shot && e.text == "t_zoom-2");
    assert(pom1::parseUiEvent("7:dump:state_0001", e) && e.kind == K::Dump && e.text == "state_0001");
    // Refused: an unknown kind, a missing coordinate, half a drag, and a file
    // name that is a PATH — a shot or a dump lands in screenshots/, nowhere else.
    assert(!pom1::parseUiEvent("5:tap:1:2", e) && !pom1::parseUiEvent("5:click:1", e));
    assert(!pom1::parseUiEvent("5:drag:1:2:30", e) && !pom1::parseUiEvent("5:wheel:1:2", e));
    assert(!pom1::parseUiEvent(":click:1:2", e) && !pom1::parseUiEvent("", e) && !pom1::parseUiEvent("5:text", e));
    assert(!pom1::parseUiEvent("5:shot:../escape", e) && !pom1::parseUiEvent("5:dump:a/b", e));
    assert(!pom1::parseUiEvent("5:shot:", e) && !pom1::parseUiEvent("5:dump:C:\\x", e) && !pom1::parseUiEvent("5:shot:a.png", e));

    auto plan = parse({"--ui-event", "10:click:1:2", "--ui-event", "20:dump:s", "--ui-script", "ui.script"});
    assert(plan.has_value() && plan->uiEvents.size() == 2 && plan->uiEvents[1].kind == K::Dump);
    assert(plan->uiScriptPath == "ui.script");
    assert(!parse({"--ui-event", "10:nonsense"}).has_value() && !parse({"--ui-script"}).has_value());
    assert(parse({})->uiEvents.empty() && parse({})->uiScriptPath.empty());
}

int main()
{
    testPresetTable();
    testPresetFileCardVocabulary();
    testPresetSelection();
    testDeferredActions();
    testRunThenStepNeverStartsAsyncCpu();
    testLoadAfterSnapshotPatchesTheMachine();
    testBatchedStepMatchesSingleSteps();
    testOverridesAndBounds();
    testSaveTapePath();
    testPrintAndExitFlags();
    testUiEvents();
    std::printf("cli_dispatcher_smoke: OK\n");
    return 0;
}
