// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud

// MemoryRangeText — File > Save Memory, as bytes. Pure: 64 KB in, a file image
// out. The controller copies under its lock and writes the result outside it.
#ifndef POM1_MEMORY_RANGE_TEXT_H
#define POM1_MEMORY_RANGE_TEXT_H

#include <cstdint>
#include <cstdio>
#include <string>

namespace pom1 {

/// `[start, end]` of `mem` (a full 64 KB image), both ends inclusive: raw bytes
/// when `binary`, otherwise the Woz Monitor dump the hex loader reads back —
/// `0300: A9 41 …`, sixteen bytes a line.
inline std::string formatMemoryRange(const uint8_t* mem, uint16_t start, uint16_t end,
                                     bool binary)
{
    std::string out;
    if (!mem || end < start) return out;
    if (binary) {
        out.assign(reinterpret_cast<const char*>(mem) + start,
                   static_cast<std::size_t>(end - start) + 1);
        return out;
    }
    // A 32-bit counter: with a 16-bit one, `a += 16` wraps past $FFFF to 0 and
    // an end address at or above $FFF0 loops forever, writing without bound.
    for (uint32_t a = start; a <= end; a += 16) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "%04X:", static_cast<unsigned>(a));
        out += buf;
        const uint32_t lineEnd = (a + 16 < static_cast<uint32_t>(end) + 1)
                                     ? a + 16 : static_cast<uint32_t>(end) + 1;
        for (uint32_t i = a; i < lineEnd; ++i) {
            std::snprintf(buf, sizeof buf, " %02X", static_cast<unsigned>(mem[i]));
            out += buf;
        }
        out += '\n';
    }
    return out;
}

}  // namespace pom1

#endif  // POM1_MEMORY_RANGE_TEXT_H
