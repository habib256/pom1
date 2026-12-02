// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// AccessHeat — the recording behind Windows ▸ Tools ▸ Memory Heatmap.
//
// For every byte of the 64 KB: when it was last read, written and executed,
// how many times, and which instruction made the last read and the last write.
// Pure: no Memory, no CPU, no UI. The CPU feeds it from its two bus functions
// (M6502::busRead / busWrite) while it holds a pointer to one, and holds none
// while the heatmap window is not drawn — one predicted branch per access.
//
// The tool is fenarinarsa's (Cyril Lambin), written into French Touch's
// AppleWin fork; POM2 rewrote it (MemoryHeatmap.h there) and this is POM2's
// model cut down to the Apple-1: one flat 64 KB, no banks.
//
// TIME is the recording's own clock: the CPU cycles run while it was attached,
// in units of 256 cycles. It never goes back — a rewind or a snapshot restore
// changes the machine, not what was observed — so a stamp is never "from the
// future". An access made by a replay that is not the program running (Step
// Back) is not recorded: the CPU is handed no recording for its duration.
//
// EXECUTED means "fetched as part of an instruction": the opcode and its
// operand bytes. The CPU tells them from data reads by the address — a fetch
// reads the byte the program counter just stepped over.

#ifndef POM1_ACCESS_HEAT_H
#define POM1_ACCESS_HEAT_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pom1 {

struct AccessHeat {
    enum Kind : int { Read = 0, Write = 1, Exec = 2 };
    static constexpr int kKinds = 3;
    static constexpr int kStampShift = 8;        // a stamp = (cycles >> 8) + 1; 0 = never
    static constexpr std::size_t kBytes = 0x10000;

    std::array<std::vector<uint32_t>, kKinds> stamp;   // 0 = never
    std::array<std::vector<uint32_t>, kKinds> count;   // saturating
    /// The PC of the instruction that made the last read ([0]) / write ([1]).
    std::array<std::vector<uint16_t>, 2> who;
    uint64_t cycles = 0;     // CPU cycles run while recording
    uint16_t pc = 0;         // the instruction running (set by the CPU)

    AccessHeat()
    {
        for (auto& v : stamp) v.assign(kBytes, 0);
        for (auto& v : count) v.assign(kBytes, 0);
        for (auto& v : who) v.assign(kBytes, 0);
    }

    /// Forget everything recorded, in place: the CPU may hold the pointer.
    void clear()
    {
        for (auto& v : stamp) std::fill(v.begin(), v.end(), 0u);
        for (auto& v : count) std::fill(v.begin(), v.end(), 0u);
        for (auto& v : who) std::fill(v.begin(), v.end(), uint16_t{0});
    }

    uint32_t now() const { return static_cast<uint32_t>(cycles >> kStampShift) + 1u; }

    void note(Kind kind, uint16_t address)
    {
        const auto k = static_cast<std::size_t>(kind);
        stamp[k][address] = now();
        uint32_t& n = count[k][address];
        if (n != UINT32_MAX) ++n;
        if (kind != Exec) who[k][address] = pc;
    }
};

} // namespace pom1

#endif // POM1_ACCESS_HEAT_H
