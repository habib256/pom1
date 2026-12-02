// heatmap_view -- the Memory Heatmap's pure halves (AccessHeat.h, HeatmapView.h).
//
// What each section protects:
//   1. the recording: stamps follow its own clock, counts saturate, the last
//      reader / writer is remembered, Clear forgets in place;
//   2. the fade: full at the access, monotone, a dim trail after the horizon,
//      nothing for a byte never touched; the cumulative mode is by count;
//   3. the colour: the kinds ADD (write + read = magenta-ish), the background
//      follows the byte's bits, a fresh access flashes toward white;
//   4. max-pooling: an isolated access survives a view smaller than the map;
//   5. the picture's orientation: $0000 bottom left;
//   6. the transform: fit, zoom about a point, pan clamped, hit round trip;
//   7. the hottest bytes and the regions;
//   8. a range: address order whichever end was picked first, its rows, its
//      totals, and the zoom that frames it;
//   9. the minimap: only when part of the map is off screen, out of the
//      selection's way, its view rectangle, a click that moves the view;
//  10. the magnified pages: beside the map (stacked or side by side), under
//      a narrow one, none when a
//      cell would be unreadable; hit and cell round trip;
//  11. a label never hides a value: nothing, a marker, or the name above;
//  12. the PNG: the map's orientation and the three pages, where they are;
//  13. the saved options: round trip, unknown words, a damaged file.

#include "AccessHeat.h"
#include "HeatmapView.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using pom1::AccessHeat;
namespace hv = pom1::heatview;

