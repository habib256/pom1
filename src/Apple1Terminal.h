// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// Apple1Terminal — the Apple-1's terminal section, out of the UI.
//
// The 40×24 text grid used to live inside Screen_ImGui, which is an ImGui/GL
// class: the only frontend that could SEE the Apple-1 screen was the desktop
// one. The headless driver had a text capture, the input-movie exporter had no
// text frames at all, and a libretro core (doc/LIBRETRO_FR.md) could not exist.
// This is the model those frontends share: the grid, its circular scroll, the
// cursor, `writeChar`, the power-on sequence, the snapshot hooks and a CPU
// rasteriser to the native 280×192 dot raster. No ImGui, no GL, no window.
//
// Two rules, both load-bearing:
//
// 1. The snapshot FORMAT is the one Screen_ImGui wrote (topRow, cursorX,
//    cursorY, length, bytes — all U16 but the bytes). Desktop states and
//    RetroArch states must stay exchangeable; `apple1_terminal_smoke` pins the
//    byte layout against a hand-built legacy blob.
//
// 2. The power-on sequence and the cursor blink count FRAMES (60 Hz), never
//    wall-clock seconds. They used to count `ImGui::GetIO().DeltaTime`, so two
//    runs of the same input movie could show different pictures, and the
//    phase decides whether a character the CPU prints is DROPPED (the shift
//    registers do not accept output until CLRSCR). A frontend that runs one
//    emulated frame per call (libretro) calls tickFrame(); the desktop, whose
//    refresh rate is the host's, feeds advanceSeconds() and the model turns
//    that into whole 60 Hz frames. The phase is not in the snapshot (rule 1);
//    a frontend that needs it across a restore (run-ahead) carries phase()
//    itself — the libretro adapter does.
//
// Thread-safety: writeChar/clear/resetDisplay arrive on the emulation thread
// (Memory::memWrite → DisplayDevice::onChar), reads come from the frontend's
// thread. Every public method takes the internal mutex.

#ifndef APPLE1TERMINAL_H
#define APPLE1TERMINAL_H

#include "DisplayDevice.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace pom1 {

class ResourceLocator;

class Apple1Terminal : public DisplayDevice
{
public:
    static constexpr int kColumns = 40;
    static constexpr int kRows = 24;
    static constexpr int kCellCount = kColumns * kRows;

    // Native dot raster: every character cell is 7 dots × 8 scanlines, the
    // 5-dot glyph inset by one dot ([B] Apple-1 Operation Manual, terminal
    // section: 7 dot clocks per character, 8 scanlines per row).
    static constexpr int kCellWidth = 7;
    static constexpr int kCellHeight = 8;
    static constexpr int kGlyphXOffset = 1;
    static constexpr int kRasterWidth = kColumns * kCellWidth;    // 280
    static constexpr int kRasterHeight = kRows * kCellHeight;     // 192

    // charmap.rom: 128 glyphs × 8 bytes, dots in bits 1..6 of each byte.
    static constexpr int kGlyphCount = 128;
    static constexpr int kGlyphBytes = 8;

    // The model's clock. [F] The durations are a presentation choice — each
    // phase lasts long enough for one full NE555 blink cycle to be visible
    // (C. Parmigiani's description of the power-on pattern, no measured length).
    static constexpr int kFramesPerSecond = 60;
    static constexpr int kGarbageFrames = 90;       // 1.5 s of "_@_@_@…"
    static constexpr int kBlackScreenFrames = 90;   // 1.5 s of the lonely '@'
    static constexpr int kBlinkPeriodFrames = 60;   // ~1 Hz cursor, on for the first half

    // Raster pixels, IM_COL32 byte order (R in the low byte): lit dots are
    // opaque white, the background transparent black, refresh dots grey. White
    // and grey are their own R↔B swap, so an XRGB8888 frontend may take them
    // as they are. The tint is the frontend's.
    static constexpr uint32_t kDotOn = 0xFFFFFFFFu;
    static constexpr uint32_t kDotOff = 0x00000000u;
    static constexpr uint32_t kRefreshDot = 0xFF212121u;   // ≈ the overlay's 33/255

    using Grid = std::array<char, kCellCount>;
    using Glyph = std::array<unsigned char, kGlyphBytes>;

