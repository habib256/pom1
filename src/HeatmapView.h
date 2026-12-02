// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// HeatmapView — how the Memory Heatmap is drawn, without ImGui or GL: the
// colour of a byte, the fade, max-pooling, the named regions, the hottest
// bytes, the zoom / pan transform, a range of bytes, the minimap, the three
// magnified pages, where a label is drawn, the PNG and the saved options. The window (DebuggerPanels_ImGui.cpp)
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
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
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

/// How bright a composed colour (0xAABBGGRR) is, 0-255 — the window writes a
/// byte's value in dark ink on a cell that flashes, light ink otherwise.
inline unsigned luma(uint32_t abgr)
{
    return ((abgr & 0xFF) * 77u + ((abgr >> 8) & 0xFF) * 150u + ((abgr >> 16) & 0xFF) * 29u) >> 8;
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

// ── A range of bytes ───────────────────────────────────────────────────────
//
// Shift-drag selects every byte from one address to another, in ADDRESS order
// (as a Monitor dump `0300.03FF` names them), not a rectangle of the picture.

struct Range {
    uint16_t lo = 0, hi = 0;
    std::size_t size() const { return static_cast<std::size_t>(hi - lo) + 1u; }
    bool holds(uint16_t a) const { return a >= lo && a <= hi; }
};
inline Range rangeOf(uint16_t a, uint16_t b) { return {std::min(a, b), std::max(a, b)}; }

/// The columns of `page` a range covers (false: none of that page).
inline bool rangeRow(Range r, int page, int& x0, int& x1)
{
    if (page < (r.lo >> 8) || page > (r.hi >> 8)) return false;
    x0 = page == (r.lo >> 8) ? (r.lo & 0xFF) : 0;
    x1 = page == (r.hi >> 8) ? (r.hi & 0xFF) : 255;
    return true;
}

/// What a range saw since Clear, per kind: how many of its bytes were touched
/// and how many accesses that made.
struct RangeTotals {
    std::array<uint32_t, AccessHeat::kKinds> bytes{};
    std::array<uint64_t, AccessHeat::kKinds> count{};
};
inline RangeTotals totals(const AccessHeat& heat, Range r)
{
    RangeTotals t;
    for (std::size_t k = 0; k < AccessHeat::kKinds; ++k)
        for (std::size_t a = r.lo; a <= r.hi; ++a)
            if (const uint32_t n = heat.count[k][a]) { ++t.bytes[k]; t.count[k] += n; }
    return t;
}

/// Zoom on a range: its pages fill the view (its columns too when it lies in
/// one page), with a margin, never past `maxScale`.
inline void frameRange(Transform& t, float w, float h, Range r, bool bottomUp, float maxScale)
{
    const int p0 = r.lo >> 8, p1 = r.hi >> 8;
    const int c0 = p0 == p1 ? (r.lo & 0xFF) : 0, c1 = p0 == p1 ? (r.hi & 0xFF) : 255;
    const float rows = static_cast<float>(p1 - p0 + 1), cols = static_cast<float>(c1 - c0 + 1);
    const float least = fit(w, h).scale;
    t.scale = std::clamp(0.85f * std::min(w / cols, h / rows), least, std::max(least, maxScale));
    applyAspect(t, w, h);
    const float top = static_cast<float>(bottomUp ? 255 - p1 : p0);
    t.panX = static_cast<float>(c0) + cols * 0.5f - w * 0.5f / t.scaleX;
    t.panY = top + rows * 0.5f - h * 0.5f / t.scaleY;
    clampPan(t, w, h);
}

// ── Minimap ────────────────────────────────────────────────────────────────
//
// Zoomed in, an inset shows the whole map and a rectangle on what the view
// holds; a click or a drag in it moves the view. It sits top right, and moves
// bottom left when the selected byte would be under it.

struct MiniMap {
    bool shown = false;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // in the view, pixels from its top-left corner
    bool holds(float x, float y) const { return shown && x >= x0 && x < x1 && y >= y0 && y < y1; }
};

/// `em`: the UI font size. (avoidX, avoidY): a point of the view the inset
/// must not cover (negative: none).
inline MiniMap miniMap(const Transform& t, float w, float h, float em, float avoidX = -1.0f,
                       float avoidY = -1.0f)
{
    MiniMap m;
    const bool zoomed = kCanvas - w / t.scaleX > 0.5f || kCanvas - h / t.scaleY > 0.5f;
    const float side = std::floor(std::clamp(std::min(w, h) * 0.30f, em * 6.0f, em * 12.0f));
    const float margin = std::floor(em * 0.6f);
    if (!zoomed || w < side * 2.2f || h < side * 1.6f) return m;      // it would hide the map it sums up
    m.shown = true;
    m.x1 = w - margin; m.x0 = m.x1 - side; m.y0 = margin; m.y1 = m.y0 + side;
    if (avoidX >= m.x0 - margin && avoidX < m.x1 + margin && avoidY >= m.y0 - margin && avoidY < m.y1 + margin) {
        m.x0 = margin; m.x1 = m.x0 + side; m.y1 = h - margin; m.y0 = m.y1 - side;
    }
    return m;
}

/// The rectangle of the minimap the view shows.
inline void miniView(const MiniMap& m, const Transform& t, float w, float h,
                     float& x0, float& y0, float& x1, float& y1)
{
    const float sx = (m.x1 - m.x0) / kCanvas, sy = (m.y1 - m.y0) / kCanvas;
    x0 = m.x0 + std::clamp(t.toCanvasX(0.0f), 0.0f, kCanvas) * sx;
    x1 = m.x0 + std::clamp(t.toCanvasX(w), 0.0f, kCanvas) * sx;
    y0 = m.y0 + std::clamp(t.toCanvasY(0.0f), 0.0f, kCanvas) * sy;
    y1 = m.y0 + std::clamp(t.toCanvasY(h), 0.0f, kCanvas) * sy;
}

/// Centre the view on the point of the map under (x, y) of the minimap.
inline void miniPan(const MiniMap& m, Transform& t, float w, float h, float x, float y)
{
    const float cx = (x - m.x0) / (m.x1 - m.x0) * kCanvas, cy = (y - m.y0) / (m.y1 - m.y0) * kCanvas;
    applyAspect(t, w, h);
    t.panX = cx - w * 0.5f / t.scaleX;
    t.panY = cy - h * 0.5f / t.scaleY;
    clampPan(t, w, h);
}

// ── Magnified pages ────────────────────────────────────────────────────────
//
// A pixel a byte cannot show the three pages a 6502 program lives in: each is
// drawn again as 16 x 16 cells, one a byte, in a hex dump's order ($x00 top
// left, +0..F across, $x0 down). POM2 puts them in the empty box of its ROM
// column; an Apple-1 has one flat 64 KB and no empty box, so they sit BESIDE
// the map or UNDER it (layoutMag) — a docked window is as often wide as tall.

struct MagPage { uint16_t base; const char* title; };
// [B] Apple-1 Operation Manual (1976): the PIA answers the whole $D0xx page
// (incomplete decoding) — the grid shows which alias a program uses.
inline const std::array<MagPage, 3>& magPages()
{
    static const std::array<MagPage, 3> k = {{
        {0x0000, "ZERO PAGE"}, {0x0100, "STACK"}, {0xD000, "I/O $D0xx"},
    }};
    return k;
}

/// The sizes the pages are laid out with, in pixels (multiples of the font).
struct MagMetrics {
    float caption = 0;   // the title line over a grid
    float gutter = 0;    // the "$F0" ticks on its left
    float gap = 0;       // between two grids, and between them and the map
    float minCell = 0;   // under this a cell says nothing: no pages at all
    float maxCell = 0;
};

struct MagLayout {
    bool shown = false;
    bool beside = true;                  // right of the map; else under it
    bool across = false;                 // the three side by side; else stacked
    float cell = 0;                      // a cell's side, whole pixels
    float mapW = 0, mapH = 0;            // what is left to the map, from the area's top-left
    std::array<float, 3> x{}, y{};       // each grid's first cell, from the area's top-left
};

/// The map and the pages in an area of w x h. Three arrangements: stacked on
/// the map's right (a tall window), side by side on its right (a wide, short
/// one), side by side under it. The pages never take more than 42 % of the
/// side they are taken from. The largest cell wins, but the map's HEIGHT is
/// what shows its 256 pages: going under it must buy a cell 1.4 times larger.
inline MagLayout layoutMag(float w, float h, const MagMetrics& m)
{
    MagLayout l;
    l.mapW = w; l.mapH = h;
    const auto cap = [&](float c) { return std::min(std::floor(c), m.maxCell); };
    const float across = 3.0f * m.gutter + 2.0f * m.gap;       // what three grids side by side add to 48 cells
    const float stacked = cap(std::min((h - 3.0f * m.caption - 2.0f * m.gap) / 48.0f,
                                       (w * 0.42f - m.gutter - m.gap) / 16.0f));
    const float right = cap(std::min((h - m.caption) / 16.0f, (w * 0.42f - across - m.gap) / 48.0f));
    const float under = cap(std::min((w - across) / 48.0f, (h * 0.42f - m.caption - m.gap) / 16.0f));
    const float besideCell = std::max(stacked, right);
    l.beside = besideCell >= m.minCell && under < besideCell * 1.4f;
    l.across = !l.beside || right > stacked;
    l.cell = l.beside ? besideCell : under;
    if (l.cell < m.minCell) { l = MagLayout{}; l.mapW = w; l.mapH = h; return l; }
    l.shown = true;
    const float side = 16.0f * l.cell;
    const float left = l.beside ? w - 3.0f * side - across : 0.0f;
    for (std::size_t i = 0; i < 3; ++i) {
        const float n = static_cast<float>(i);
        if (l.across) {
            l.x[i] = left + m.gutter + n * (m.gutter + side + m.gap);
            l.y[i] = l.beside ? m.caption : h - side;
        } else {
            l.x[i] = w - side;
            l.y[i] = n * (m.caption + side + m.gap) + m.caption;
        }
    }
    if (!l.beside)     l.mapH = h - side - m.caption - m.gap;
    else if (l.across) l.mapW = left - m.gap;
    else               l.mapW = w - side - m.gutter - m.gap;
    return l;
}

/// The byte of grid `grid` under a point of the area (false: none).
inline bool magHit(const MagLayout& l, float x, float y, int& grid, uint16_t& address)
{
    if (!l.shown) return false;
    for (std::size_t i = 0; i < 3; ++i) {
        const float cx = (x - l.x[i]) / l.cell, cy = (y - l.y[i]) / l.cell;
        if (cx < 0.0f || cy < 0.0f || cx >= 16.0f || cy >= 16.0f) continue;
        grid = static_cast<int>(i);
        address = static_cast<uint16_t>(magPages()[i].base + static_cast<int>(cy) * 16 + static_cast<int>(cx));
        return true;
    }
    return false;
}

/// The grid that holds an address, and its cell's top-left corner (false: none).
inline bool magCell(const MagLayout& l, uint16_t address, int& grid, float& x, float& y)
{
    if (!l.shown) return false;
    for (std::size_t i = 0; i < 3; ++i) {
        if ((address & 0xFF00) != magPages()[i].base) continue;
        grid = static_cast<int>(i);
        x = l.x[i] + static_cast<float>(address & 0x0F) * l.cell;
        y = l.y[i] + static_cast<float>((address >> 4) & 0x0F) * l.cell;
        return true;
    }
    return false;
}

// ── Labels on the map ──────────────────────────────────────────────────────

/// What a labelled byte's cell can carry at this zoom: nothing (the cell is
/// too small to read), a marker in its corner, or the marker and the name in
/// the margin above the value. No value is ever hidden by a name.
enum class LabelDraw { None, Marker, Name };
inline LabelDraw labelDraw(float cellW, float cellH, float fontPx)
{
    if (cellW < fontPx * 0.9f || cellH < fontPx * 0.9f) return LabelDraw::None;
    const float margin = (cellH - fontPx) * 0.5f;       // above the value
    return margin >= fontPx * 0.7f + 2.0f ? LabelDraw::Name : LabelDraw::Marker;
}

// ── PNG ────────────────────────────────────────────────────────────────────

/// The picture the PNG button saves: the map at two pixels a byte and, on its
/// right, the three magnified pages at ten pixels a cell (3 x 160 + 2 gaps of
/// 16 = the map's 512). Pixels are 0xAABBGGRR, row 0 at the top. `cells` are
/// the UNPOOLED cells, address order.
struct Picture {
    int width = 0, height = 0;
    std::vector<uint32_t> rgba;
};
inline constexpr int kPicturePx = 2, kPictureMargin = 16, kPictureCell = 10;
inline Picture exportPicture(const std::vector<Cell>& cells, bool cumulative, bool bottomUp)
{
    Picture p;
    const int map = 256 * kPicturePx, side = 16 * kPictureCell;
    p.width = kPictureMargin + map + kPictureMargin + side + kPictureMargin;
    p.height = kPictureMargin + map + kPictureMargin;
    p.rgba.assign(static_cast<std::size_t>(p.width) * static_cast<std::size_t>(p.height), 0xFF110E0Du);
    if (cells.size() < AccessHeat::kBytes) return p;
    const auto fill = [&](int x0, int y0, int w, int h, uint32_t colour) {
        for (int y = y0; y < y0 + h; ++y)
            for (int x = x0; x < x0 + w; ++x)
                p.rgba[static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width) + static_cast<std::size_t>(x)] = colour;
    };
    for (int row = 0; row < 256; ++row) {
        const int page = bottomUp ? 255 - row : row;
        for (int x = 0; x < 256; ++x)
            fill(kPictureMargin + x * kPicturePx, kPictureMargin + row * kPicturePx, kPicturePx, kPicturePx,
                 compose(cells[static_cast<std::size_t>(page * 256 + x)], cumulative));
    }
    const int gx = kPictureMargin + map + kPictureMargin;
    for (int g = 0; g < 3; ++g) {
        const int gy = kPictureMargin + g * (side + kPictureMargin);
        for (int i = 0; i < 256; ++i)                    // a dark seam between two cells
            fill(gx + (i & 15) * kPictureCell, gy + (i >> 4) * kPictureCell, kPictureCell - 1, kPictureCell - 1,
                 compose(cells[static_cast<std::size_t>(magPages()[static_cast<std::size_t>(g)].base + i)], cumulative));
    }
    return p;
}

