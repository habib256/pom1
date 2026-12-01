// hex_dump_multi_zone_test.cpp -- pin Memory::loadHexDump multi-zone behaviour.
//
// games_chess Chess.txt is a Wozmon-hex dump that targets two disjoint memory
// zones: the lo block at $0280-$0DFF (renderer + game loop, ~3 KB) and the hi
// block at $E000-$EFFF (chess engine, ~3 KB). The lines look like:
//
//     0280: A9 5E A2 05 ...
//     ...
//     0DF0: 2E 0D 00 0D 20 3F 0D 00
//     E000: A2 00 8A 9D 00 EF E8 E0
//     ...
//     EAC0: EF 18 60
//     0280R
//
// The zone transition relies on the loader's "merged data + address" branch:
// the last byte of one line gets concatenated with the next line's address
// prefix (e.g. "00E000:") because getline strips the newline and lines are
// joined without a separator. If that merge regressed, the lo block would
// still load (the chess splash would render) but the engine at $E000 would be
// silently dropped, and JSR init_board would jump into stale BASIC ROM.
//
// This test asserts the lo + hi blocks both land in mem[] after loadHexDump
// on a synthetic 2-zone fixture (we don't depend on the games_chess artefact
// being present at test time).

// Memory.h forward-declares the cards it owns via unique_ptr to avoid
// a header avalanche; instantiating Memory here needs the full types so
// the unique_ptr destructors are emitted (same pattern as snapshot_smoke).
#include "TMS9918.h"      // IWYU pragma: keep
#include "Utf8Path.h"
#include "WiFiModem.h"    // IWYU pragma: keep
#include "TerminalCard.h" // IWYU pragma: keep
#include "A1IO_RTC.h"     // IWYU pragma: keep
#include "PR40Printer.h"  // IWYU pragma: keep
#include "Memory.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace {
// Use std::filesystem::temp_directory_path so the test runs on Windows CI
// (where /tmp doesn't exist) as well as Linux/macOS.
std::string fixturePath()
{
    auto p = std::filesystem::temp_directory_path()
           / "pom1_hex_dump_multi_zone.txt";
    return pom1::utf8(p);
}

void writeFixture(const std::string& path)
{
    std::ofstream f(pom1::fsPath(path));
    // lo block: 16 bytes at $0280
    f << "0280: A9 5E A2 05 20 90 0A 20\n"
         "0288: 77 0A 20 14 04 20 00 E0\n"
    // hi block: 16 bytes at $E000 (mimic the chess engine's first instructions
    // so the test is recognisably the same shape as the real artefact).
         "E000: A2 00 8A 9D 00 EF E8 E0\n"
         "E008: 80 D0 F8 A2 00 8A 29 F8\n"
         "0280R\n";
}
} // namespace

