// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// snapshot_registry_smoke — two properties of a snapshot FILE.
//
// 1. RUN STATE. A snapshot taken while stopped on a breakpoint came back
//    running. The file now says whether the machine was going
//    (SnapshotRunState.h), and a file without the section changes nothing.
//
// 2. EVERY CARD ROUND-TRIPS. For each card of the registry: plug it, run a
//    program, save; load that file into a machine that was configured
//    DIFFERENTLY and had run something else; save again. The two files must be
//    the same bytes. A card that restores less than it saves — a field
//    forgotten in deserialize, a flag left over from the other machine — shows
//    up here as a difference, where it used to show up months later as a
//    rewind that "mostly" worked. The loop is over CardId, so a card added to
//    the registry is covered the day it is added.

#include "CardTypes.h"
#include "EmulationController.h"
#include "FileBytes.h"
#include "SnapshotRunState.h"
#include "Utf8Args.h"
#include "Utf8Path.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using Mode = EmulationController::ExecutionMode;

namespace {

std::vector<uint8_t> slurp(const fs::path& p)
{
    std::vector<uint8_t> bytes;
    std::string error;
    const bool ok = pom1::readFileBounded(pom1::utf8(p), pom1::kMaxSnapshotBytes, "snapshot", bytes, error);
    if (!ok) std::fprintf(stderr, "  read: %s\n", error.c_str());
    assert(ok);
    return bytes;
}

/// A counter at $0280: INC $10 ; BNE ; INC $11 ; JMP.
void program(EmulationController& emu, uint8_t seed)
{
    emu.writeMemoryBatch({{uint16_t{0x0280}, uint8_t{0xE6}}, {uint16_t{0x0281}, uint8_t{0x10}},
                          {uint16_t{0x0282}, uint8_t{0xD0}}, {uint16_t{0x0283}, uint8_t{0xFC}},
                          {uint16_t{0x0284}, uint8_t{0xE6}}, {uint16_t{0x0285}, uint8_t{0x11}},
                          {uint16_t{0x0286}, uint8_t{0x4C}}, {uint16_t{0x0287}, uint8_t{0x80}},
                          {uint16_t{0x0288}, uint8_t{0x02}}, {uint16_t{0x0012}, seed}});
    emu.jumpTo(0x0280);
}

bool running(EmulationController& emu)
{
    auto s = std::make_unique<EmulationSnapshot>();
    emu.copySnapshot(*s);
    return s->cpuRunning;
}

} // namespace

int main(int argc, char** argv)
{
    pom1::Utf8Args utf8Args(argc, argv);
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dir = fs::temp_directory_path() / pom1::fsPath("pom1_snapreg_" + std::to_string(nonce));
    fs::create_directories(dir);
    const auto file = [&dir](const char* name) { return pom1::utf8(dir / pom1::fsPath(name)); };
    std::string err;

    // ---- 1: the run state ---------------------------------------------------------
    {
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
        std::vector<uint8_t> old = slurp(dir / pom1::fsPath("going.snap"));
        old.resize(old.size() - pom1::kRunStateBytes);
        assert(pom1::writeFileAtomic(file("old.snap"), old.data(), old.size(), err));
        stopped->stopCpu();
        assert(stopped->loadSnapshot(file("old.snap"), err) && !running(*stopped));
        assert(going->loadSnapshot(file("going.snap"), err) && running(*going));
        assert(going->loadSnapshot(file("old.snap"), err) && running(*going));
        std::printf("[1] run state: stopped stays stopped, running stays running, old files unchanged\n");
    }

    // ---- 2: every card of the registry --------------------------------------------
    int failures = 0, cards = 0;
    for (std::size_t i = 0; i < pom1::kCardCount; ++i) {
        const pom1::CardId card = static_cast<pom1::CardId>(i);
        // The machine the snapshot is taken of.
        auto a = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        a->setCardEnabled(card, true);
        a->setRtcOverrideTime(1784022067);          // the RTC section holds an offset from the host clock
        program(*a, 0xA5);
        a->runCyclesSync(300000);
        assert(a->saveSnapshot(file("a.snap"), err));

        // Another machine: a different card set, another program, further along.
        auto b = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        b->setCardEnabled(card == pom1::CardId::Gen2 ? pom1::CardId::Tms9918 : pom1::CardId::Gen2, true);
        b->setCardEnabled(card == pom1::CardId::Sid ? pom1::CardId::Pr40 : pom1::CardId::Sid, true);
        program(*b, 0x5A);
        b->runCyclesSync(777777);
        if (!b->loadSnapshot(file("a.snap"), err)) {
            std::fprintf(stderr, "  [FAIL] card %zu: its own snapshot does not load: %s\n", i, err.c_str());
            ++failures;
            continue;
        }
        assert(b->saveSnapshot(file("b.snap"), err));

        const std::vector<uint8_t> first = slurp(dir / pom1::fsPath("a.snap"));
        const std::vector<uint8_t> second = slurp(dir / pom1::fsPath("b.snap"));
        ++cards;
        if (first == second) continue;
        std::size_t at = 0;
        while (at < first.size() && at < second.size() && first[at] == second[at]) ++at;
        std::fprintf(stderr, "  [FAIL] card %zu: saved %zu bytes, reloaded and saved %zu; first difference "
                             "at byte %zu\n", i, first.size(), second.size(), at);
        ++failures;
    }
    std::printf("[2] %d cards saved, loaded into another machine and saved again: %d differ\n",
                cards, failures);

    std::error_code ec;
    fs::remove_all(dir, ec);
    if (failures) return 1;
    std::printf("snapshot_registry_smoke: OK\n");
    return 0;
}