// ── Options ────────────────────────────────────────────────────────────────

/// Everything the window lets the user choose, kept between sessions as one
/// line of "key=value" words (ini/heatmap.settings). An unknown word is
/// skipped and a missing one keeps its default, so the format can grow. The
/// fade is in whole milliseconds: a decimal point would be the host locale's.
struct Options {
    Style style;
    bool minimap = true;   // the overview inset while zoomed in
    bool labels = true;    // the symbols on the map, zoomed in
    bool pages = true;     // the magnified zero page, stack and I/O page
};
inline constexpr float kFadeMin = 0.05f, kFadeMax = 10.0f;

inline std::string optionsText(const Options& o)
{
    char text[192];
    std::snprintf(text, sizeof text,
                  "mode=%s fade_ms=%d write=%d read=%d exec=%d trail=%d minimap=%d labels=%d pages=%d",
                  o.style.cumulative ? "count" : "recent",
                  static_cast<int>(o.style.fadeSeconds * 1000.0f + 0.5f),
                  o.style.show[AccessHeat::Write] ? 1 : 0, o.style.show[AccessHeat::Read] ? 1 : 0,
                  o.style.show[AccessHeat::Exec] ? 1 : 0, o.style.trail ? 1 : 0,
                  o.minimap ? 1 : 0, o.labels ? 1 : 0, o.pages ? 1 : 0);
    return text;
}

