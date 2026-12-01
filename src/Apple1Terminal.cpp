// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// Apple1Terminal — see the header. The logic below is Screen_ImGui's, moved:
// the comments that carry hardware facts came with it.

#include "Apple1Terminal.h"

#include "FileBytes.h"
#include "PomVersion.h"   // POM1_VERSION_STRING (generated from VERSION)
#include "ResourceLocator.h"
#include "SnapshotIO.h"
#include "Utf8Path.h"

#include <algorithm>
#include <cmath>

namespace pom1 {

namespace {

// Glyph pixels live in bits 1..6 of each ROM byte, so scan 6 columns when
// rasterising. Almost every glyph fits in bits 1..5 (the nominal 5-wide font),
// but '_' ($5F, row7 = $7E) and the control block ($01, never displayed) set
// bit 6 — a 6th dot a 5-column scan silently clips. Dot 6 lands on the last
// column of the 7-dot cell (kGlyphXOffset 1 + 6 = 7), so it stays in-cell and
// in-bounds; glyphs without bit 6 are unaffected.
constexpr int kGlyphBits = 6;

} // namespace

Apple1Terminal::Apple1Terminal(NoCharmap)
{
    std::lock_guard<std::mutex> lock(mutex_);
    initializeScreenLocked();
}

Apple1Terminal::Apple1Terminal(const ResourceLocator& locator)
{
    loadCharmap(locator);
    std::lock_guard<std::mutex> lock(mutex_);
    initializeScreenLocked();
}

Apple1Terminal::Apple1Terminal() : Apple1Terminal(ResourceLocator::defaultLocator()) {}

bool Apple1Terminal::loadCharmap(const ResourceLocator& locator)
{
    for (const char* rel : {"roms/charmap.rom", "charmap.rom"}) {
        const std::filesystem::path found = locator.find(rel);
        if (found.empty()) continue;
        std::vector<uint8_t> bytes;
        std::string error;
        if (readFileBounded(utf8(found), 1 << 16, "character ROM", bytes, error) &&
            setCharmap(bytes.data(), bytes.size()))
            return true;
    }
    glyphs_.clear();
    return false;
}

bool Apple1Terminal::setCharmap(const uint8_t* bytes, std::size_t size)
{
    if (!bytes || size < static_cast<std::size_t>(kGlyphCount * kGlyphBytes)) return false;
    std::vector<Glyph> glyphs(static_cast<std::size_t>(kGlyphCount));
    for (int g = 0; g < kGlyphCount; ++g)
        std::copy_n(bytes + g * kGlyphBytes, kGlyphBytes, glyphs[static_cast<std::size_t>(g)].begin());
    std::lock_guard<std::mutex> lock(mutex_);
    glyphs_.swap(glyphs);
    dirty_ = true;
    return true;
}

// ── Power-on sequence ───────────────────────────────────────────────────────

void Apple1Terminal::initializeScreenLocked()
{
    // Real Apple-1 power-on screen pattern — empirical observation by
    // Claudio Parmigiani (P-LAB, long-time Original Apple-1 restorer):
    // the Signetics 2504 dynamic shift registers always settle into the
    // same alternating state, producing "_@_@_@..." on every line with
    // all '@' glyphs blinking in phase at the NE555 cursor rate until
    // CLRSCR wipes the registers. Never random — always this exact
    // pattern on every real machine he's worked on since 2010.
    topRow_ = 0;
    cursorX_ = 0;
    cursorY_ = 0;
    for (int i = 0; i < kCellCount; ++i)
        buffer_[static_cast<std::size_t>(i)] = ((i % kColumns) & 1) ? '@' : '_';
    phase_.garbageFrames = kGarbageFrames;
    phase_.blackFrames = -1;
    dirty_ = true;
}

void Apple1Terminal::autoClearAndWelcomeLocked()
{
    std::fill(buffer_.begin(), buffer_.end(), ' ');
    topRow_ = 0;
    const auto centre = [this](int row, const std::string& text) {
        const int startX = (kColumns - static_cast<int>(text.size())) / 2;
        for (std::size_t i = 0; i < text.size() && startX + static_cast<int>(i) < kColumns; ++i)
            if (startX + static_cast<int>(i) >= 0)
                buffer_[static_cast<std::size_t>(bufferIndex(row, startX + static_cast<int>(i)))] = text[i];
    };
    if (showBanner_) {
        centre(0, "APPLE I -- POM1 EMULATOR");
        centre(1, "Version " POM1_VERSION_STRING);
        buffer_[static_cast<std::size_t>(bufferIndex(3, 0))] = '\\';
        cursorX_ = 0;
        cursorY_ = 4;
    } else {
        buffer_[static_cast<std::size_t>(bufferIndex(0, 0))] = '\\';
        cursorX_ = 0;
        cursorY_ = 1;
    }
    dirty_ = true;
}

void Apple1Terminal::resetDisplay()
{
    // Reachable via hardReset() on the emulation thread (a TerminalCard telnet
    // hard reset) while the frontend reads the grid: hence the lock.
    std::lock_guard<std::mutex> lock(mutex_);
    initializeScreenLocked();
}

void Apple1Terminal::setShowBanner(bool show)
{
    std::lock_guard<std::mutex> lock(mutex_);
    showBanner_ = show;
}

// ── Clock ───────────────────────────────────────────────────────────────────

void Apple1Terminal::tickFrameLocked()
{
    phase_.blinkFrame = (phase_.blinkFrame + 1) % kBlinkPeriodFrames;
    // Boot sequence: garbage → black screen → welcome.
    if (phase_.garbageFrames > 0) {
        if (--phase_.garbageFrames == 0) {
            phase_.garbageFrames = -1;
            clearLocked();                           // CLRSCR
            phase_.blackFrames = kBlackScreenFrames;
        }
    } else if (phase_.blackFrames > 0) {
        if (--phase_.blackFrames == 0) {
            phase_.blackFrames = -1;
            autoClearAndWelcomeLocked();
        }
    }
}

void Apple1Terminal::tickFrame()
{
    std::lock_guard<std::mutex> lock(mutex_);
    tickFrameLocked();
}

void Apple1Terminal::advanceSeconds(double seconds)
{
    if (!(seconds > 0.0)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    // A host that stalls (a dragged window, a breakpoint in the frontend) must
    // not fast-forward the boot sequence by minutes: one second at most.
    secondsCarry_ += std::min(seconds, 1.0);
    const double frame = 1.0 / kFramesPerSecond;
    while (secondsCarry_ >= frame) {
        secondsCarry_ -= frame;
        tickFrameLocked();
    }
}

Apple1Terminal::Phase Apple1Terminal::phase() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return phase_;
}

void Apple1Terminal::setPhase(const Phase& p)
{
    std::lock_guard<std::mutex> lock(mutex_);
    phase_.garbageFrames = p.garbageFrames > 0 ? std::min(p.garbageFrames, kGarbageFrames) : -1;
    phase_.blackFrames = p.blackFrames > 0 ? std::min(p.blackFrames, kBlackScreenFrames) : -1;
    phase_.blinkFrame = ((p.blinkFrame % kBlinkPeriodFrames) + kBlinkPeriodFrames) % kBlinkPeriodFrames;
    dirty_ = true;
}

bool Apple1Terminal::bootSequenceActive() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return phase_.garbageFrames > 0 || phase_.blackFrames > 0;
}

