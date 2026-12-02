// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// HeatmapView — how the Memory Heatmap is drawn, without ImGui or GL: the
// colour of a byte, the fade, max-pooling, the named regions, the hottest
// bytes and the zoom / pan transform. The window (DebuggerPanels_ImGui.cpp)
// paints with it, and `heatmap_view` pins it.
//
// The look is POM2's (MemoryHeatmapView.h), which keeps AppleWin FT's
// (fenarinarsa's Debugger_Heatmap.cpp): one pixel a byte, 256 x 256, one row a
// page, $0000 at the BOTTOM; writes red, reads blue, executions green, fading
// with age, over a background lit by the number of 1 bits of each byte.
// POM2's additions kept here: softened hues that ADD (write + read = magenta),
// a flash on the freshest accesses, a dim "trail" on what was touched since
// Clear, a cumulative mode, and max-pooling when a byte is smaller than a pixel.

#ifndef POM1_HEATMAP_VIEW_H
#define POM1_HEATMAP_VIEW_H

#include "AccessHeat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pom1::heatview {

// ── Colour ─────────────────────────────────────────────────────────────────

struct Rgb { uint8_t r, g, b; };

/// The colour of a kind of access at full intensity (POM2's palette).
inline Rgb kindColour(int kind)
{
    switch (kind) {
    case AccessHeat::Write: return {255, 56, 48};
    case AccessHeat::Read:  return {40, 136, 255};
    case AccessHeat::Exec:  return {48, 230, 92};
    }
    return {255, 255, 255};
}

inline const char* kindName(int kind)
{
    switch (kind) {
    case AccessHeat::Write: return "written";
    case AccessHeat::Read:  return "read";
    case AccessHeat::Exec:  return "executed";
    }
    return "?";
}

/// The background luma of a byte from its bits set (0 for $00).
// [D] AppleWin FT Debugger_Heatmap.cpp @ Fr3nchT0uch/AppleWin
// extended_debugger 52ddd021: popcount[0] = 0, else (7 + bits) << 2.
inline uint8_t bitsLuma(uint8_t value)
{
    if (value == 0) return 0;
    int bits = 0;
    for (unsigned v = value; v; v >>= 1) bits += static_cast<int>(v & 1u);
    return static_cast<uint8_t>((7 + bits) << 2);
}

struct Style {
    bool  cumulative = false;    // counts since Clear instead of how recent
    float fadeSeconds = 0.5f;    // recent: full at the access, gone after this (emulated time)
    bool  trail = true;          // a byte touched since Clear keeps a dim tint
    std::array<bool, AccessHeat::kKinds> show{{true, true, true}};
};

/// The CPU clock the stamps count, for turning a fade or an age into seconds.
// [B] Apple-1 crystal 14.31818 MHz / 14 (CpuClock.h holds the same figure;
// not included so this header stays free of the emulator).
inline constexpr double kCyclesPerSecond = 1022727.0;

/// Stamps in `seconds` of emulated time (at least 1).
inline uint32_t stampsIn(float seconds)
{
    const double n = static_cast<double>(seconds) * kCyclesPerSecond /
                     static_cast<double>(1u << AccessHeat::kStampShift);
    return static_cast<uint32_t>(std::max(1.0, std::ceil(n)));
}
/// Seconds of emulated time between two stamps.
inline double secondsBetween(uint32_t then, uint32_t now)
{
    return now > then ? static_cast<double>(now - then) *
                        static_cast<double>(1u << AccessHeat::kStampShift) / kCyclesPerSecond
                      : 0.0;
}

/// The level (0-255) of one kind for one byte. Recent: `v` is its stamp and
/// `now` the current one. Cumulative: `v` is its count and `logMax` the log2
/// of the largest count drawn (+1).
inline uint8_t level(uint32_t v, uint32_t now, const Style& style, float logMax)
{
    if (v == 0) return 0;
    float x = 0.0f;
    if (style.cumulative) {
        if (logMax <= 0.0f) return 0;
        x = 0.22f + 0.78f * std::min(1.0f, std::log2(static_cast<float>(v) + 1.0f) / logMax);
    } else {
        if (v > now) return 0;
        const uint32_t horizon = stampsIn(style.fadeSeconds);
        const uint32_t age = now - v;
        // A LINEAR fade as FT draws it, with POM2's floor so the last moments
        // of it stay visible on the dim background.
        if (age < horizon) x = 0.18f + 0.82f * (1.0f - static_cast<float>(age) / static_cast<float>(horizon));
        else x = style.trail ? 0.13f : 0.0f;
    }
    return static_cast<uint8_t>(std::min(255.0f, x * 255.0f + 0.5f));
}

