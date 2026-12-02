// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// MachineLayoutFiles — where a machine's window arrangement is kept, and how
// what earlier versions kept becomes that. File plumbing only: what a layout
// IS — its format, its names, the conversion of two legacy files into one
// snapshot — is UserLayouts.h, pure and tested (`user_layouts`); the main
// window's line is WindowGeometry.h. No ImGui, no GLFW.
//
// Deliberately not a MainWindow_* file, and header-only (inline): the window
// only calls these.
//
//   ini/layouts/_machine-NN.pom1layout   a machine's arrangement, today
//   ini/imgui_preset_NN.ini + ini/preset_NN.size
//                                        the same, before 1.9.9: converted
//                                        ONCE by migrateLegacyMachine, removed
//                                        only after the new file is written
//   ini_defaults/imgui_preset_NN.ini + preset_NN.size
//                                        the factory arrangements, shipped in
//                                        that older shape and read through the
//                                        same converter (seedMachineFromDefaults)

#ifndef POM1_MACHINE_LAYOUT_FILES_H
#define POM1_MACHINE_LAYOUT_FILES_H

#include "FileBytes.h"
#include "Logger.h"
#include "MachinePresets.h"
#include "ResourceLocator.h"
#include "UserLayouts.h"
#include "Utf8Path.h"
#include "WindowGeometry.h"

#include <cstdio>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace pom1::machinelayout {

using pom1::wingeom::OsWindowGeom;

// A machine's arrangement is ONE layout file in the layouts folder
// (UserLayouts.h: `_machine-NN.pom1layout`) — ImGui's settings text, which
// windows are open, and the main window's line. Versions before 1.9.9 kept it
// in two files beside it; the two functions below name those, for the one-time
// conversion (migrateLegacyMachine) and for the shipped ini_defaults/ seeds,
// which keep that shape.
inline const std::string kLayoutsDir = "ini/layouts";

inline std::string legacyIniName(int idx)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "imgui_preset_%02d.ini", idx);
    return std::string(buf);
}

inline std::string legacySizeName(int idx)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "preset_%02d.size", idx);
    return std::string(buf);
}

/** Shipped under repo `ini_defaults/` (tracked in git) — the curated factory
 *  layout baseline for every preset on a fresh, config-less install. Resolved
 *  through POM1's single search order (`ResourceLocator.h`): cwd-relative
 *  first (dev: repo root or `build/`), then exe-relative so the packaged
 *  builds find it regardless of working directory — <exe>/ini_defaults/,
 *  macOS <exe>/../Resources/, AppImage <exe>/../share/POM1/. */
inline std::string findIniDefaultsFile(const char* basename)
{
    // This function used to spell out that whole order by hand — four cwd
    // prefixes, then executableDirectory() plus the macOS Resources/ and
    // AppImage share/POM1/ layouts. It IS ResourceLocator's order, so it is now
    // ResourceLocator's copy of it.
    return pom1::utf8(pom1::ResourceLocator::defaultLocator()
        .find(std::string("ini_defaults/") + basename));
}

/// A whole small text file, or "" (absent, unreadable, or absurdly large).
inline std::string readSmallText(const std::string& path)
{
    std::vector<uint8_t> bytes;
    std::string error;
    if (path.empty() || !pom1::readFileBounded(path, pom1::userlayouts::kMaxBytes, "window layout", bytes, error)) return {};
    return std::string(bytes.begin(), bytes.end());
}

inline bool readMachine(int idx, pom1::userlayouts::Snapshot& s)
{
    std::string error;
    return pom1::userlayouts::loadMachine(kLayoutsDir, idx, s, error);
}

inline bool writeMachine(int idx, pom1::userlayouts::Snapshot s)
{
    s.name = pom1::machinePresetName(idx);
    std::string error;
    if (pom1::userlayouts::saveMachine(kLayoutsDir, idx, s, error)) return true;
    pom1::log().warn("Layout", error);
    return false;
}

/// Fill what machine `idx`'s layout lacks from the curated ini_defaults/ seed
/// (two files, the shape every earlier POM1 shipped). `haveIni` / `haveSize`
/// say what the layout holds afterwards.
inline void seedMachineFromDefaults(int idx, bool& haveIni, bool& haveSize)
{
    pom1::userlayouts::Snapshot s;
    readMachine(idx, s);
    haveIni = !s.ini.empty();
    haveSize = !s.os.empty();
    if (haveIni && haveSize) return;
    pom1::userlayouts::Snapshot seed;
    const std::string ini = haveIni ? s.ini : readSmallText(findIniDefaultsFile(legacyIniName(idx).c_str()));
    const std::string size = haveSize ? s.os : readSmallText(findIniDefaultsFile(legacySizeName(idx).c_str()));
    if (!pom1::userlayouts::fromLegacy(ini, size, "", seed)) return;     // no arrangement at all: nothing to write
    haveIni = true;
    haveSize = !seed.os.empty();
    writeMachine(idx, seed);
}

/// Once: the two files an earlier POM1 kept for this machine become its layout
/// file, and go. A layout file that already exists wins — it is the newer.
inline void migrateLegacyMachine(int idx)
{
    const std::string iniPath = "ini/" + legacyIniName(idx), sizePath = "ini/" + legacySizeName(idx);
    std::error_code ec;
    if (!std::filesystem::exists(pom1::fsPath(iniPath), ec) && !std::filesystem::exists(pom1::fsPath(sizePath), ec)) return;
    pom1::userlayouts::Snapshot existing, legacy;
    bool carried = readMachine(idx, existing);
    if (!carried && pom1::userlayouts::fromLegacy(readSmallText(iniPath), readSmallText(sizePath), "", legacy))
        carried = writeMachine(idx, legacy);
    if (!carried) return;                 // could not be carried over: the old files stay
    std::filesystem::remove(pom1::fsPath(iniPath), ec);
    std::filesystem::remove(pom1::fsPath(sizePath), ec);
    pom1::log().info("Layout", "machine " + std::to_string(idx) + ": layout moved to " +
                               pom1::userlayouts::pathOf(kLayoutsDir, pom1::userlayouts::machineStem(idx)));
}

// The main window's line of a machine's layout, read and written through
// WindowGeometry (pure, tested): this is only where it is kept.
inline bool loadSizeFile(int idx, OsWindowGeom& g)
{
    pom1::userlayouts::Snapshot s;
    if (!readMachine(idx, s) || s.os.empty()) return false;
    std::istringstream line(s.os);
    return pom1::wingeom::parseSizeSidecar(line, g);
}

inline bool saveSizeFile(int idx, const OsWindowGeom& g)
{
    // The main window's line goes INTO the machine's layout, beside the
    // arrangement already there (a layout with no arrangement is not one).
    pom1::userlayouts::Snapshot s;
    if (!readMachine(idx, s)) return false;
    std::ostringstream line;
    if (!pom1::wingeom::writeSizeSidecar(line, g)) return false;
    s.os = line.str();
    s.w = g.w; s.h = g.h;
    return writeMachine(idx, s);
}

} // namespace pom1::machinelayout

#endif // POM1_MACHINE_LAYOUT_FILES_H