bool Apple1Terminal::blinkOn() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return phase_.blinkFrame < kBlinkPeriodFrames / 2;
}

bool Apple1Terminal::hasPendingOutput() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return dirty_ || phase_.garbageFrames > 0 || phase_.blackFrames > 0;
}

bool Apple1Terminal::takeDirty()
{
    std::lock_guard<std::mutex> lock(mutex_);
    const bool was = dirty_;
    dirty_ = false;
    return was;
}

// ── Writing ─────────────────────────────────────────────────────────────────

void Apple1Terminal::writeChar(char c)
{
    std::lock_guard<std::mutex> lock(mutex_);
    writeCharLocked(c);
}

void Apple1Terminal::writeCharLocked(char c)
{
    // During the power-on pattern and CLRSCR phases, the real Apple-1 shift
    // registers are not yet accepting CPU output (the 6502 hasn't been reset
    // or is still stabilising). Drop anything the CPU prints so it cannot
    // overwrite the "_@_@_@..." pattern or the lonely blinking '@'. The '\'
    // of the Woz Monitor prompt is re-injected at the welcome phase.
    if (phase_.garbageFrames > 0 || phase_.blackFrames > 0) return;
    // Real Apple-1 display (Signetics 2513 char ROM + 74LS-based counter logic):
    //   $8D (CR) — hardware newline. $8A (LF) — no glyph, no cursor action: silently
    //   dropped. Same for other control codes ($01-$1F minus CR). Treating LF as a
    //   newline here would double-count every CRLF pair emitted by the microSD ROM
    //   when it prints file contents (observed: extra blank line after HELP output,
    //   confirmed against Claudio Parmigiani's real Apple-1 photo 2026-04-15).
    //   $08 (BS) is one of those dropped control codes and NOT a destructive
    //   backspace: the terminal section is a shift-register display whose 74LS
    //   counters only advance, wrap, scroll and CR — there is no cursor-left and
    //   no way to blank a cell already shifted in (github #38). Erasing on screen
    //   is a thing no Apple-1 could do. Both line editors stay correct without it:
    //   the Woz Monitor's backspace char is '_' ($DF), which it ECHOes as a
    //   visible glyph before doing BACKSPACE:DEY on the input index, and
    //   Applesoft Lite's Ctrl-H edits its buffer while the screen keeps the text.
    if (c == '\r') {
        newLineLocked();
    } else if (static_cast<unsigned char>(c) >= 0x20) {
        unsigned char glyphCode = static_cast<unsigned char>(c) & 0x7F;
        // Apple-1 display fold: the Signetics 2513 char ROM has only 64 glyphs
        // addressable via 6 bits. The Woz schematic drops bit 5 whenever bit 6
        // is set, so $60-$7F fold down to $40-$5F — lowercase letters render as
        // uppercase, {|}~DEL as [\]^_. Confirmed against Claudio Parmigiani's
        // real Apple-1 photo 2026-04-15 of HELP LS (source file LS.TXT is mixed
        // case but the real display shows all caps).
        if (glyphCode & 0x40) glyphCode &= 0xDF;
        if (cursorX_ >= kColumns) newLineLocked();
        buffer_[static_cast<std::size_t>(bufferIndex(cursorY_, cursorX_))] = static_cast<char>(glyphCode);
        cursorX_++;
    }
    dirty_ = true;
}

