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
//   7. the hottest bytes and the regions.

#include "AccessHeat.h"
#include "HeatmapView.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>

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
    return 0;
}
