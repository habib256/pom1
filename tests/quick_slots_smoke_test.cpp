// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// quick_slots_smoke — QuickSlots.h: the chords, that none of them reaches the
// Apple-1 (asserted against the REAL key map), and save / load / undo / redo
// through a stand-in controller whose "machine" is one integer.

#include "Apple1KeyMap.h"
#include "QuickSlots.h"
#include "Utf8Args.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using pom1::QuickSlot;

namespace {

/// The machine is a number; a snapshot is that number in a file.
struct FakeController {
    int state = 0;
    bool failSave = false;
    bool saveSnapshot(const std::string& path, std::string& error) const
    {
        if (failSave) { error = "disk full"; return false; }
        std::ofstream out(pom1::fsPath(path), std::ios::trunc);
        out << state;
        return out.good();
    }
    bool loadSnapshot(const std::string& path, std::string& error)
    {
        std::ifstream in(pom1::fsPath(path));
        if (!(in >> state)) { error = "unreadable"; return false; }
        return true;
    }
};

} // namespace

int main(int argc, char** argv)
{
    pom1::Utf8Args utf8Args(argc, argv);
    using A = QuickSlot::Action;
    const int ctrl = pom1::kQuickModControl, alt = pom1::kQuickModAlt, shift = pom1::kQuickModShift,
              super = pom1::kQuickModSuper;

    // ---- 1: the chords ----------------------------------------------------------
    static_assert(pom1::quickSlotChord('1', pom1::kQuickModControl | pom1::kQuickModAlt).action == A::Load, "");
    for (int digit = 1; digit <= 9; ++digit) {
        const int key = '0' + digit;
        const QuickSlot load = pom1::quickSlotChord(key, ctrl | alt);
        const QuickSlot save = pom1::quickSlotChord(key, ctrl | alt | shift);
        assert(load.action == A::Load && load.slot == digit);
        assert(save.action == A::Save && save.slot == digit);
    }
    assert(pom1::quickSlotChord('0', ctrl | alt).action == A::UndoLoad);
    assert(pom1::quickSlotChord('0', ctrl | alt | shift).action == A::None);
    // Not with one modifier missing, nor with the Command key, nor on a letter.
    assert(pom1::quickSlotChord('1', ctrl).action == A::None);
    assert(pom1::quickSlotChord('1', alt).action == A::None);
    assert(pom1::quickSlotChord('1', 0).action == A::None);
    assert(pom1::quickSlotChord('1', ctrl | alt | super).action == A::None);
    assert(pom1::quickSlotChord('A', ctrl | alt).action == A::None);

    // None of them types anything on the Apple-1: with Alt held the key map is
    // silent, and none is a CTRL+letter (which would shadow a control code).
    for (int key = '0'; key <= '9'; ++key)
        for (const int mods : {ctrl | alt, ctrl | alt | shift}) {
            assert(pom1::keymap::mapKey(key, mods, nullptr) == 0 && "reaches the Apple-1");
            assert(!pom1::keymap::isControlChord(mods));
        }
    std::printf("[1] chords: nine saves, nine loads, one undo - none reaches the Apple-1\n");

    // ---- 2: save, load, undo, redo ------------------------------------------------
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dir = fs::temp_directory_path() / pom1::fsPath("pom1_quick_\xC3\xA9_" + std::to_string(nonce));
    FakeController machine;
    const auto run = [&](A action, int slot) { return pom1::runQuickSlot(machine, QuickSlot{action, slot}, dir); };

    assert(run(A::Load, 3).find("is empty") != std::string::npos && machine.state == 0);
    assert(run(A::UndoLoad, 0).find("Nothing to undo") != std::string::npos);

    machine.state = 11;
    assert(run(A::Save, 3).find("slot 3") != std::string::npos);
    assert(fs::exists(pom1::quickSlotPath(dir, 3)) && "the directory is made on the first save");
    machine.state = 22;
    assert(run(A::Save, 7).find("slot 7") != std::string::npos);
    machine.state = 33;                                    // unsaved work

    assert(run(A::Load, 3).find("undoes") != std::string::npos && machine.state == 11);
    assert(run(A::UndoLoad, 0).find("Undid") != std::string::npos && machine.state == 33 && "the unsaved work is back");
    assert(run(A::UndoLoad, 0).find("Undid") != std::string::npos && machine.state == 11 && "undo again redoes");
    assert(run(A::Load, 7).find("slot 7") != std::string::npos && machine.state == 22);
    assert(run(A::UndoLoad, 0).find("Undid") != std::string::npos && machine.state == 11);

    // A machine that cannot be saved is still loaded over — and says there is no undo.
    machine.failSave = true;
    assert(run(A::Save, 1).find("failed: disk full") != std::string::npos);
    assert(run(A::Load, 7).find("no undo") != std::string::npos && machine.state == 22);
    std::printf("[2] slots: save, load, undo, redo, and a load with no undo says so\n");

    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("quick_slots_smoke: OK\n");
    return 0;
}
