// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// apple1_terminal_smoke — the Apple-1 terminal section as a model, with no
// ImGui, no GL and no window: pom1::Apple1Terminal, which the desktop screen
// now inherits and which a headless export or a libretro core uses alone.
//
// This logic lived inside Screen_ImGui, which no test binary links: none of it
// was pinned. What is asserted here is what the desktop screen did.

#include "Apple1Terminal.h"
#include "ResourceLocator.h"
#include "SnapshotIO.h"
#include "Utf8Args.h"
#include "Utf8Path.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using pom1::Apple1Terminal;

namespace {

constexpr int W = Apple1Terminal::kColumns, H = Apple1Terminal::kRows;

/// A terminal past its power-on sequence, blank, cursor home.
void boot(Apple1Terminal& t)
{
    for (int i = 0; i < Apple1Terminal::kGarbageFrames + Apple1Terminal::kBlackScreenFrames; ++i)
        t.tickFrame();
    assert(!t.bootSequenceActive());
    t.clear();
}

void type(Apple1Terminal& t, const std::string& s) { for (const char c : s) t.onChar(c); }

std::string row(const Apple1Terminal& t, int y)
{
    const Apple1Terminal::Grid g = t.grid();
    return std::string(g.data() + y * W, static_cast<std::size_t>(W));
}

std::string trimmed(std::string s)
{
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

} // namespace

int main(int argc, char** argv)
{
    pom1::Utf8Args utf8Args(argc, argv);

    // ---- 1: the power-on sequence, counted in frames ----------------------------
    {
        Apple1Terminal t{Apple1Terminal::NoCharmap{}};
        assert(t.bootSequenceActive() && t.hasPendingOutput());
        assert(row(t, 0).substr(0, 6) == "_@_@_@" && row(t, 23).substr(34) == "_@_@_@");
        // The registers do not accept output yet: what the CPU prints is dropped.
        type(t, "HELLO");
        assert(row(t, 0).substr(0, 6) == "_@_@_@");
        // Every '@' blinks in phase; there is no cursor yet.
        assert(t.blinkOn() && t.effectiveGrid()[1] == '@');
        for (int i = 0; i < Apple1Terminal::kBlinkPeriodFrames / 2; ++i) t.tickFrame();
        assert(!t.blinkOn() && t.effectiveGrid()[1] == ' ' && t.effectiveGrid()[0] == '_');

        for (int i = Apple1Terminal::kBlinkPeriodFrames / 2; i < Apple1Terminal::kGarbageFrames; ++i) t.tickFrame();
        assert(trimmed(row(t, 0)).empty() && t.bootSequenceActive() && "CLRSCR: the black screen");
        type(t, "X");
        assert(trimmed(row(t, 0)).empty() && "still not accepting output");
        for (int i = 0; i < Apple1Terminal::kBlackScreenFrames; ++i) t.tickFrame();
        assert(!t.bootSequenceActive());
        assert(row(t, 0).find("APPLE I -- POM1 EMULATOR") != std::string::npos);
        assert(row(t, 3)[0] == '\\' && t.cursorX() == 0 && t.cursorY() == 4);

        // Without the banner: the bare Monitor prompt.
        Apple1Terminal bare{Apple1Terminal::NoCharmap{}};
        bare.setShowBanner(false);
        for (int i = 0; i < 180; ++i) bare.tickFrame();
        assert(row(bare, 0)[0] == '\\' && trimmed(row(bare, 0)).size() == 1 && bare.cursorY() == 1);

        // The desktop clock is the same clock: seconds become whole 60 Hz frames,
        // and a stalled host does not fast-forward the sequence by minutes.
        Apple1Terminal a{Apple1Terminal::NoCharmap{}}, b{Apple1Terminal::NoCharmap{}};
        for (int i = 0; i < 100; ++i) a.tickFrame();
        for (int i = 0; i < 1000; ++i) b.advanceSeconds(0.1 / 60.0);
        assert(a.phase().garbageFrames == b.phase().garbageFrames || a.phase().blackFrames == b.phase().blackFrames);
        assert(a.phase().blinkFrame == b.phase().blinkFrame);
        Apple1Terminal stalled{Apple1Terminal::NoCharmap{}};
        stalled.advanceSeconds(3600.0);
        assert(stalled.bootSequenceActive() && "one second at most per call");
        std::printf("[1] power-on: pattern, dropped output, CLRSCR, welcome - in frames\n");
    }

    // ---- 2: what the terminal does with a character -----------------------------
    {
        Apple1Terminal t{Apple1Terminal::NoCharmap{}};
        boot(t);
        type(t, "HELLO\rWORLD");
        assert(trimmed(row(t, 0)) == "HELLO" && trimmed(row(t, 1)) == "WORLD");
        assert(t.cursorX() == 5 && t.cursorY() == 1);

        // LF, BS and the other control codes do nothing at all: this is a shift
        // register, there is no cursor-left and no erase (github #38).
        type(t, std::string("\n\x08\x07\x1B", 4));
        assert(trimmed(row(t, 1)) == "WORLD" && t.cursorX() == 5 && t.cursorY() == 1);

        // The 2513 has 64 glyphs: lower case folds to upper, {|}~ to [\]^.
        t.clear();
        type(t, "abc{|}~");
        assert(trimmed(row(t, 0)) == "ABC[\\]^");

        // Column 40 wraps; row 24 scrolls, and the top line is gone.
        t.clear();
        type(t, std::string(41, 'A'));
        assert(row(t, 0) == std::string(40, 'A') && row(t, 1)[0] == 'A' && t.cursorY() == 1);
        t.clear();
        for (int y = 0; y < H; ++y) { type(t, std::string(1, static_cast<char>('A' + y))); if (y < H - 1) t.onChar('\r'); }
        assert(row(t, 0)[0] == 'A' && row(t, 23)[0] == 'X');
        t.onChar('\r');
        assert(row(t, 0)[0] == 'B' && row(t, 22)[0] == 'X' && trimmed(row(t, 23)).empty());
        assert(t.cursorY() == 23 && t.cursorX() == 0);

        // The cursor is a blinking '@' drawn over the cell, and can be hidden.
        t.clear();
        while (!t.blinkOn()) t.tickFrame();
        assert(t.effectiveGrid(true)[0] == '@' && t.effectiveGrid(false)[0] == ' ' && t.grid()[0] == ' ');
        while (t.blinkOn()) t.tickFrame();
        assert(t.effectiveGrid(true)[0] == ' ');
        assert(t.text().size() == static_cast<std::size_t>(H * (W + 1)) && t.text()[W] == '\n');

        assert(t.takeDirty() && !t.takeDirty());
        t.onChar('Z');
        assert(t.hasPendingOutput() && t.takeDirty());
        std::printf("[2] characters: CR, dropped controls, the 64-glyph fold, wrap, scroll, cursor\n");
    }

    // ---- 3: the snapshot format is the one Screen_ImGui wrote ---------------------
    {
        Apple1Terminal t{Apple1Terminal::NoCharmap{}};
        boot(t);
        for (int y = 0; y < H + 3; ++y) { type(t, "LINE"); t.onChar('\r'); }   // topRow != 0
        type(t, "HERE");
        pom1::SnapshotWriter saved;
        t.serialize(saved);
        const std::vector<uint8_t> blob = saved.takeBuffer();

        // Rebuilt by hand, field by field: U16 topRow, cursorX, cursorY, length, bytes.
        pom1::SnapshotWriter legacy;
        legacy.writeU16(4);                       // 27 newlines on 24 rows: scrolled 4 times
        legacy.writeU16(4);
        legacy.writeU16(23);
        legacy.writeU16(static_cast<uint16_t>(W * H));
        std::vector<char> raw(static_cast<std::size_t>(W * H), ' ');
        const Apple1Terminal::Grid g = t.grid();
        for (int y = 0; y < H; ++y)               // stored rotated: logical row y is buffer row (4+y)%24
            std::memcpy(raw.data() + ((4 + y) % H) * W, g.data() + y * W, static_cast<std::size_t>(W));
        legacy.writeBytes(raw.data(), raw.size());
        assert(blob == legacy.takeBuffer() && "byte-identical to the layout existing snapshots carry");

        // And it reads back — into a terminal still in its power-on sequence,
        // which a restore cancels: the restored screen is a running machine's.
        Apple1Terminal other{Apple1Terminal::NoCharmap{}};
        assert(other.bootSequenceActive());
        pom1::SnapshotReader reader(blob);
        other.deserialize(reader);
        assert(!other.bootSequenceActive());
        assert(other.grid() == t.grid() && other.cursorX() == 4 && other.cursorY() == 23);
        other.onChar('!');
        assert(row(other, 23).substr(0, 5) == "HERE!");
        std::printf("[3] snapshot: the legacy byte layout, and a restore that cancels the boot phase\n");
    }

    // ---- 4: the rasteriser ----------------------------------------------------------
    {
        // A synthetic ROM: 'A' lights bit 1 of row 0 and bit 6 of row 7.
        std::vector<uint8_t> rom(128 * 8, 0);
        rom['A' * 8 + 0] = 0x02;
        rom['A' * 8 + 7] = 0x40;
        Apple1Terminal t{Apple1Terminal::NoCharmap{}};
        assert(!t.charmapLoaded());
        assert(!t.setCharmap(rom.data(), 100) && t.setCharmap(rom.data(), rom.size()) && t.charmapLoaded());
        boot(t);
        t.setCursorPosition(2, 1);
        t.onChar('A');

        std::vector<uint32_t> fb(static_cast<std::size_t>(Apple1Terminal::kRasterWidth) * Apple1Terminal::kRasterHeight, 0xDEADBEEF);
        t.render(fb.data(), /*showCursor=*/false);
        const auto px = [&fb](int x, int y) { return fb[static_cast<std::size_t>(y) * Apple1Terminal::kRasterWidth + x]; };
        int lit = 0;
        for (const uint32_t p : fb) lit += p == Apple1Terminal::kDotOn;
        assert(lit == 2 && "exactly the two dots of the glyph");
        // Cell (2,1) starts at dot (14, 8); the glyph is inset by one dot.
        assert(px(14 + 1 + 0, 8 + 0) == Apple1Terminal::kDotOn && "bit 1 is the first glyph column");
        assert(px(14 + 1 + 5, 8 + 7) == Apple1Terminal::kDotOn && "bit 6: the 6th dot, still inside the 7-dot cell");
        assert(px(0, 0) == Apple1Terminal::kDotOff);

        // The DRAM refresh dots: a 1x2 dash at the right edge of every other
        // character, at the bottom of each row; never over a lit dot.
        std::vector<uint32_t> dots(fb.size());
        t.render(dots.data(), false, /*bakeRefreshDots=*/true);
        int dashes = 0;
        for (const uint32_t p : dots) dashes += p == Apple1Terminal::kRefreshDot;
        assert(dashes == 24 * 20 * 2);
        assert(dots[static_cast<std::size_t>(5) * Apple1Terminal::kRasterWidth + 6] == Apple1Terminal::kRefreshDot);
        std::vector<uint32_t> again(fb.size());
        t.render(again.data(), false, true);
        assert(again == dots && "same inputs, same pixels");
        std::printf("[4] rasteriser: glyph dots, the 6th dot, refresh dashes - 280x192, deterministic\n");
    }

    // ---- 5: the shipped character ROM ---------------------------------------------------
    {
        const std::string root = argc > 1 ? argv[1] : ".";
        Apple1Terminal t{pom1::ResourceLocator::rootedAt(pom1::fsPath(root))};
        if (!t.charmapLoaded()) {
            std::fprintf(stderr, "roms/charmap.rom not found under %s\n", root.c_str());
            return 1;
        }
        boot(t);
        type(t, "APPLE 1");
        std::vector<uint32_t> fb(static_cast<std::size_t>(Apple1Terminal::kRasterWidth) * Apple1Terminal::kRasterHeight);
        t.render(fb.data(), false);
        int lit = 0, outside = 0;
        for (int y = 0; y < Apple1Terminal::kRasterHeight; ++y)
            for (int x = 0; x < Apple1Terminal::kRasterWidth; ++x)
                if (fb[static_cast<std::size_t>(y) * Apple1Terminal::kRasterWidth + x] == Apple1Terminal::kDotOn) {
                    ++lit;
                    if (y >= 8 || x >= 7 * 7) ++outside;
                }
        std::printf("[5] shipped charmap: \"APPLE 1\" lights %d dots\n", lit);
        assert(lit > 40 && outside == 0 && "seven characters, all in their cells, nothing elsewhere");
    }

    std::printf("apple1_terminal_smoke: OK\n");
    return 0;
}