inline Options parseOptions(std::string_view text)
{
    Options o;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t stop = std::min(text.find_first_of(" \t\r\n", at), text.size());
        const std::string_view word = text.substr(at, stop - at);
        at = stop + 1;
        const std::size_t eq = word.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = word.substr(0, eq), value = word.substr(eq + 1);
        const bool on = value == "1";
        if (key == "mode") o.style.cumulative = value == "count";
        else if (key == "fade_ms") {
            int ms = 0;
            for (char c : value) {
                if (c < '0' || c > '9' || ms > 100000) { ms = -1; break; }
                ms = ms * 10 + (c - '0');
            }
            if (ms >= 0 && !value.empty())
                o.style.fadeSeconds = std::clamp(static_cast<float>(ms) / 1000.0f, kFadeMin, kFadeMax);
        }
        else if (key == "write") o.style.show[AccessHeat::Write] = on;
        else if (key == "read") o.style.show[AccessHeat::Read] = on;
        else if (key == "exec") o.style.show[AccessHeat::Exec] = on;
        else if (key == "trail") o.style.trail = on;
        else if (key == "minimap") o.minimap = on;
        else if (key == "labels") o.labels = on;
        else if (key == "pages") o.pages = on;
    }
    return o;
}

} // namespace pom1::heatview

#endif // POM1_HEATMAP_VIEW_H