/// What a byte shows before it becomes a colour: the level of each kind and
/// the background. The map is drawn from these so that it can be POOLED per
/// kind — the hottest byte of each pixel wins, an isolated access never
/// averages away.
struct Cell {
    std::array<uint8_t, AccessHeat::kKinds> k{};
    uint8_t bg = 0;
};

/// log2(max + 1) over the counts of the shown kinds.
inline float countScale(const AccessHeat& heat, const Style& style)
{
    uint32_t most = 0;
    for (std::size_t k = 0; k < AccessHeat::kKinds; ++k)
        if (style.show[k])
            for (uint32_t n : heat.count[k]) most = std::max(most, n);
    return most ? std::log2(static_cast<float>(most) + 1.0f) : 0.0f;
}

/// The 65536 cells of a recording, address order. `values` is the 64 KB the
/// background is lit from (null: no background).
inline void cells(const AccessHeat& heat, const uint8_t* values, const Style& style,
                  std::vector<Cell>& out)
{
    out.assign(AccessHeat::kBytes, Cell{});
    const uint32_t now = heat.now();
    const float logMax = style.cumulative ? countScale(heat, style) : 0.0f;
    // Recent mode: the level depends on the age only — a table over the horizon.
    std::vector<uint8_t> fade;
    uint8_t trail = 0;
    if (!style.cumulative) {
        const uint32_t horizon = stampsIn(style.fadeSeconds);
        fade.resize(horizon);
        const uint32_t t0 = horizon + 1;
        for (uint32_t age = 0; age < horizon; ++age) fade[age] = level(t0 - age, t0, style, 0.0f);
        trail = level(1, t0 + horizon, style, 0.0f);
    }
    for (std::size_t k = 0; k < AccessHeat::kKinds; ++k) {
        if (!style.show[k]) continue;
        const std::vector<uint32_t>& v = style.cumulative ? heat.count[k] : heat.stamp[k];
        for (std::size_t a = 0; a < AccessHeat::kBytes; ++a) {
            const uint32_t x = v[a];
            if (x == 0) continue;
            if (style.cumulative) out[a].k[k] = level(x, now, style, logMax);
            else if (x <= now) out[a].k[k] = now - x < fade.size() ? fade[now - x] : trail;
        }
    }
    if (values) {
        std::array<uint8_t, 256> bg{};
        for (int v = 0; v < 256; ++v) bg[static_cast<std::size_t>(v)] = bitsLuma(static_cast<uint8_t>(v));
        for (std::size_t a = 0; a < AccessHeat::kBytes; ++a) out[a].bg = bg[values[a]];
    }
}