int main()
{
    const std::string path = fixturePath();
    writeFixture(path);

    Memory mem;
    uint16_t startAddr = 0;
    int bytes = 0;
    std::vector<std::pair<uint16_t, uint16_t>> zones;
    int rc = mem.loadHexDump(path.c_str(), startAddr, &bytes, &zones);
    assert(rc == 0 && "loadHexDump returned error on a well-formed 2-zone dump");
    assert(bytes == 32 && "expected 16 lo + 16 hi = 32 bytes loaded");
    assert(startAddr == 0x0280 && "run address should be $0280 (the trailing 0280R)");

    // Zone tracking: the file dialog uses this output to register one
    // loadedPrograms entry per disjoint zone. Without it the Memory Map
    // would draw a bogus contiguous band from $0280 to $0280+totalBytes-1
    // that runs through ROM space. Pin the exact endpoints so a future
    // refactor of the parser's address-flip logic can't regress this.
    assert(zones.size() == 2 && "expected one zone per disjoint address block");
    assert(zones[0].first == 0x0280 && zones[0].second == 0x028F);
    assert(zones[1].first == 0xE000 && zones[1].second == 0xE00F);

    const uint8_t* m = mem.getMemoryPointer();

    // Lo block intact at $0280..$028F.
    const uint8_t expectedLo[16] = {
        0xA9, 0x5E, 0xA2, 0x05, 0x20, 0x90, 0x0A, 0x20,
        0x77, 0x0A, 0x20, 0x14, 0x04, 0x20, 0x00, 0xE0
    };
    for (int i = 0; i < 16; ++i) {
        if (m[0x0280 + i] != expectedLo[i]) {
            std::fprintf(stderr, "Lo block mismatch at $%04X: got 0x%02X expected 0x%02X\n",
                         0x0280 + i, m[0x0280 + i], expectedLo[i]);
            return 1;
        }
    }

    // Hi block intact at $E000..$E00F. This is the load that the user reported
    // as missing — the test pins it explicitly so any regression in the merge
    // logic that handles the lo→hi transition fails loudly.
    const uint8_t expectedHi[16] = {
        0xA2, 0x00, 0x8A, 0x9D, 0x00, 0xEF, 0xE8, 0xE0,
        0x80, 0xD0, 0xF8, 0xA2, 0x00, 0x8A, 0x29, 0xF8
    };
    for (int i = 0; i < 16; ++i) {
        if (m[0xE000 + i] != expectedHi[i]) {
            std::fprintf(stderr, "Hi block mismatch at $%04X: got 0x%02X expected 0x%02X\n",
                         0xE000 + i, m[0xE000 + i], expectedHi[i]);
            std::fprintf(stderr, "  → high zone failed to load; loadHexDump merge regressed\n");
            return 1;
        }
    }

    std::printf("hex_dump_multi_zone: OK (lo=$0280, hi=$E000, run=$0280, %d bytes)\n", bytes);
    std::error_code ec;
    std::filesystem::remove(pom1::fsPath(path), ec);

    // Inline ':' group separator (regression for the "demos don't launch" bug).
    // Several bundled programs (mandelbrot-65, 2048, cat, cellular, 50th) are a
    // SINGLE line that groups data with a ':' every 8th byte:
    //     "0280:4C 5F 03 2E 2E 2C 27 5E:3D 2B 3A 3B 5B 2F 3C 2A:3F ..."
    // The trailing byte of each group ("5E", "2A", …) is DATA, and the ':' is a
    // separator — NOT an address. A too-loose guard (>=1 digit) read "5E" as
    // address $005E and scattered the whole program across zero page (zones in
    // the hundreds), so the first `JMP` derailed to $0000 and nothing rendered.
    // The rule: a hex token before ':' is an address only when it is >=3 digits
    // (real addresses here are 4; the merged data+addr case is >4). Pin that a
    // 1-2 digit token before ':' stays contiguous data.
    {
        const std::string sepPath = pom1::utf8((std::filesystem::temp_directory_path()
                                   / "pom1_hex_dump_inline_colon.txt"));
        {
            std::ofstream f(pom1::fsPath(sepPath));
            // 12 bytes at $0280, ':' after the 8th byte (value 0x5E) as a group
            // separator exactly like the shipped single-line demos.
            f << "0280:4C 5F 03 20 21 22 23 5E:3D 2B 3A 3B 0280R\n";
        }
        Memory memSep;
        uint16_t run = 0;
        int loaded = 0;
        std::vector<std::pair<uint16_t, uint16_t>> sepZones;
        assert(memSep.loadHexDump(sepPath.c_str(), run, &loaded, &sepZones) == 0);
        assert(run == 0x0280);
        assert(loaded == 12 && "all 12 bytes are data; the inner ':' is a separator");
        assert(sepZones.size() == 1 && "inline-':' data must stay ONE contiguous zone");
        assert(sepZones[0].first == 0x0280 && sepZones[0].second == 0x028B);
        const uint8_t expect[12] = {0x4C,0x5F,0x03,0x20,0x21,0x22,0x23,0x5E,
                                    0x3D,0x2B,0x3A,0x3B};
        for (int i = 0; i < 12; ++i)
            assert(memSep.memRead(static_cast<uint16_t>(0x0280 + i)) == expect[i] &&
                   "inline-':' byte landed at the wrong address (parser scattered it)");
        // The byte before the ':' must NOT have been mistaken for address $005E.
        assert(memSep.memRead(0x005E) == 0x00 && "0x5E was misread as address $005E");
        std::error_code ecSep;
        std::filesystem::remove(pom1::fsPath(sepPath), ecSep);
        std::printf("hex_dump_inline_colon: OK (single-line demo format, 1 zone)\n");
    }

    // Zero-page / short address still works when written UNAMBIGUOUSLY with >=3
    // digits (e.g. "040:"). This is the supported way to target page zero; a
    // 1-2 digit "40:" is data (see the inline-separator pin above).
    {
        const std::string zpPath = pom1::utf8((std::filesystem::temp_directory_path()
                                  / "pom1_hex_dump_zp_addr.txt"));
        {
            std::ofstream f(pom1::fsPath(zpPath));
            f << "040: FF A9 00 040R\n";
        }
        Memory memZp;
        uint16_t run = 0;
        int loaded = 0;
        assert(memZp.loadHexDump(zpPath.c_str(), run, &loaded, nullptr) == 0);
        assert(run == 0x0040);
        assert(loaded == 3);
        assert(memZp.memRead(0x0040) == 0xFF);
        assert(memZp.memRead(0x0041) == 0xA9);
        assert(memZp.memRead(0x0042) == 0x00);
        std::error_code ecZp;
        std::filesystem::remove(pom1::fsPath(zpPath), ecZp);
        std::printf("hex_dump_zp_addr: OK ($0040: FF A9 00 via 3-digit '040:')\n");
    }

    // Inline '#' comment (regression): '#' is documented as inline-strippable
    // alongside '//' and ';'. If it isn't stripped, hex-looking comment text
    // after it ("BADC0DE") tokenises as data bytes BA DC 0D and silently
    // corrupts $0301+. Assert only the byte before '#' loads.
    {
        const std::string hashPath = pom1::utf8((std::filesystem::temp_directory_path()
                                    / "pom1_hex_dump_hash_comment.txt"));
        {
            std::ofstream f(pom1::fsPath(hashPath));
            f << "# full-line hash comment ignored\n"
                 "0300: AB # BADC0DE inline hash must not become data\n"
                 "0301: CD\n";
        }
        Memory memHash;
        uint16_t run = 0;
        int loaded = 0;
        assert(memHash.loadHexDump(hashPath.c_str(), run, &loaded, nullptr) == 0);
        assert(loaded == 2 && "only AB and CD are data; the '#' comment must be stripped");
        assert(memHash.memRead(0x0300) == 0xAB);
        assert(memHash.memRead(0x0301) == 0xCD && "comment hex must not overwrite $0301");
        std::error_code ecHash;
        std::filesystem::remove(pom1::fsPath(hashPath), ecHash);
        std::printf("hex_dump_hash_comment: OK (inline '#' stripped)\n");
    }

    return 0;
}