int main()
{
    // AccessHeat is 1.8 MB of vectors' worth of state: keep it off the stack.
    auto heatOwned = std::make_unique<AccessHeat>();
    AccessHeat& heat = *heatOwned;

    // ---- 1: the recording -------------------------------------------------------
    {
        assert(heat.now() == 1 && "stamp 0 is 'never'");
        heat.pc = 0x0300;
        heat.note(AccessHeat::Write, 0x0010);
        heat.cycles += 512;
        heat.pc = 0x0310;
        heat.note(AccessHeat::Read, 0x0010);
        heat.note(AccessHeat::Exec, 0x0310);
        assert(heat.stamp[AccessHeat::Write][0x0010] == 1 && heat.stamp[AccessHeat::Read][0x0010] == 3);
        assert(heat.who[AccessHeat::Write][0x0010] == 0x0300 && heat.who[AccessHeat::Read][0x0010] == 0x0310);
        assert(heat.count[AccessHeat::Exec][0x0310] == 1 && heat.count[AccessHeat::Read][0x0310] == 0);
        heat.count[AccessHeat::Read][0x0020] = UINT32_MAX;
        heat.note(AccessHeat::Read, 0x0020);
        assert(heat.count[AccessHeat::Read][0x0020] == UINT32_MAX && "saturates");
        const uint32_t* before = heat.count[AccessHeat::Read].data();
        heat.clear();
        assert(heat.count[AccessHeat::Read].data() == before && "in place: the CPU holds the pointer");
        assert(heat.count[AccessHeat::Read][0x0020] == 0 && heat.stamp[AccessHeat::Write][0x0010] == 0);
        assert(heat.cycles == 512 && "the clock is not what Clear forgets");
        std::printf("[1] recording: stamps, counts, last reader / writer, clear in place\n");
    }

    // ---- 2: the fade ------------------------------------------------------------
    {
        hv::Style style;
        style.fadeSeconds = 0.5f;
        const uint32_t horizon = hv::stampsIn(style.fadeSeconds);
        assert(horizon > 1900 && horizon < 2100 && "0.5 s of a 1.022727 MHz clock, in 256-cycle stamps");
        const uint32_t now = horizon * 4;
        assert(hv::level(0, now, style, 0.0f) == 0 && "never touched");
        assert(hv::level(now, now, style, 0.0f) == 255 && "full at the access");
        uint8_t last = 255;
        for (uint32_t age = 0; age < horizon; age += 97) {
            const uint8_t l = hv::level(now - age, now, style, 0.0f);
            assert(l <= last && l > 0);
            last = l;
        }
        const uint8_t trail = hv::level(now - horizon, now, style, 0.0f);
        assert(trail > 0 && trail < last && "past the horizon: a dim trail");
        style.trail = false;
        assert(hv::level(now - horizon, now, style, 0.0f) == 0);
        assert(hv::level(now + 5, now, style, 0.0f) == 0 && "a stamp from the future reads as never");
        assert(std::fabs(hv::secondsBetween(now - horizon, now) - 0.5) < 0.01);

        style.cumulative = true;
        const float logMax = std::log2(1000.0f + 1.0f);
        assert(hv::level(1000, 0, style, logMax) == 255);
        assert(hv::level(1, 0, style, logMax) > 0 && hv::level(1, 0, style, logMax) < hv::level(30, 0, style, logMax));
        assert(hv::level(5, 0, style, 0.0f) == 0 && "nothing to scale against");
        std::printf("[2] fade: %u stamps for 0.5 s, monotone, trail %u\n", horizon, trail);
    }

    // ---- 3: the colour ----------------------------------------------------------
    {
        const auto r = [](uint32_t c) { return c & 0xFF; };
        const auto g = [](uint32_t c) { return (c >> 8) & 0xFF; };
        const auto b = [](uint32_t c) { return (c >> 16) & 0xFF; };
        assert(hv::bitsLuma(0x00) == 0 && hv::bitsLuma(0x01) == 32 && hv::bitsLuma(0xFF) == 60);
        hv::Cell none;
        const uint32_t dark = hv::compose(none, false);
        assert((dark >> 24) == 0xFF && r(dark) < 16 && g(dark) < 16 && b(dark) < 16);
        hv::Cell lit = none; lit.bg = hv::bitsLuma(0xFF);
        assert(r(hv::compose(lit, false)) > r(dark) && "the background follows the byte's bits");
        hv::Cell w = none; w.k[AccessHeat::Write] = 200;
        hv::Cell rd = none; rd.k[AccessHeat::Read] = 200;
        hv::Cell x = none; x.k[AccessHeat::Exec] = 200;
        assert(r(hv::compose(w, false)) > g(hv::compose(w, false)) && r(hv::compose(w, false)) > b(hv::compose(w, false)));
        assert(b(hv::compose(rd, false)) > r(hv::compose(rd, false)));
        assert(g(hv::compose(x, false)) > r(hv::compose(x, false)) && g(hv::compose(x, false)) > b(hv::compose(x, false)));
        hv::Cell both = w; both.k[AccessHeat::Read] = 200;
        const uint32_t mix = hv::compose(both, false);
        assert(r(mix) > 150 && b(mix) > 150 && g(mix) < r(mix) && "write + read = magenta");
        hv::Cell fresh = none; fresh.k[AccessHeat::Write] = 255;
        assert(g(hv::compose(fresh, false)) > g(hv::compose(fresh, true)) && "a fresh access flashes; a count does not");
        // The ink: a flash is bright, the background and a dim trail are not.
        hv::Cell flash; flash.k[AccessHeat::Write] = 255; flash.k[AccessHeat::Read] = 255;
        assert(hv::luma(hv::compose(flash, false)) > 150 && hv::luma(hv::compose(hv::Cell{}, false)) < 60);
        assert(hv::luma(0xFFFFFFFFu) == 255 && hv::luma(0xFF000000u) == 0);
        std::printf("[3] colour: kinds add, background from bits, flash on the freshest\n");
    }

    // ---- 4 and 5: cells, pooling, orientation -----------------------------------
    {
        heat.clear();
        heat.cycles = 1'000'000;
        heat.note(AccessHeat::Write, 0x1234);
        heat.note(AccessHeat::Exec, 0x0000);
        hv::Style style;
        std::vector<uint8_t> values(0x10000, 0);
        values[0x8000] = 0xFF;
        std::vector<hv::Cell> cells;
        hv::cells(heat, values.data(), style, cells);
        assert(cells.size() == 0x10000);
        assert(cells[0x1234].k[AccessHeat::Write] == 255 && cells[0x1235].k[AccessHeat::Write] == 0);
        assert(cells[0x8000].bg == 60 && cells[0x8001].bg == 0);
        style.show[AccessHeat::Write] = false;
        std::vector<hv::Cell> hidden;
        hv::cells(heat, nullptr, style, hidden);
        assert(hidden[0x1234].k[AccessHeat::Write] == 0 && hidden[0x0000].k[AccessHeat::Exec] == 255);
        assert(hidden[0x8000].bg == 0 && "no values, no background");

        // Orientation: $0000 bottom left, $FFFF top right.
        std::vector<uint32_t> rgba;
        hv::paint(cells, false, true, rgba);
        const uint32_t idle = hv::compose(hv::Cell{}, false);
        assert(rgba[255 * 256 + 0] != idle && "$0000 (executed) is the bottom-left pixel");
        assert(rgba[(255 - 0x12) * 256 + 0x34] != idle && rgba[0] == idle);
        hv::paint(cells, false, false, rgba);
        assert(rgba[0] != idle && "top-down: $0000 is the top-left pixel");

        // A 64 x 64 view: the single written byte still lights its whole 4 x 4 block.
        std::vector<hv::Cell> pooled = cells;
        hv::maxPool(pooled, 64, 64);
        for (int y = 0x10; y < 0x14; ++y)
            for (int xx = 0x34; xx < 0x38; ++xx)
                assert(pooled[static_cast<std::size_t>(y * 256 + xx)].k[AccessHeat::Write] == 255);
        assert(pooled[0x1438].k[AccessHeat::Write] == 0 && "and not its neighbours'");
        assert(pooled[0x8000].bg == 60 / 16 && "the background is averaged, not maxed");
        std::vector<hv::Cell> same = cells;
        hv::maxPool(same, 256, 256);
        assert(same[0x1234].k[AccessHeat::Write] == 255 && same[0x1235].k[AccessHeat::Write] == 0);
        std::printf("[4] cells, hidden kinds, max-pooling keeps an isolated access\n");
        std::printf("[5] orientation: $0000 bottom left\n");
    }

    // ---- 6: the transform -------------------------------------------------------
    {
        // The map fills the view at the fit: a byte is stretched along the
        // longer side, and the whole map shows.
        hv::Transform t = hv::fit(600.0f, 400.0f);
        assert(std::fabs(t.scale - 400.0f / 256.0f) < 1e-4f && "the zoom: the smaller side");
        assert(std::fabs(t.scaleX - 600.0f / 256.0f) < 1e-4f && std::fabs(t.scaleY - t.scale) < 1e-4f);
        assert(std::fabs(t.toScreenX(0.0f)) < 0.01f && std::fabs(t.toScreenX(256.0f) - 600.0f) < 0.01f);
        assert(std::fabs(t.toScreenY(0.0f)) < 0.01f && std::fabs(t.toScreenY(256.0f) - 400.0f) < 0.01f);

        const float cx = t.toCanvasX(300.0f), cy = t.toCanvasY(100.0f);
        hv::zoomAt(t, 600.0f, 400.0f, 300.0f, 100.0f, 4.0f);
        assert(t.scaleX == t.scaleY && "past the fill, the cells are square");
        assert(std::fabs(t.toCanvasX(300.0f) - cx) < 0.01f && std::fabs(t.toCanvasY(100.0f) - cy) < 0.01f &&
               "the point under the pointer stays under it");
        hv::zoomAt(t, 600.0f, 400.0f, 300.0f, 100.0f, 1000.0f, 32.0f);
        assert(std::fabs(t.scale - 32.0f) < 1e-4f && "capped");
        hv::zoomAt(t, 600.0f, 400.0f, 300.0f, 100.0f, 1e-6f);
        assert(std::fabs(t.scale - 400.0f / 256.0f) < 1e-4f && "never below the fit");

        t.scale = 8.0f; t.panX = -500.0f; t.panY = 9000.0f;
        hv::clampPan(t, 600.0f, 400.0f);
        assert(t.panX == 0.0f && std::fabs(t.panY - (256.0f - 400.0f / 8.0f)) < 1e-3f);

        hv::centreOn(t, 600.0f, 400.0f, 0x8040, true, 16.0f);
        uint16_t a = 0;
        assert(hv::hit(t.toCanvasX(300.0f), t.toCanvasY(200.0f), true, a) && a == 0x8040 &&
               "the byte asked for is under the centre of the view");
        float ox = 0, oy = 0;
        hv::cellOrigin(0xFF00, true, ox, oy);
        assert(ox == 0.0f && oy == 0.0f && "page $FF is the top row");
        hv::cellOrigin(0x00FF, true, ox, oy);
        assert(ox == 255.0f && oy == 255.0f);
        assert(hv::hit(0.5f, 255.5f, true, a) && a == 0x0000);
        assert(hv::hit(0.5f, 255.5f, false, a) && a == 0xFF00);
        assert(!hv::hit(-0.1f, 10.0f, true, a) && !hv::hit(10.0f, 256.0f, true, a));
        std::printf("[6] transform: fills the view at the fit, zoom about a point, clamp, hit\n");
    }

    // ---- 7: hottest, regions ----------------------------------------------------
    {
        heat.clear();
        heat.count[AccessHeat::Write][0x0200] = 7;
        heat.count[AccessHeat::Write][0x0010] = 90;
        heat.count[AccessHeat::Write][0x0011] = 90;
        heat.count[AccessHeat::Read][0x4000] = 5000;
        const std::vector<hv::Hot> hot = hv::hottest(heat, AccessHeat::Write, 2);
        assert(hot.size() == 2 && hot[0].address == 0x0010 && hot[1].address == 0x0011 && hot[0].count == 90);
        assert(hv::hottest(heat, AccessHeat::Write, 16).size() == 3);
        assert(hv::hottest(heat, AccessHeat::Exec, 16).empty());
        hv::Style style;
        style.cumulative = true;
        assert(std::fabs(hv::countScale(heat, style) - std::log2(5001.0f)) < 1e-3f);
        style.show[AccessHeat::Read] = false;
        assert(std::fabs(hv::countScale(heat, style) - std::log2(91.0f)) < 1e-3f && "hidden kinds do not set the scale");

        assert(hv::regionAt(0x0000) && hv::regionAt(0x01FF) && hv::regionAt(0xD012) && hv::regionAt(0xFFFC));
        assert(!hv::regionAt(0x0300) && !hv::regionAt(0xD014));
        for (const hv::Region& r : hv::regions()) assert(r.lo <= r.hi && r.tag[0] && r.name[0]);
        std::printf("[7] hottest bytes, regions\n");
    }

    // ---- 8: a range ---------------------------------------------------------------
    {
        const hv::Range r = hv::rangeOf(0x03F0, 0x0210);
        assert(r.lo == 0x0210 && r.hi == 0x03F0 && r.size() == 0x1E1 && "address order, either end first");
        assert(r.holds(0x0210) && r.holds(0x03F0) && !r.holds(0x020F) && !r.holds(0x03F1));
        assert(hv::rangeOf(0x1234, 0x1234).size() == 1);
        assert(hv::rangeOf(0x0000, 0xFFFF).size() == 65536);
        int x0 = -1, x1 = -1;
        assert(!hv::rangeRow(r, 0x01, x0, x1) && !hv::rangeRow(r, 0x04, x0, x1));
        assert(hv::rangeRow(r, 0x02, x0, x1) && x0 == 0x10 && x1 == 255 && "the first page starts at lo");
        assert(hv::rangeRow(r, 0x03, x0, x1) && x0 == 0 && x1 == 0xF0 && "the last page ends at hi");
        const hv::Range one = hv::rangeOf(0x0520, 0x0530);
        assert(hv::rangeRow(one, 0x05, x0, x1) && x0 == 0x20 && x1 == 0x30);

        heat.clear();
        heat.count[AccessHeat::Write][0x0210] = 3;
        heat.count[AccessHeat::Write][0x03F0] = 4;
        heat.count[AccessHeat::Write][0x03F1] = 100;      // just outside
        heat.count[AccessHeat::Read][0x0300] = 0xFFFFFFFFu;
        heat.count[AccessHeat::Read][0x0301] = 0xFFFFFFFFu;
        const hv::RangeTotals t = hv::totals(heat, r);
        assert(t.bytes[AccessHeat::Write] == 2 && t.count[AccessHeat::Write] == 7);
        assert(t.bytes[AccessHeat::Read] == 2 && t.count[AccessHeat::Read] == 2ull * 0xFFFFFFFFull && "64 bits: no wrap");
        assert(t.bytes[AccessHeat::Exec] == 0 && t.count[AccessHeat::Exec] == 0);
        const hv::RangeTotals all = hv::totals(heat, hv::rangeOf(0, 0xFFFF));
        assert(all.count[AccessHeat::Write] == 107 && "the whole map: the loop ends");

        // Framing: the range is on screen, whole, and bigger than at the fit.
        hv::Transform f = hv::fit(600.0f, 400.0f);
        hv::frameRange(f, 600.0f, 400.0f, one, true, 64.0f);
        float cx = 0, cy = 0;
        hv::cellOrigin(0x0520, true, cx, cy);
        assert(f.toScreenX(cx) >= 0.0f && f.toScreenY(cy) >= 0.0f);
        hv::cellOrigin(0x0530, true, cx, cy);
        assert(f.toScreenX(cx + 1.0f) <= 600.0f && f.toScreenY(cy + 1.0f) <= 400.0f);
        assert(f.scale > hv::fit(600.0f, 400.0f).scale && f.scale <= 64.0f);
        hv::frameRange(f, 600.0f, 400.0f, hv::rangeOf(0, 0xFFFF), true, 64.0f);
        assert(std::fabs(f.scale - hv::fit(600.0f, 400.0f).scale) < 1e-4f && "the whole map: the fit");
        hv::frameRange(f, 600.0f, 400.0f, hv::rangeOf(0x10, 0x10), true, 20.0f);
        assert(f.scale <= 20.0f && "one byte: capped");
        std::printf("[8] range: order, rows, totals, framing\n");
    }

    // ---- 9: the minimap -----------------------------------------------------------
    {
        const float w = 800.0f, h = 600.0f, em = 13.0f;
        hv::Transform t = hv::fit(w, h);
        assert(!hv::miniMap(t, w, h, em).shown && "at the fit the map IS the overview");
        hv::zoomAt(t, w, h, 400.0f, 300.0f, 8.0f);
        hv::MiniMap m = hv::miniMap(t, w, h, em);
        assert(m.shown && m.x1 <= w && m.y0 >= 0.0f && m.x0 > w * 0.5f && m.y1 < h * 0.5f && "top right");
        assert(std::fabs((m.x1 - m.x0) - (m.y1 - m.y0)) < 0.01f && "square");
        assert(m.holds(m.x0 + 1.0f, m.y0 + 1.0f) && !m.holds(m.x0 - 1.0f, m.y0 + 1.0f));
        // The selection under it: the inset goes bottom left.
        const hv::MiniMap moved = hv::miniMap(t, w, h, em, m.x0 + 5.0f, m.y0 + 5.0f);
        assert(moved.shown && moved.x0 < w * 0.5f && moved.y0 > h * 0.5f && moved.y1 <= h);
        assert(hv::miniMap(t, w, h, em, 10.0f, 10.0f).x0 == m.x0 && "a selection elsewhere moves nothing");
        // Too small a view: no inset.
        hv::Transform small = hv::fit(120.0f, 100.0f);
        hv::zoomAt(small, 120.0f, 100.0f, 60.0f, 50.0f, 8.0f);
        assert(!hv::miniMap(small, 120.0f, 100.0f, em).shown);
        // The view rectangle lies in the inset and has the view's share of the map.
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        hv::miniView(m, t, w, h, x0, y0, x1, y1);
        assert(x0 >= m.x0 && x1 <= m.x1 && y0 >= m.y0 && y1 <= m.y1 && x1 > x0 && y1 > y0);
        const float share = (w / t.scaleX) / hv::kCanvas;
        assert(std::fabs((x1 - x0) / (m.x1 - m.x0) - share) < 1e-3f);
        // A click in the inset centres the view there; a corner is clamped.
        hv::miniPan(m, t, w, h, (m.x0 + m.x1) * 0.5f, (m.y0 + m.y1) * 0.5f);
        assert(std::fabs(t.toCanvasX(w * 0.5f) - 128.0f) < 0.01f && std::fabs(t.toCanvasY(h * 0.5f) - 128.0f) < 0.01f);
        hv::miniPan(m, t, w, h, m.x0, m.y0);
        assert(t.panX == 0.0f && t.panY == 0.0f);
        hv::miniPan(m, t, w, h, m.x1, m.y1);
        assert(std::fabs(t.toCanvasX(w) - hv::kCanvas) < 0.01f && std::fabs(t.toCanvasY(h) - hv::kCanvas) < 0.01f);
        std::printf("[9] minimap: when, where, the view rectangle, a click\n");
    }

    // ---- 10: the magnified pages ----------------------------------------------------
    {
        hv::MagMetrics m;
        m.caption = 16.0f; m.gutter = 28.0f; m.gap = 8.0f; m.minCell = 5.0f; m.maxCell = 20.0f;
        // A window taller than wide: stacked on the map's right.
        hv::MagLayout l = hv::layoutMag(700.0f, 900.0f, m);
        assert(l.shown && l.beside && !l.across && l.cell >= m.minCell && l.cell <= m.maxCell && l.cell == std::floor(l.cell));
        assert(l.mapH == 900.0f && l.mapW < 700.0f && l.mapW >= 700.0f * 0.58f - 1.0f && "the map keeps most of the width");
        for (std::size_t i = 0; i < 3; ++i) {
            assert(l.x[i] >= l.mapW + m.gap + m.gutter - 0.01f && l.x[i] + 16.0f * l.cell <= 700.0f + 0.01f);
            assert(l.y[i] >= m.caption && l.y[i] + 16.0f * l.cell <= 900.0f + 0.01f);
            if (i) assert(l.y[i] >= l.y[i - 1] + 16.0f * l.cell + m.gap + m.caption - 0.01f && "no overlap");
        }
        // A floating window, a little wider than tall: still beside — the
        // map's height is not traded for a slightly larger cell.
        l = hv::layoutMag(625.0f, 465.0f, m);
        assert(l.shown && l.beside && l.mapH == 465.0f);
        // A wide, short window (docked at the bottom): side by side on the right,
        // the map keeps its whole height.
        l = hv::layoutMag(1400.0f, 330.0f, m);
        assert(l.shown && l.beside && l.across && l.mapH == 330.0f && l.mapW >= 1400.0f * 0.58f - 1.0f);
        for (std::size_t i = 0; i < 3; ++i) {
            assert(l.x[i] >= l.mapW + m.gap + m.gutter - 0.01f && l.x[i] + 16.0f * l.cell <= 1400.0f + 0.01f);
            assert(l.y[i] >= m.caption && l.y[i] + 16.0f * l.cell <= 330.0f + 0.01f);
            if (i) assert(l.x[i] >= l.x[i - 1] + 16.0f * l.cell + m.gap + m.gutter - 0.01f && "no overlap");
        }
        // Beside would leave an unreadable cell, under does not: under the map.
        hv::MagMetrics wide = m;
        wide.minCell = 9.0f;
        l = hv::layoutMag(625.0f, 465.0f, wide);
        assert(l.shown && !l.beside && l.across && l.mapW == 625.0f && l.mapH < 465.0f && l.mapH >= 465.0f * 0.58f - 1.0f);
        for (std::size_t i = 0; i < 3; ++i) {
            assert(l.y[i] >= l.mapH + m.gap + m.caption - 0.01f && l.y[i] + 16.0f * l.cell <= 465.0f + 0.01f);
            assert(l.x[i] >= m.gutter - 0.01f && l.x[i] + 16.0f * l.cell <= 625.0f + 0.01f);
            if (i) assert(l.x[i] >= l.x[i - 1] + 16.0f * l.cell + m.gap + m.gutter - 0.01f);
        }
        // Too small: the map keeps everything.
        l = hv::layoutMag(200.0f, 150.0f, m);
        assert(!l.shown && l.mapW == 200.0f && l.mapH == 150.0f);
        int g = -1; uint16_t a = 0; float x = 0, y = 0;
        assert(!hv::magHit(l, 10.0f, 10.0f, g, a) && !hv::magCell(l, 0x0000, g, x, y));

        // Hit and cell agree, for every byte of the three pages; hex-dump order.
        l = hv::layoutMag(700.0f, 900.0f, m);
        for (std::size_t i = 0; i < 3; ++i)
            for (int b = 0; b < 256; ++b) {
                const auto address = static_cast<uint16_t>(hv::magPages()[i].base + b);
                assert(hv::magCell(l, address, g, x, y) && g == static_cast<int>(i));
                uint16_t back = 0; int gb = -1;
                assert(hv::magHit(l, x + l.cell * 0.5f, y + l.cell * 0.5f, gb, back) && gb == g && back == address);
            }
        assert(hv::magCell(l, 0x0001, g, x, y) && x == l.x[0] + l.cell && y == l.y[0] && "+1 goes ACROSS");
        assert(hv::magCell(l, 0x0010, g, x, y) && x == l.x[0] && y == l.y[0] + l.cell && "+$10 goes DOWN");
        assert(!hv::magCell(l, 0x0200, g, x, y) && !hv::magCell(l, 0xD100, g, x, y));
        assert(hv::magCell(l, 0x01FF, g, x, y) && g == 1 && hv::magCell(l, 0xD012, g, x, y) && g == 2);
        assert(!hv::magHit(l, l.x[0] - 1.0f, l.y[0], g, a) && !hv::magHit(l, 1.0f, 1.0f, g, a) && "the map is not a page");
        std::printf("[10] magnified pages: beside, under, none; hit and cell\n");
    }

    // ---- 11: labels -----------------------------------------------------------------
    {
        const float font = 13.0f;
        assert(hv::labelDraw(4.0f, 4.0f, font) == hv::LabelDraw::None);
        assert(hv::labelDraw(40.0f, 8.0f, font) == hv::LabelDraw::None && "a flat cell reads nothing");
        assert(hv::labelDraw(14.0f, 14.0f, font) == hv::LabelDraw::Marker);
        assert(hv::labelDraw(30.0f, 30.0f, font) == hv::LabelDraw::Marker && "no room above the value yet");
        assert(hv::labelDraw(40.0f, 40.0f, font) == hv::LabelDraw::Name);
        // The name goes in the margin above the value: it needs one.
        for (float c = 1.0f; c < 80.0f; c += 1.0f)
            if (hv::labelDraw(c, c, font) == hv::LabelDraw::Name) assert((c - font) * 0.5f >= font * 0.7f);
        std::printf("[11] labels: nothing, a marker, the name above the value\n");
    }

    // ---- 12: the PNG ------------------------------------------------------------------
    {
        std::vector<hv::Cell> cells(AccessHeat::kBytes);
        hv::Picture blank = hv::exportPicture(cells, false, true);
        assert(blank.width == 16 + 512 + 16 + 160 + 16 && blank.height == 16 + 512 + 16);
        assert(blank.rgba.size() == static_cast<std::size_t>(blank.width) * static_cast<std::size_t>(blank.height));
        cells[0x0000].k[AccessHeat::Write] = 255;       // bottom left of the map, top left of the zero page
        cells[0xFFFF].k[AccessHeat::Exec] = 255;        // top right of the map
        cells[0x01FF].k[AccessHeat::Read] = 255;        // the stack grid's last cell
        cells[0xD012].k[AccessHeat::Write] = 255;       // the I/O grid, row 1, column 2
        const hv::Picture p = hv::exportPicture(cells, false, true);
        const auto at = [&](const hv::Picture& pic, int x, int y) {
            return pic.rgba[static_cast<std::size_t>(y) * static_cast<std::size_t>(pic.width) + static_cast<std::size_t>(x)];
        };
        const auto changed = [&](int x, int y) { return at(p, x, y) != at(blank, x, y); };
        assert(changed(16, 16 + 510) && changed(17, 16 + 511) && "$0000: bottom left, two pixels a byte");
        assert(!changed(18, 16 + 511) && !changed(16, 16 + 509));
        assert(changed(16 + 510, 16) && changed(16 + 511, 17) && "$FFFF: top right");
        const int gx = 16 + 512 + 16;
        assert(changed(gx, 16) && changed(gx + 8, 16 + 8) && !changed(gx + 9, 16) && "zero page $00, and its seam");
        assert(changed(gx + 150, 16 + 176 + 150) && "stack $FF: the second grid's last cell");
        assert(changed(gx + 20, 16 + 2 * 176 + 10) && "I/O $12: third grid, column 2, row 1");
        assert(!changed(gx + 30, 16 + 2 * 176 + 10));
        for (uint32_t px : p.rgba) assert((px >> 24) == 0xFF && "opaque");
        // Top-down: $0000 is at the top.
        const hv::Picture down = hv::exportPicture(cells, false, false);
        assert(at(down, 16, 16) != at(blank, 16, 16));
        // Not the 64 KB: a background, no crash.
        std::vector<hv::Cell> few(10);
        assert(hv::exportPicture(few, false, true).rgba == std::vector<uint32_t>(blank.rgba.size(), 0xFF110E0Du));
        std::printf("[12] PNG: the map, the three pages, the seams\n");
    }

    // ---- 13: the saved options ------------------------------------------------------
    {
        const hv::Options d;
        assert(hv::optionsText(hv::parseOptions("")) == hv::optionsText(d) && "nothing saved: the defaults");
        hv::Options o;
        o.style.cumulative = true; o.style.fadeSeconds = 2.5f; o.style.trail = false;
        o.style.show[AccessHeat::Read] = false;
        o.minimap = false; o.labels = false; o.pages = false;
        const std::string text = hv::optionsText(o);
        assert(text.find('\n') == std::string::npos && text.find(',') == std::string::npos && "one line, no locale");
        const hv::Options back = hv::parseOptions(text);
        assert(hv::optionsText(back) == text);
        assert(back.style.cumulative && !back.style.trail && !back.style.show[AccessHeat::Read]);
        assert(back.style.show[AccessHeat::Write] && back.style.show[AccessHeat::Exec]);
        assert(std::fabs(back.style.fadeSeconds - 2.5f) < 1e-3f && !back.minimap && !back.labels && !back.pages);
        // A word from a later version, a word with no '=', a trailing newline.
        const hv::Options grown = hv::parseOptions("glow=1 nonsense pages=0 minimap=0\n");
        assert(!grown.pages && !grown.minimap && grown.labels && !grown.style.cumulative);
        // A damaged fade keeps the default; an absurd one is clamped.
        assert(hv::parseOptions("fade_ms=abc").style.fadeSeconds == d.style.fadeSeconds);
        assert(hv::parseOptions("fade_ms=").style.fadeSeconds == d.style.fadeSeconds);
        assert(hv::parseOptions("fade_ms=-5").style.fadeSeconds == d.style.fadeSeconds);
        assert(hv::parseOptions("fade_ms=1").style.fadeSeconds == hv::kFadeMin);
        assert(hv::parseOptions("fade_ms=99999999999999999999").style.fadeSeconds == d.style.fadeSeconds);
        assert(hv::parseOptions("fade_ms=90000").style.fadeSeconds == hv::kFadeMax);
        assert(hv::parseOptions("mode=sideways").style.cumulative == false);
        std::printf("[13] options: round trip, unknown words, a damaged file\n");
    }
    return 0;
}