/// The colour of a cell as 0xAABBGGRR. A dim, slightly cool background under
/// hues that ADD, so two kinds on one byte mix, and the freshest accesses
/// flash toward white (recent mode).
inline uint32_t compose(const Cell& c, bool cumulative)
{
    unsigned r = static_cast<unsigned>(9.0f + c.bg * 0.55f + 0.5f);
    unsigned g = static_cast<unsigned>(10.0f + c.bg * 0.58f + 0.5f);
    unsigned b = static_cast<unsigned>(13.0f + c.bg * 0.70f + 0.5f);
    unsigned top = 0;
    for (int k = 0; k < AccessHeat::kKinds; ++k) {
        const unsigned lvl = c.k[static_cast<std::size_t>(k)];
        top = std::max(top, lvl);
        const Rgb kc = kindColour(k);
        r += kc.r * lvl / 255; g += kc.g * lvl / 255; b += kc.b * lvl / 255;
    }
    r = std::min(r, 255u); g = std::min(g, 255u); b = std::min(b, 255u);
    if (!cumulative && top > 232) {
        const unsigned f = static_cast<unsigned>(256.0f * 0.32f * static_cast<float>(top - 232) / 23.0f + 0.5f);
        r += ((255u - r) * f + 128u) >> 8;
        g += ((255u - g) * f + 128u) >> 8;
        b += ((255u - b) * f + 128u) >> 8;
    }
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

/// Max-pool the 256 x 256 cells for a view of outW x outH pixels (each at most
/// 256): every byte of a block takes, per kind, the block's maximum — so a
/// texture of the full size, sampled anywhere inside a block, shows the hottest
/// byte of that pixel. The background is averaged over the block (it is
/// texture, not heat). `cells` is row-major by ADDRESS (row = page).
inline void maxPool(std::vector<Cell>& cells, int outW, int outH)
{
    outW = std::clamp(outW, 1, 256);
    outH = std::clamp(outH, 1, 256);
    if (outW == 256 && outH == 256) return;
    for (int oy = 0; oy < outH; ++oy) {
        const int y0 = oy * 256 / outH, y1 = std::max(y0 + 1, (oy + 1) * 256 / outH);
        for (int ox = 0; ox < outW; ++ox) {
            const int x0 = ox * 256 / outW, x1 = std::max(x0 + 1, (ox + 1) * 256 / outW);
            Cell most;
            unsigned bg = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) {
                    const Cell& c = cells[static_cast<std::size_t>(y * 256 + x)];
                    for (std::size_t k = 0; k < AccessHeat::kKinds; ++k) most.k[k] = std::max(most.k[k], c.k[k]);
                    bg += c.bg;
                }
            most.bg = static_cast<uint8_t>(bg / static_cast<unsigned>((y1 - y0) * (x1 - x0)));
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) cells[static_cast<std::size_t>(y * 256 + x)] = most;
        }
    }
}

/// The picture: 256 x 256 pixels, row 0 at the TOP of the image. With
/// `bottomUp` the top row is page $FF and $0000 is bottom left.
inline void paint(const std::vector<Cell>& cells, bool cumulative, bool bottomUp,
                  std::vector<uint32_t>& rgba)
{
    rgba.resize(AccessHeat::kBytes);
    for (int row = 0; row < 256; ++row) {
        const int page = bottomUp ? 255 - row : row;
        for (int x = 0; x < 256; ++x)
            rgba[static_cast<std::size_t>(row * 256 + x)] =
                compose(cells[static_cast<std::size_t>(page * 256 + x)], cumulative);
    }
}

// ── What is where ──────────────────────────────────────────────────────────

struct Region {
    uint16_t lo, hi;
    const char* tag;    // short, drawn beside the map
    const char* name;   // the status line
};

/// The regions every Apple-1 has, whatever is plugged: the cards' own windows
/// move with the machine and are named by the Memory Map windows.
// [B] Apple-1 Operation Manual (1976), memory map; ACI manual for $C000/$C100.
inline const std::array<Region, 8>& regions()
{
    static const std::array<Region, 8> k = {{
        {0x0000, 0x00FF, "ZP",    "zero page"},
        {0x0100, 0x01FF, "STACK", "stack"},
        {0x0200, 0x027F, "INPUT", "Monitor input buffer"},
        {0xC000, 0xC0FF, "ACI",   "cassette interface I/O"},
        {0xC100, 0xC1FF, "ACI",   "cassette interface ROM"},
        {0xD010, 0xD013, "PIA",   "keyboard and display (PIA 6821)"},
        {0xE000, 0xEFFF, "BASIC", "BASIC"},
        {0xFF00, 0xFFFF, "WOZ",   "Woz Monitor and vectors"},
    }};
    return k;
}
inline const Region* regionAt(uint16_t address)
{
    for (const Region& r : regions())
        if (address >= r.lo && address <= r.hi) return &r;
    return nullptr;
}

// ── Hot spots ──────────────────────────────────────────────────────────────

