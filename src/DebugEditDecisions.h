// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud

// DebugEditDecisions — what a Memory Viewer edit turned into. Pure: no ImGui,
// no machine.
//
// A viewer edit is a DEPOSIT, exactly what `D012: C1` at the Woz Monitor
// prompt is: it goes out on the bus. That is deliberate and it stays — the
// control channel's `poke` and the DevBench rely on the same call, and on a
// 1976 machine a debugger that could not reach a device register would be the
// less faithful one. POM2 forbids such edits because an Apple II soft switch
// remaps memory under the debugger; nothing on the Apple-1 bus does that.
//
// What was wrong is that the viewer said nothing. Type a byte over a PIA
// register, a PROM or unpopulated memory and the cell simply snapped back, or
// a character appeared on the screen, with no word of why. So the write is
// read back, and when the byte is not what was typed the user is told where it
// went. The card registry describes whole WINDOWS (a 16 kB framebuffer
// included), not registers, so "is this a register?" cannot be asked of it
// without a parallel table; "did the byte land?" needs no table at all.
#ifndef POM1_DEBUG_EDIT_DECISIONS_H
#define POM1_DEBUG_EDIT_DECISIONS_H

#include <cstdint>
#include <cstdio>
#include <string>

namespace pom1::debugedit {

/// Did the deposited byte land in memory?
constexpr bool landed(uint8_t wanted, uint8_t readBack) { return wanted == readBack; }

/// What answers at `address` when it is not plain RAM — the parts of the map
/// that are always there. A plugged card is named generically: which one it is
/// depends on the machine, and the Hardware menu says.
constexpr const char* whatAnswers(uint16_t address)
{
    if (address >= 0xFF00)                      return "the Woz Monitor PROM";
    if (address >= 0xD000 && address <= 0xD0FF) return "the PIA (keyboard and display registers)";
    if (address >= 0xC100 && address <= 0xC1FF) return "the cassette interface PROM";
    if (address >= 0xC000 && address <= 0xC0FF) return "the cassette interface";
    return "a ROM, a card register or unpopulated memory";
}

/// The status line for an edit, or empty when it simply landed.
inline std::string editMessage(uint16_t address, uint8_t wanted, uint8_t readBack)
{
    if (landed(wanted, readBack)) return {};
    char buf[160];
    std::snprintf(buf, sizeof buf,
                  "$%04X: wrote $%02X on the bus, memory reads $%02X - %s answers there",
                  static_cast<unsigned>(address), static_cast<unsigned>(wanted),
                  static_cast<unsigned>(readBack), whatAnswers(address));
    return buf;
}

}  // namespace pom1::debugedit

#endif  // POM1_DEBUG_EDIT_DECISIONS_H
