// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// DisasmListing — which addresses a disassembly listing shows, pure.
//
// 6502 code cannot be disassembled BACKWARDS: an instruction is 1 to 3 bytes
// and nothing marks where one starts. A listing that wants the PC in the middle
// of the window has to guess a start above it, walk forward and see whether the
// walk lands exactly on the PC. This is that search, kept out of the window so
// it is testable: instruction lengths come from a callable.
//
// [F] The rows above the anchor are a best guess — bytes that are data, or an
// instruction entered in its middle, decode to something. Settled by: nothing;
// only an execution trace knows where instructions really started.

#ifndef POM1_DISASM_LISTING_H
#define POM1_DISASM_LISTING_H

#include <cstdint>
#include <vector>

namespace pom1 {

/// The address `rowsBefore` instructions above `anchor`: the candidate start
/// whose forward walk lands exactly on `anchor` after the row count closest to
/// the one asked for. `anchor` itself when no walk lands on it.
template <class LengthOf>
uint16_t listingStart(uint16_t anchor, int rowsBefore, LengthOf&& lengthOf)
{
    if (rowsBefore <= 0) return anchor;
    uint16_t best = anchor;
    int bestMiss = 1 << 30;
    for (int back = rowsBefore * 3; back >= 1; --back) {
        if (back > anchor) continue;                       // never wrap below $0000
        uint16_t pc = static_cast<uint16_t>(anchor - back);
        int rows = 0;
        while (pc < anchor) {
            int len = lengthOf(pc);
            if (len < 1) len = 1;
            if (static_cast<int>(anchor - pc) < len) break;   // would step over the anchor
            pc = static_cast<uint16_t>(pc + len);
            ++rows;
        }
        if (pc != anchor) continue;
        const int miss = rows > rowsBefore ? rows - rowsBefore : rowsBefore - rows;
        if (miss < bestMiss) { bestMiss = miss; best = static_cast<uint16_t>(anchor - back); }
    }
    return best;
}

/// `rows` consecutive instruction addresses from `start`, stopping at $FFFF.
template <class LengthOf>
std::vector<uint16_t> listingRows(uint16_t start, int rows, LengthOf&& lengthOf)
{
    std::vector<uint16_t> out;
    unsigned pc = start;
    for (int i = 0; i < rows && pc <= 0xFFFF; ++i) {
        out.push_back(static_cast<uint16_t>(pc));
        int len = lengthOf(static_cast<uint16_t>(pc));
        pc += static_cast<unsigned>(len < 1 ? 1 : len);
    }
    return out;
}

} // namespace pom1

#endif // POM1_DISASM_LISTING_H