struct Hot { uint16_t address; uint32_t count; };
/// The `n` bytes with the most accesses of `kind` since Clear, hottest first
/// (ties: the lower address).
inline std::vector<Hot> hottest(const AccessHeat& heat, int kind, std::size_t n)
{
    std::vector<Hot> all;
    const std::vector<uint32_t>& v = heat.count[static_cast<std::size_t>(kind)];
    for (std::size_t a = 0; a < v.size(); ++a)
        if (v[a]) all.push_back({static_cast<uint16_t>(a), v[a]});
    const std::size_t top = std::min(n, all.size());
    std::partial_sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(top), all.end(),
                      [](const Hot& x, const Hot& y) {
                          return x.count != y.count ? x.count > y.count : x.address < y.address;
                      });
    all.resize(top);
    return all;
}

// ── Transform ──────────────────────────────────────────────────────────────
//
// The canvas is 256 x 256 units, one a byte. screen = (canvas - pan) * scale,
// in pixels from the view's top-left corner. The map FILLS the view at the fit
// (as POM2's does): along the view's longer side a byte is stretched, never
// shorter than what shows the whole map, and the cells turn square once the
// zoom passes that. `scale` is the zoom; scaleX / scaleY are what is drawn.

inline constexpr float kCanvas = 256.0f;

struct Transform {
    float scale = 1.0f, scaleX = 1.0f, scaleY = 1.0f, panX = 0.0f, panY = 0.0f;
    float toScreenX(float cx) const { return (cx - panX) * scaleX; }
    float toScreenY(float cy) const { return (cy - panY) * scaleY; }
    float toCanvasX(float sx) const { return sx / scaleX + panX; }
    float toCanvasY(float sy) const { return sy / scaleY + panY; }
};

/// scaleX / scaleY from the zoom and the view's size.
inline void applyAspect(Transform& t, float w, float h)
{
    t.scaleX = std::max(t.scale, w / kCanvas);
    t.scaleY = std::max(t.scale, h / kCanvas);
}

/// Keep the canvas on screen (it always covers the view: pan within it).
inline void clampPan(Transform& t, float w, float h)
{
    applyAspect(t, w, h);
    t.panX = std::clamp(t.panX, 0.0f, std::max(0.0f, kCanvas - w / t.scaleX));
    t.panY = std::clamp(t.panY, 0.0f, std::max(0.0f, kCanvas - h / t.scaleY));
}

inline Transform fit(float w, float h)
{
    Transform t;
    t.scale = std::max(0.05f, std::min(w, h) / kCanvas);
    clampPan(t, w, h);
    return t;
}

/// Zoom by `factor` keeping the canvas point under (sx, sy) where it is.
inline void zoomAt(Transform& t, float w, float h, float sx, float sy, float factor,
                   float maxScale = 64.0f)
{
    const float cx = t.toCanvasX(sx), cy = t.toCanvasY(sy);
    const float least = fit(w, h).scale;
    t.scale = std::clamp(t.scale * factor, least, std::max(least, maxScale));
    applyAspect(t, w, h);
    t.panX = cx - sx / t.scaleX;
    t.panY = cy - sy / t.scaleY;
    clampPan(t, w, h);
}

/// The canvas point at the top-left corner of a byte's cell.
inline void cellOrigin(uint16_t address, bool bottomUp, float& cx, float& cy)
{
    cx = static_cast<float>(address & 0xFF);
    const int page = address >> 8;
    cy = static_cast<float>(bottomUp ? 255 - page : page);
}

/// Centre the view on a byte at `scale` (at least the fit).
inline void centreOn(Transform& t, float w, float h, uint16_t address, bool bottomUp, float scale)
{
    float cx = 0, cy = 0;
    cellOrigin(address, bottomUp, cx, cy);
    t.scale = std::max(fit(w, h).scale, scale);
    applyAspect(t, w, h);
    t.panX = cx + 0.5f - w * 0.5f / t.scaleX;
    t.panY = cy + 0.5f - h * 0.5f / t.scaleY;
    clampPan(t, w, h);
}

/// The byte under a canvas point, or false outside the map.
inline bool hit(float cx, float cy, bool bottomUp, uint16_t& address)
{
    if (cx < 0.0f || cy < 0.0f || cx >= kCanvas || cy >= kCanvas) return false;
    const int x = static_cast<int>(cx), row = static_cast<int>(cy);
    const int page = bottomUp ? 255 - row : row;
    address = static_cast<uint16_t>((page << 8) | x);
    return true;
}

} // namespace pom1::heatview

#endif // POM1_HEATMAP_VIEW_H