void Apple1Terminal::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    clearLocked();
}

void Apple1Terminal::clearLocked()
{
    std::fill(buffer_.begin(), buffer_.end(), ' ');
    topRow_ = 0;
    cursorX_ = 0;
    cursorY_ = 0;
    dirty_ = true;
}

void Apple1Terminal::setCursorPosition(int x, int y)
{
    std::lock_guard<std::mutex> lock(mutex_);
    cursorX_ = (x >= 0 && x < kColumns) ? x : 0;
    cursorY_ = (y >= 0 && y < kRows) ? y : 0;
    dirty_ = true;
}

void Apple1Terminal::scrollUpLocked()
{
    // Clear the row that is about to become the new bottom line.
    const int newBottomRow = topRow_;   // current top becomes the recycled bottom
    for (int x = 0; x < kColumns; ++x)
        buffer_[static_cast<std::size_t>(newBottomRow * kColumns + x)] = ' ';
    topRow_ = (topRow_ + 1) % kRows;
    dirty_ = true;
}

void Apple1Terminal::newLineLocked()
{
    cursorX_ = 0;
    cursorY_++;
    if (cursorY_ >= kRows) {
        scrollUpLocked();
        cursorY_ = kRows - 1;
    }
}

// ── Snapshot hooks ──────────────────────────────────────────────────────────
// The text grid (content + scroll + cursor), so rewind / save-state restore the
// VISIBLE Apple-1 screen, not just RAM. The byte layout is the one Screen_ImGui
// wrote and must not change: existing snapshots carry it.

void Apple1Terminal::serialize(SnapshotWriter& w) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    w.writeU16(static_cast<uint16_t>(topRow_));
    w.writeU16(static_cast<uint16_t>(cursorX_));
    w.writeU16(static_cast<uint16_t>(cursorY_));
    w.writeU16(static_cast<uint16_t>(buffer_.size()));
    w.writeBytes(buffer_.data(), buffer_.size());
}

void Apple1Terminal::deserialize(SnapshotReader& r)
{
    std::lock_guard<std::mutex> lock(mutex_);
    topRow_  = static_cast<int>(r.readU16());
    cursorX_ = static_cast<int>(r.readU16());
    cursorY_ = static_cast<int>(r.readU16());
    const uint16_t n = r.readU16();
    if (n > 0 && static_cast<std::size_t>(n) == buffer_.size()) {
        r.readBytes(buffer_.data(), n);
    } else if (n > 0) {
        // Size mismatch (foreign build) — consume the bytes to stay in sync.
        std::vector<char> tmp(n);
        r.readBytes(tmp.data(), n);
    }
    // Defensive clamp so a corrupt blob can't drive bufferIndex() out of range.
    if (topRow_  < 0 || topRow_  >= kRows)    topRow_  = 0;
    if (cursorX_ < 0 || cursorX_ >= kColumns) cursorX_ = 0;
    if (cursorY_ < 0 || cursorY_ >= kRows)    cursorY_ = 0;
    // A restored screen is a running machine's: cancel any boot-phase overlay.
    dirty_ = true;
    phase_.garbageFrames = -1;
    phase_.blackFrames = -1;
}

// ── Views ───────────────────────────────────────────────────────────────────

Apple1Terminal::Grid Apple1Terminal::grid() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    Grid out{};
    for (int y = 0; y < kRows; ++y)
        for (int x = 0; x < kColumns; ++x)
            out[static_cast<std::size_t>(y * kColumns + x)] =
                buffer_[static_cast<std::size_t>(bufferIndex(y, x))];
    return out;
}