    /// The transient phase the snapshot does not carry (see rule 2 above).
    struct Phase {
        int32_t garbageFrames = -1;   // > 0: power-on pattern, counting down
        int32_t blackFrames = -1;     // > 0: lonely blinking '@', counting down
        int32_t blinkFrame = 0;       // 0..kBlinkPeriodFrames-1
    };

    /// Loads charmap.rom through `locator` (roms/charmap.rom, then charmap.rom)
    /// and starts the power-on sequence, as a machine does when switched on.
    explicit Apple1Terminal(const ResourceLocator& locator);
    /// Same, through ResourceLocator::defaultLocator().
    Apple1Terminal();
    /// No file at all: the glyphs are given (or absent). For tests and for a
    /// frontend that embeds its ROM.
    struct NoCharmap {};
    explicit Apple1Terminal(NoCharmap);
    ~Apple1Terminal() override = default;

    Apple1Terminal(const Apple1Terminal&) = delete;
    Apple1Terminal& operator=(const Apple1Terminal&) = delete;

    // ── DisplayDevice ─────────────────────────────────────────────────────
    void onChar(char c) override { writeChar(c); }
    void clear() override;
    void resetDisplay() override;   // power-on pattern → CLRSCR → welcome
    void serialize(SnapshotWriter& w) const override;
    void deserialize(SnapshotReader& r) override;

    void writeChar(char c);
    void setCursorPosition(int x, int y);
    void setShowBanner(bool show);

    // ── Clock ─────────────────────────────────────────────────────────────
    void tickFrame();
    /// Desktop clock: accumulates host time and ticks whole 60 Hz frames.
    void advanceSeconds(double seconds);
    Phase phase() const;
    /// Restore a phase taken by phase(); values out of range are clamped.
    void setPhase(const Phase& p);
    bool bootSequenceActive() const;
    bool blinkOn() const;

    /// True when characters were written since the last takeDirty(), or a boot
    /// phase is in flight. A hint (the adaptive-UI throttle reads it).
    bool hasPendingOutput() const;
    bool takeDirty();

    // ── Views ─────────────────────────────────────────────────────────────
    /// The grid as stored, row 0 = top visible line (scroll applied).
    Grid grid() const;
    /// What the screen SHOWS: the grid with the blinking cursor drawn in and,
    /// during the power-on pattern, every '@' blinking in phase.
    Grid effectiveGrid(bool showCursor = true) const;
    int cursorX() const;
    int cursorY() const;
    /// The visible text, one '\n'-terminated line per row, trailing spaces kept.
    std::string text() const;

    bool charmapLoaded() const { return !glyphs_.empty(); }
    /// Replace the glyph set (128 × 8 bytes). False, and no change, when short.
    bool setCharmap(const uint8_t* bytes, std::size_t size);

    /// Rasterise `grid` into `out` (kRasterWidth × kRasterHeight, row-major).
    /// Pure: same inputs, same pixels. `bakeRefreshDots` adds the DRAM refresh
    /// crosstalk dashes (see Screen_ImGui::drawCRTRefreshDots for the layout).
    static void rasterize(const Grid& grid, const std::vector<Glyph>& glyphs,
                          uint32_t* out, bool bakeRefreshDots);
    /// rasterize(effectiveGrid(showCursor), this charmap, out, dots).
    void render(uint32_t* out, bool showCursor = true, bool bakeRefreshDots = false) const;
    const std::vector<Glyph>& glyphs() const { return glyphs_; }

protected:
    // Map logical row (0..23) to buffer index accounting for circular offset.
    int bufferIndex(int logicalY, int x) const {
        return ((topRow_ + logicalY) % kRows) * kColumns + x;
    }

private:
    void initializeScreenLocked();
    void autoClearAndWelcomeLocked();
    void writeCharLocked(char c);
    void clearLocked();
    void newLineLocked();
    void scrollUpLocked();
    void tickFrameLocked();
    bool loadCharmap(const ResourceLocator& locator);
    Grid effectiveGridLocked(bool showCursor) const;

    mutable std::mutex mutex_;
    std::vector<char> buffer_ = std::vector<char>(kCellCount, ' ');
    int topRow_ = 0;
    int cursorX_ = 0;
    int cursorY_ = 0;
    bool showBanner_ = true;
    bool dirty_ = true;
    Phase phase_{};
    double secondsCarry_ = 0.0;
    std::vector<Glyph> glyphs_;
};

} // namespace pom1

#endif // APPLE1TERMINAL_H
