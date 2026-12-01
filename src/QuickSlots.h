// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// QuickSlots — save and load the machine in one key.
//
//   Ctrl+Alt+Shift+1…9   save slot N
//   Ctrl+Alt+1…9         load slot N
//   Ctrl+Alt+0           undo the last quick load (again: redo it)
//
// Ported from POM2's `QuickSlots.h` (same author), without its session anchor:
// a slot here is an ordinary snapshot file, `quicksaves/slotN.snap`, written
// through the controller's own saveSnapshot — atomic, off `stateMutex`, and
// carrying whether the machine was running (SnapshotRunState.h).
//
// UNDO. A quick load replaces the machine: before it does, the machine as it
// stands is saved to `quicksaves/undo-last-load.snap`. Undo loads that —
// saving the current state there first, so a second undo redoes.
//
// THE CHORDS never reach the Apple-1: with Alt held the key map types nothing
// (Apple1KeyMap: a control chord is Ctrl WITHOUT Alt), and none is a
// CTRL+letter — the two rules a host shortcut must obey. `quick_slots_smoke`
// asserts both against the real key map.
//
// The chord and the paths are pure; `runQuickSlot` is a template so this header
// needs no controller type, and a test drives it with a fake.

#ifndef POM1_QUICK_SLOTS_H
#define POM1_QUICK_SLOTS_H

#include "Utf8Path.h"

#include <filesystem>
#include <string>

namespace pom1 {

struct QuickSlot {
    enum class Action { None, Save, Load, UndoLoad };
    Action action = Action::None;
    int    slot = 0;      // 1-9
};

// GLFW's values, mirrored (MainWindow_Keyboard.cpp static_asserts the mirror).
inline constexpr int kQuickKey0 = 48, kQuickKey9 = 57;
inline constexpr int kQuickModShift = 0x0001, kQuickModControl = 0x0002, kQuickModAlt = 0x0004,
                     kQuickModSuper = 0x0008;

/// What a key press asks of the quick slots, if anything.
constexpr QuickSlot quickSlotChord(int key, int mods)
{
    const int wanted = kQuickModControl | kQuickModAlt;
    if ((mods & (kQuickModControl | kQuickModAlt | kQuickModSuper)) != wanted) return {};
    if (key < kQuickKey0 || key > kQuickKey9) return {};
    const bool shift = (mods & kQuickModShift) != 0;
    if (key == kQuickKey0) return shift ? QuickSlot{} : QuickSlot{QuickSlot::Action::UndoLoad, 0};
    return {shift ? QuickSlot::Action::Save : QuickSlot::Action::Load, key - kQuickKey0};
}

inline std::filesystem::path quickSlotPath(const std::filesystem::path& dir, int slot)
{
    return dir / fsPath("slot" + std::to_string(slot) + ".snap");
}
inline std::filesystem::path quickUndoPath(const std::filesystem::path& dir)
{
    return dir / fsPath("undo-last-load.snap");
}

/// Carry a quick-slot request out. `Controller` needs saveSnapshot(path, error)
/// and loadSnapshot(path, error). Returns the sentence for the status bar.
template <class Controller>
std::string runQuickSlot(Controller& controller, QuickSlot request, const std::filesystem::path& dir)
{
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::string error;
    const std::string undo = utf8(quickUndoPath(dir));
    switch (request.action) {
    case QuickSlot::Action::Save: {
        const std::string path = utf8(quickSlotPath(dir, request.slot));
        return controller.saveSnapshot(path, error)
            ? "Quick save: slot " + std::to_string(request.slot) + " (" + path + ")"
            : "Quick save failed: " + error;
    }
    case QuickSlot::Action::Load: {
        const std::filesystem::path path = quickSlotPath(dir, request.slot);
        if (!std::filesystem::exists(path, ec))
            return "Quick load: slot " + std::to_string(request.slot) + " is empty";
        // The machine about to be replaced, kept for Undo. Failing to keep it
        // does not refuse the load: it only means there is nothing to undo to.
        const bool kept = controller.saveSnapshot(undo, error);
        if (!controller.loadSnapshot(utf8(path), error)) return "Quick load failed: " + error;
        return "Quick load: slot " + std::to_string(request.slot) +
               (kept ? " (Ctrl+Alt+0 undoes)" : " (no undo: the machine could not be saved first)");
    }
    case QuickSlot::Action::UndoLoad: {
        if (!std::filesystem::exists(fsPath(undo), ec)) return "Nothing to undo: no quick load yet";
        // Swap: the present goes where the past was, so undoing again redoes.
        const std::string present = undo + ".swap";
        const bool kept = controller.saveSnapshot(present, error);
        if (!controller.loadSnapshot(undo, error)) {
            std::filesystem::remove(fsPath(present), ec);
            return "Undo failed: " + error;
        }
        if (kept) std::filesystem::rename(fsPath(present), fsPath(undo), ec);
        return "Undid the last quick load (Ctrl+Alt+0 again redoes)";
    }
    case QuickSlot::Action::None:
        break;
    }
    return {};
}

} // namespace pom1

#endif // POM1_QUICK_SLOTS_H