Apple1Terminal::Grid Apple1Terminal::effectiveGridLocked(bool showCursor) const
{
    // During the power-on pattern phase, every '@' blinks in phase with the
    // cursor clock (shift-register initial state described by C. Parmigiani).
    // The cursor itself is not yet active — CLRSCR hasn't wiped the registers
    // to place the lonely '@' at (0,0), so the per-cell cursor is suppressed.
    const bool powerOn = phase_.garbageFrames > 0;
    const bool blink = phase_.blinkFrame < kBlinkPeriodFrames / 2;
    Grid out{};
    for (int y = 0; y < kRows; ++y) {
        for (int x = 0; x < kColumns; ++x) {
            char c = buffer_[static_cast<std::size_t>(bufferIndex(y, x))];
            if (!powerOn && showCursor && blink && x == cursorX_ && y == cursorY_) c = '@';
            if (powerOn && !blink && c == '@') c = ' ';
            out[static_cast<std::size_t>(y * kColumns + x)] = c;
        }
    }
    return out;
}

Apple1Terminal::Grid Apple1Terminal::effectiveGrid(bool showCursor) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return effectiveGridLocked(showCursor);
}

int Apple1Terminal::cursorX() const { std::lock_guard<std::mutex> lock(mutex_); return cursorX_; }
int Apple1Terminal::cursorY() const { std::lock_guard<std::mutex> lock(mutex_); return cursorY_; }

std::string Apple1Terminal::text() const
{
    const Grid g = grid();
    std::string out;
    out.reserve(static_cast<std::size_t>(kRows * (kColumns + 1)));
    for (int y = 0; y < kRows; ++y) {
        out.append(g.data() + y * kColumns, static_cast<std::size_t>(kColumns));
        out += '\n';
    }
    return out;
}

void Apple1Terminal::rasterize(const Grid& grid, const std::vector<Glyph>& glyphs,
                               uint32_t* out, bool bakeRefreshDots)
{
    if (!out) return;
    std::fill(out, out + static_cast<std::size_t>(kRasterWidth) * kRasterHeight, kDotOff);
    for (int cy = 0; cy < kRows; ++cy) {
        for (int cx = 0; cx < kColumns; ++cx) {
            const unsigned char c = static_cast<unsigned char>(grid[static_cast<std::size_t>(cy * kColumns + cx)]);
            if (c == 0) continue;
            const std::size_t gi = c & 0x7F;
            if (gi >= glyphs.size()) continue;
            const Glyph& glyph = glyphs[gi];
            const int baseX = cx * kCellWidth + kGlyphXOffset;
            const int baseY = cy * kCellHeight;
            for (int row = 0; row < kGlyphBytes; ++row) {
                const unsigned char bits = glyph[static_cast<std::size_t>(row)];
                if (!bits) continue;
                uint32_t* dst = out + static_cast<std::size_t>(baseY + row) * kRasterWidth + baseX;
                for (int col = 0; col < kGlyphBits; ++col)
                    if (bits & static_cast<unsigned char>(1u << (col + 1))) dst[col] = kDotOn;
            }
        }
    }

    // DRAM refresh crosstalk dots, native-resolution port of the desktop's
    // drawCRTRefreshDots overlay (see there for the silicon layout). Only the
    // 24 active rows fit the 280×192 raster — the 4 blanking rows (1 top + 3
    // bottom) live in the overscan and are cropped here. Intensity is encoded
    // in RGB (not alpha) because a CRT shader samples .rgb.
    if (bakeRefreshDots) {
        constexpr int kShift = 2;   // ≈ the overlay's 6-display-px upward shift at typical zoom
        for (int rr = 1; rr <= kRows; ++rr) {
            const int cy = rr * kCellHeight - kShift;       // dash centre (char-row bottom edge)
            for (int i = 0; i < 20; ++i) {
                const int cx = (2 * i + 1) * kCellWidth;    // char right edge, every 2 chars
                for (int py = cy - 1; py <= cy; ++py) {     // 1×2-dot dash, right-anchored
                    if (py < 0 || py >= kRasterHeight || cx < 1) continue;
                    uint32_t& p = out[static_cast<std::size_t>(py) * kRasterWidth + (cx - 1)];
                    if (p == kDotOff) p = kRefreshDot;      // never darken a lit glyph dot
                }
            }
        }
    }
}

void Apple1Terminal::render(uint32_t* out, bool showCursor, bool bakeRefreshDots) const
{
    Grid g;
    std::vector<Glyph> glyphs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        g = effectiveGridLocked(showCursor);
        glyphs = glyphs_;
    }
    rasterize(g, glyphs, out, bakeRefreshDots);
}

} // namespace pom1
