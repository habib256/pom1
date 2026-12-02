#include "Screen_ImGui.h"
#include "ResourceLocator.h"
#include "ScreenText.h"
#include "ScreenshotExport.h"
#include "UiProbe.h"
#include "PomRenderer.h"
#include "Pom1CrtEffects.h"
#include "PomVersion.h"   // POM1_VERSION_STRING (generated from VERSION)
#include "SnapshotIO.h"
#include "imgui.h"
#include <cstring>
#include <cmath>
#include <algorithm>
#include <array>
#include <fstream>

// Glyph atlas now routes through PomRenderer — no direct GL includes needed.

namespace {

/** 5 colonnes × 8 lignes dans la ROM (ligne 7 = descentes y, g, p, q, j, …). */
constexpr int kCharmapVisibleRows = 8;
constexpr int kCharmapVisibleCols = 5;   // nominal font width — drives the geometry
// Glyph pixels live in bits 1..6 of each ROM byte, so scan 6 columns when
// rasterising. Almost every glyph fits in bits 1..5 (the nominal 5-wide font),
// but '_' ($5F, row7 = $7E) and the control block ($01, never displayed) set
// bit 6 — a 6th dot a 5-column scan silently clips. Dot 6 lands on the last
// column of the 7-dot cell (kGlyphXOffset 1 + 6 = 7), so it stays in-cell and
// in-bounds; glyphs without bit 6 are unaffected.
constexpr int kCharmapGlyphBits = 6;

}

Screen_ImGui::Screen_ImGui() = default;   // the model loads the charmap and powers on

Screen_ImGui::~Screen_ImGui()
{
    destroyScreenFramebuffer();
}

void Screen_ImGui::destroyScreenFramebuffer()
{
    if (screenFbTexture) {
        if (auto* r = pom1::renderer()) r->destroyTexture(screenFbTexture);
        screenFbTexture = nullptr;
    }
    screenFbUploaded = false;
    screenFbContentValid = false;
}

void Screen_ImGui::buildScreenFramebuffer(const std::array<char, BUFFER_SIZE>& grid,
                                          bool bakeRefreshDots)
{
    // Rasterise the whole 40×24 grid into ONE native-resolution RGBA texture:
    // every character cell is kNativeCellW × kNativeCellH dots, the 5×8 charmap
    // glyph inset by kGlyphXOffset. White, fully-opaque dots on a transparent
    // field — the per-mode colour + brightness/contrast come from the AddImage
    // tint at draw time, so no per-mode bake and no rebuild on a colour change.
    auto* r = pom1::renderer();
    if (!r) return;          // headless / pre-init — caller falls back to per-cell

    // White, opaque dots on a transparent field; the refresh dots only on the
    // shader-CRT path, so they ride the same barrel/scanline/mask warp as the
    // glyphs instead of floating flat above the curved image.
    screenFb.resize(static_cast<size_t>(kFbWidth) * kFbHeight);
    rasterize(grid, glyphs(), screenFb.data(), bakeRefreshDots);
    screenFbDotsBaked = bakeRefreshDots;

    // Filter::Nearest matches the GEN2/TMS9918/GT-6144 framebuffers: crisp
    // pixel-art under both backends (GL honours it; the Metal patch forces
    // nearest globally anyway).
    if (!screenFbTexture)
        screenFbTexture = r->createTexture(kFbWidth, kFbHeight,
                                           pom1::PomRenderer::Filter::Nearest);
    r->updateTexture(screenFbTexture, screenFb.data());
    screenFbUploaded = true;
}

ImVec2 Screen_ImGui::computeApple1CellDimensions(ImVec2 charSize)
{
    const float cellHeight = charSize.y * kCellHeightFontScale;
    const float cellWidth = cellHeight * (kApple1ViewportAspectRatio * static_cast<float>(kApple1Rows) /
                                          static_cast<float>(kApple1Columns)) *
                            kApple1RasterWidthScale;
    return ImVec2(cellWidth, cellHeight);
}

void Screen_ImGui::drawCharmapGlyph(ImDrawList* drawList, float x, float y, float cellWidth, float cellHeight,
                                    unsigned char glyphIndex, ImU32 color, bool crispGlow) const
{
    if (!charmapLoaded() || glyphIndex >= glyphs().size()) {
        return;
    }

    // Avec kApple1ViewportAspectRatio, ~60%/72% donne des « pixels » 5×8 quasi carrés à l’écran
    const float glyphAreaW = cellWidth * 0.60f;
    const float glyphAreaH = cellHeight * 0.72f;
    const float gapX = std::max(1.0f, glyphAreaW / 22.0f);
    const float gapY = std::max(1.0f, glyphAreaH / 28.0f);
    const float pixelW = std::max(1.0f, (glyphAreaW - gapX * (kCharmapVisibleCols - 1)) / kCharmapVisibleCols);
    const float pixelH = std::max(1.0f, (glyphAreaH - gapY * (kCharmapVisibleRows - 1)) / kCharmapVisibleRows);
    const float glyphW = pixelW * kCharmapVisibleCols + gapX * (kCharmapVisibleCols - 1);
    const float glyphH = pixelH * kCharmapVisibleRows + gapY * (kCharmapVisibleRows - 1);
    const float offsetX = x + (cellWidth - glyphW) * 0.5f;
    const float offsetY = y + (cellHeight - glyphH) * 0.5f;
    const float rounding = std::max(0.5f, std::min(pixelW, pixelH) * 0.22f);
    float glowScaleX = 1.85f;
    float glowScaleY = 0.22f;
    float glowAlpha = 0.16f;
    float glowMinX = 3.4f;
    float glowMinY = 0.35f;
    switch (monitorMode) {
    case MonitorMode::Amber:
        glowScaleX = 1.55f;
        glowScaleY = 0.30f;
        glowAlpha = 0.30f;
        glowMinX = 2.8f;
        glowMinY = 0.45f;
        break;
    case MonitorMode::Monochrome:
        glowScaleX = 1.65f;
        glowScaleY = 0.28f;
        glowAlpha = 0.34f;
        glowMinX = 2.8f;
        glowMinY = 0.45f;
        break;
    case MonitorMode::Green:
    default:
        glowScaleX = 1.45f;
        glowScaleY = 0.20f;
        glowAlpha = 0.28f;
        glowMinX = 2.4f;
        glowMinY = 0.30f;
        break;
    }
    if (crispGlow) {
        glowAlpha *= 0.45f;
    }
    const float glowPadX = std::max(glowMinX, pixelW * glowScaleX);
    const float glowPadY = std::max(glowMinY, pixelH * glowScaleY);
    ImVec4 colorF = ImGui::ColorConvertU32ToFloat4(color);
    ImVec4 glowF = colorF;
    glowF.w *= glowAlpha;
    const ImU32 glowColor = ImGui::ColorConvertFloat4ToU32(glowF);

    const auto& glyph = glyphs()[glyphIndex];
    for (int row = 0; row < kCharmapVisibleRows; ++row) {
        const unsigned char bits = glyph[row];
        for (int col = 0; col < kCharmapGlyphBits; ++col) {
            const unsigned char mask = static_cast<unsigned char>(1u << (col + 1));
            if ((bits & mask) == 0) {
                continue;
            }

            const float px = offsetX + col * (pixelW + gapX);
            const float py = offsetY + row * (pixelH + gapY);
            drawList->AddRectFilled(ImVec2(px - glowPadX, py - glowPadY),
                                    ImVec2(px + pixelW + glowPadX, py + pixelH + glowPadY),
                                    glowColor, rounding + glowPadY);
            drawList->AddRectFilled(ImVec2(px, py), ImVec2(px + pixelW, py + pixelH), color, rounding);
        }
    }
}

void Screen_ImGui::drawCRTBackdrop(float x0, float y0, float x1, float y1, bool charmapDisplay)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImVec4 phosphorTint;
    switch (monitorMode) {
    case MonitorMode::Amber:
        phosphorTint = ImVec4(0.85f, 0.45f, 0.10f, 0.12f);
        break;
    case MonitorMode::Monochrome:
        phosphorTint = ImVec4(1.0f, 1.0f, 1.0f, 0.12f);
        break;
    case MonitorMode::Green:
    default:
        phosphorTint = ImVec4(0.10f, 0.95f, 0.10f, 0.10f);
        break;
    }
    if (charmapDisplay) {
        phosphorTint.w *= 0.28f;
    }

    const ImU32 brightLineColor = ImGui::ColorConvertFloat4ToU32(phosphorTint);
    const float dimLineMul = charmapDisplay ? 0.78f : 0.55f;
    const ImVec4 baseTint = ImGui::ColorConvertU32ToFloat4(brightLineColor);
    // AddRectFilled at integer Y, NOT AddLine: ImGui's AA line rasteriser
    // attenuates a sub-2-px line to a fraction of its alpha on macOS GL 3.2 /
    // WebGL2 — the exact reason drawCRTScanlines was rewritten — so AddLine here
    // washed the phosphor bands out and let them drift sub-pixel on resize. A
    // 1-px solid rect anchored to an integer Y hits the display pixel at the
    // intended alpha on both backends.
    const int iy0 = static_cast<int>(std::floor(y0));
    const int iy1 = static_cast<int>(std::ceil(y1));
    for (int py = iy0; py < iy1; ++py) {
        const float lineAlpha = ((py - iy0) & 1) == 0 ? 1.0f : dimLineMul;
        ImVec4 varied = baseTint;
        varied.w *= lineAlpha;
        dl->AddRectFilled(ImVec2(x0, static_cast<float>(py)),
                          ImVec2(x1, static_cast<float>(py) + 1.0f),
                          ImGui::ColorConvertFloat4ToU32(varied));
    }
}

// DRAM refresh crosstalk artefact — matched to the real Apple-1 photo
// (doc/reference/Artefacts.jpg). Layout reported by direct observation:
//
//   - Row 0 (top)        : 4 dots — refresh-slot crosstalk only.
//   - Rows 1..24 (24)    : 20 dots — refresh slots + bus crosstalk on
//                          every other char cycle.
//   - Rows 25..27 (3)    : 4 dots each — same as top, three trailing
//                          blanking lines at the bottom.
//
// Total = 4 + 24×20 + 3×4 = 496 dashes / 28 rows.
//
// Vertical pitch IS cellH (one char-row period of horizontal-scan timing).
// The 24 active rows therefore land exactly at the bottoms of the 24 text
// character rows — that is *where the décalage was*: previously the 28
// rows were compressed into the 24·cellH text-grid height, producing a
// progressive drift that pulled the last active row up to ~y0+21·cellH
// instead of y0+24·cellH. The 4 blanking rows (1 top + 3 bottom) now
// extend into the over-scan above and below the text grid — matching the
// real CRT photo where they live outside the active text area.
//
// Anchor: the first dot of the FIRST 20-dot row (row 1) lives at
//   (x0 + cellW, y0 + cellH) — the bottom-right corner of char(0,0).
//
// Horizontal positions are pinned to char-cell right edges:
//   - 4-dot rows  : every 10 chars  → x = cellW, 11·cellW, 21·cellW, 31·cellW
//                   (corresponds to the H10·H6 NAND slots $C9/$D9/$E9/$F9).
//   - 20-dot rows : every 2 chars   → x = cellW, 3·cellW, …, 39·cellW.
//
// UncleBernie + applefritter Jan 2022 thread describes the refresh slot
// mechanism; the silicon photo establishes the visible layout.
void Screen_ImGui::drawCRTRefreshDots(float x0, float y0, float x1, float y1,
                                      bool /*charmapDisplay*/)
{
    constexpr int kCharCols   = 40;
    constexpr int kCharRows   = 24;
    constexpr int kTopRows    = 1;
    constexpr int kActiveRows = 24;
    constexpr int kBotRows    = 3;
    const float w = x1 - x0;
    const float h = y1 - y0;
    if (w <= 0.0f || h <= 0.0f) return;
    const float cellW = w / static_cast<float>(kCharCols);
    const float cellH = h / static_cast<float>(kCharRows);
    // Row pitch = one character-row period (= cellH). Row 1 anchors at
    // y = cellH; row 24 lands at y = 24·cellH = h. Row 0 (top blanking)
    // sits at y = 0 (top edge); rows 25..27 (bottom blanking) extend
    // 1·cellH, 2·cellH, 3·cellH below the text grid into the parent
    // window's CRT envelope.
    const float rowStep = cellH;
    // Small vertical-rectangle marker — taller than wide but compact.
    const float dashW = std::min(2.0f, std::max(1.0f, cellW   * 0.10f));
    const float dashH = std::min(3.0f, std::max(1.5f, rowStep * 0.28f));
    ImU32 dotCol;
    switch (monitorMode) {
        case MonitorMode::Amber:
            dotCol = IM_COL32(255, 210, 140, 33);
            break;
        case MonitorMode::Monochrome:
            dotCol = IM_COL32(235, 235, 235, 31);
            break;
        case MonitorMode::Green:
        default:
            dotCol = IM_COL32(170, 255, 180, 33);
            break;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // rowIndex=1 lands exactly at y = cellH (anchor — bottom-right of
    // char(0,0)); rowIndex=0 lands at y = cellH - rowStep (the leading
    // 4-dot row near the top edge); rowIndex=27 lands at y = h.
    // Shift the whole dot field up by 6 screen px (requested look — the
    // refresh dots sit slightly above the char-cell bottom edge).
    constexpr float kDotVerticalShiftPx = 6.0f;
    auto paintRow = [&](int rowIndex, auto&& xForIndex, int dotCount) {
        const float cy  = y0 + cellH + (rowIndex - 1) * rowStep - kDotVerticalShiftPx;
        const float py0 = cy - dashH * 0.5f;
        const float py1 = cy + dashH * 0.5f;
        for (int i = 0; i < dotCount; ++i) {
            const float cx = x0 + xForIndex(i);
            // Tall slash anchored on its right edge so the X coordinate
            // sits exactly on the char's right border (= bottom-right
            // corner pinning, per the silicon photo).
            dl->AddRectFilled(ImVec2(cx - dashW, py0),
                              ImVec2(cx,         py1),
                              dotCol);
        }
    };

    // 20-dot row column selector: char right edges 1, 3, 5, …, 39 → x = (2i+1)·cellW
    auto twentyDotX = [cellW](int i) { return (2 * i + 1) * cellW; };
    // 4-dot row column selector: each lands on the 5th, 10th, 15th, 20th
    // dot of the 20-dot row above → indices 4, 9, 14, 19 in the 20-dot
    // pattern → x = 9, 19, 29, 39 cellW (right edges of chars 8/18/28/38,
    // matching the H10·H6 NAND slot spacing of 10 chars).
    auto fourDotX   = [cellW](int i) { return (i * 10 + 9) * cellW; };

    // --- Top blanking band: 1 row of 4 dots -------------------------------
    paintRow(0, fourDotX, 4);

    // --- Body: 24 rows × 20 dots -----------------------------------------
    for (int r = 0; r < kActiveRows; ++r) {
        paintRow(kTopRows + r, twentyDotX, 20);
    }

    // --- Bottom blanking band: 3 rows × 4 dots ---------------------------
    for (int b = 0; b < kBotRows; ++b) {
        paintRow(kTopRows + kActiveRows + b, fourDotX, 4);
    }
}

void Screen_ImGui::drawCRTScanlines(float x0, float y0, float x1, float y1, bool charmapDisplay)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Dense CRT scanline mesh: one 1-pixel dark row every 2 display pixels.
    //
    // Implementation: AddRectFilled at integer Y coordinates, NOT AddLine.
    // ImGui's anti-aliased line rasterizer (used by AddLine on both macOS
    // OpenGL 3.2 and WASM WebGL2/GL-ES3) attenuates a sub-2-px thick line by
    // the coverage factor of each touched display pixel, so `thickness 1.15,
    // alpha 0.30` ends up with an effective opacity around 0.05–0.10 —
    // visually indistinguishable from no scanlines. Drawing a 1-px tall
    // solid rect at an integer Y skips the AA path entirely and hits the
    // display pixel at the full slider alpha on both backends.
    //
    // Integer coords also anchor each dark row to an exact display pixel so
    // the pattern does not drift under the glyphs when the window is
    // resized — resizing only adds / removes full-pixel rows at the bottom
    // of the raster, never shifts existing rows sub-pixel.
    //
    // All rects share the white-pixel ImGui fallback texture, so ImGui
    // batches the whole pattern into a single GL draw call (~400 quads for a
    // 800-px raster height, fully GPU-bound).
    (void)charmapDisplay;
    const ImU32 scanColor = IM_COL32(0, 0, 0, (int)(crtScanlineAlpha * 255));
    const int iy0 = static_cast<int>(std::floor(y0));
    const int iy1 = static_cast<int>(std::ceil(y1));
    for (int py = iy0 + 1; py < iy1; py += 2) {
        dl->AddRectFilled(ImVec2(x0, static_cast<float>(py)),
                          ImVec2(x1, static_cast<float>(py) + 1.0f),
                          scanColor);
    }
}

void Screen_ImGui::render()
{
    // The model's clock: blink and the power-on sequence count 60 Hz frames.
    advanceSeconds(static_cast<double>(ImGui::GetIO().DeltaTime));

    takeDirty();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 4));

    const bool useCharmapRenderer = charmapLoaded() &&
        characterRenderMode == CharacterRenderMode::Apple1Charmap;

    ImVec4 textColor;
    ImVec4 windowBg;
    if (monitorMode == MonitorMode::Green) {
        textColor = ImVec4(0.70f, 1.0f, 0.70f, 1.0f);
        windowBg = ImVec4(0.0f, 0.02f, 0.0f, 1.0f);
    } else if (monitorMode == MonitorMode::Amber) {
        textColor = ImVec4(1.0f, 0.92f, 0.60f, 1.0f);
        windowBg = ImVec4(0.04f, 0.015f, 0.0f, 1.0f);
    } else {
        textColor = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        windowBg = ImVec4(0.0f, 0.0f, 0.0f, 1.0f);
    }

    if (useCharmapRenderer) {
        // Per-phosphor tints. The background is a faint phosphor-coloured black
        // rather than pure #000 — a real tube's unlit glass keeps a low ambient
        // glow of its phosphor, which reads as more "CRT" than a dead-black field
        // and gives the lit dots something warm to bloom against.
        if (monitorMode == MonitorMode::Green) {          // P1 phosphor (blue-green)
            textColor = ImVec4(0.42f, 1.0f, 0.52f, 1.0f);
            windowBg  = ImVec4(0.0f, 0.020f, 0.008f, 1.0f);
        } else if (monitorMode == MonitorMode::Amber) {   // P3 phosphor (warm amber)
            textColor = ImVec4(1.0f, 0.82f, 0.32f, 1.0f);
            windowBg  = ImVec4(0.024f, 0.011f, 0.0f, 1.0f);
        } else {                                          // white / P4 (slightly cool)
            textColor = ImVec4(0.96f, 0.98f, 1.0f, 1.0f);
            windowBg  = ImVec4(0.006f, 0.006f, 0.010f, 1.0f);
        }
    }

    // Apply brightness and contrast adjustments
    // Contrast: scale color channels around 0.5 midpoint
    // Brightness < 1: dim (multiply). Brightness > 1: bloom toward white (lerp to 1.0)
    auto adjust = [&](float c) {
        c = (c - 0.5f) * contrast + 0.5f;
        if (brightness <= 1.0f)
            c *= brightness;
        else
            c = c + (1.0f - c) * (brightness - 1.0f);
        return c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
    };
    textColor.x = adjust(textColor.x);
    textColor.y = adjust(textColor.y);
    textColor.z = adjust(textColor.z);
    // Brighten background slightly when brightness > 1
    if (brightness > 1.0f) {
        float bgBoost = (brightness - 1.0f) * 0.05f;
        windowBg.x = std::min(1.0f, windowBg.x + bgBoost);
        windowBg.y = std::min(1.0f, windowBg.y + bgBoost);
        windowBg.z = std::min(1.0f, windowBg.z + bgBoost);
    }

    ImGui::PushStyleColor(ImGuiCol_WindowBg, windowBg);

    ImGui::PushFont(ImGui::GetIO().Fonts->Fonts[0]);
    ImVec2 charSize = ImGui::CalcTextSize("M");

    const ImVec2 cellDim = computeApple1CellDimensions(charSize);
    const float cellWidth = cellDim.x;
    const float cellHeight = cellDim.y;

    // Taille « nominale » du raster (hauteur = police ; largeur = ratio matériel × kApple1RasterWidthScale)
    const float nomW = cellWidth * static_cast<float>(SCREEN_WIDTH) * scale;
    const float nomH = cellHeight * static_cast<float>(SCREEN_HEIGHT) * scale;

    // Zone dessinable sous la barre de titre (pas GetWindowSize, qui inclut la décoration)
    ImVec2 avail = ImGui::GetContentRegionAvail();
    // Fraction de la largeur utile utilisée pour dimensionner le raster (proche de 1 = peu de bandes latérales)
    constexpr float kRasterHorizontalFill = 0.97f;
    const float fitW = avail.x * kRasterHorizontalFill;
    const float safeNomW = std::max(nomW, 1.0f);
    const float safeNomH = std::max(nomH, 1.0f);
    float layoutScale = 1.0f;
    if (fitW > 1.0f && avail.y > 1.0f)
        layoutScale = std::min(fitW / safeNomW, avail.y / safeNomH);

    const ImVec2 screenSize(nomW * layoutScale, nomH * layoutScale);

    ImVec2 cursorPos = ImGui::GetCursorPos();
    // Absolute rect of the WHOLE screen panel's content region (before centring
    // the raster). The CRT scanlines + phosphor bands cover this full area, not
    // just the centred text raster, so the scanline mesh runs edge-to-edge like
    // a real tube — the black margins around the 40×24 grid get scanned too.
    const ImVec2 crtFullMin = ImGui::GetCursorScreenPos();
    const ImVec2 crtFullMax(crtFullMin.x + avail.x, crtFullMin.y + avail.y);
    ImGui::SetCursorPos(ImVec2(
        cursorPos.x + std::max(0.0f, (avail.x - screenSize.x) * 0.5f),
        cursorPos.y + std::max(0.0f, (avail.y - screenSize.y) * 0.5f)));
    ImGui::Dummy(screenSize);
    const ImVec2 rasterMin = ImGui::GetItemRectMin();
    // Snap the draw rect to whole display pixels. The framebuffer is nearest-
    // sampled, so a fractional origin/size makes some Apple-1 dots land one
    // display pixel wider than their neighbours — a visible shimmer, worst while
    // resizing. Rounding origin AND size keeps the dot pitch uniform across the
    // raster. Layout still reserved the un-snapped screenSize above; every draw
    // pass (glyph FB, phosphor bloom, CRT backdrop/scanlines, DRAM dots) shares
    // this snapped rect so they stay pixel-aligned with each other.
    const ImVec2 drawMin(std::floor(rasterMin.x + 0.5f), std::floor(rasterMin.y + 0.5f));
    const ImVec2 drawSize(std::floor(screenSize.x + 0.5f), std::floor(screenSize.y + 0.5f));

    // Universal shader CRT post-process (GEN2/TMS-style scanlines, phosphor,
    // shadow mask, barrel …). When it is active it re-creates the whole CRT
    // look on the GPU from the framebuffer, so the built-in ImGui overlays
    // (phosphor-band backdrop, glow bloom, dark scanlines) are all skipped to
    // avoid double-dipping. crtEffect (the legacy overlay toggle) still gates
    // those overlays when the shader path is off.
    const bool crtStackActive = crtEffects && crtEffects->active();

    // CRT pass 1/2 — phosphor-band backdrop. Drawn BEFORE the glyph pass so
    // the alternating tinted lines never cut across a character. The dark
    // scanlines are now a separate pass below, drawn AFTER the glyphs with a
    // reduced alpha so the CRT effect stays visible over the text (as on a
    // real CRT) without reintroducing the hard dark bars that used to bisect
    // every glyph when the whole overlay sat on top.
    if (crtEffect && !crtStackActive) {
        drawCRTBackdrop(crtFullMin.x, crtFullMin.y,
                        crtFullMax.x, crtFullMax.y, useCharmapRenderer);
    }

    {
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        ImU32 col = ImGui::ColorConvertFloat4ToU32(textColor);

        const float scaledCellW = cellWidth * scale * layoutScale;
        const float scaledCellH = cellHeight * scale * layoutScale;
        const float textScale = scale * layoutScale;

        // Build the "effective" character grid (apply cursor override + power-on
        // pattern) — this is what the screen would show. Comparing it against
        // last frame tells us whether the native framebuffer needs re-rasterising.
        const Grid effective = effectiveGrid(showCursor);

        // On the shader-CRT path the DRAM refresh dots are baked into the
        // native framebuffer (so they warp with the glyphs) instead of being
        // drawn as the flat overlay below.
        const bool bakeDotsInFb = dramRefreshDotsEnabled && crtStackActive
                                  && useCharmapRenderer;

        if (useCharmapRenderer) {
            // Re-rasterise the native-resolution framebuffer only when the grid
            // content changed (idle Wozmon / paused BASIC keep it valid for many
            // frames, so most frames are a single AddImage with no upload) — or
            // when the dots-baked state flips (CRT shader / dots toggles).
            if (!screenFbContentValid || !screenFbUploaded
                || bakeDotsInFb != screenFbDotsBaked
                || effective != lastEffectiveGrid) {
                buildScreenFramebuffer(effective, bakeDotsInFb);
                lastEffectiveGrid = effective;
                screenFbContentValid = true;
            }
        } else {
            screenFbContentValid = false;   // force rebuild when charmap returns
            screenFbDotsBaked = false;      // FB not drawn → dots come from the overlay
        }

        if (useCharmapRenderer && screenFbUploaded && crtStackActive) {
            // Universal CRT post-process path: route the native 280×192 FB
            // through the shader (scanlines / phosphor / mask / barrel) at the
            // on-screen size, then draw the processed image once. The monitor
            // tint still comes from the AddImage(col) param, so Green/Amber/
            // Mono keep working over the CRT glass.
            const ImVec2 fbP0 = drawMin;
            const ImVec2 fbP1(drawMin.x + drawSize.x, drawMin.y + drawSize.y);
            const ImTextureID crtTex = crtEffects->apply(
                pom1::Pom1CrtEffects::Slot::TextScreen, screenFbTexture,
                kFbWidth, kFbHeight,
                std::max(1, static_cast<int>(drawSize.x)),
                std::max(1, static_cast<int>(drawSize.y)));
            drawList->AddImage(crtTex, fbP0, fbP1,
                               ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), col);
        } else if (useCharmapRenderer && screenFbUploaded) {
            // One image, scaled to the display rect — the ONLY resample in the
            // pipeline. The 280×192 native FB is squished to the
            // kApple1RasterWidthScale aspect by the rect itself (the non-square
            // Apple-1 dot), so no separate correction is needed.
            const ImTextureID fbTex = pom1::renderer()
                                        ? pom1::renderer()->asImTextureID(screenFbTexture)
                                        : (ImTextureID)0;
            const ImVec2 fbP0 = drawMin;
            const ImVec2 fbP1(drawMin.x + drawSize.x, drawMin.y + drawSize.y);

            // Phosphor bloom — recovers the soft halo the old per-glyph atlas
            // baked, now as an OVERLAY rather than a baked texture. Redraw the
            // same FB several times, spread by sub-dot offsets at low alpha,
            // BEHIND the crisp pass below — so the lit-dot cores stay sharp
            // (full-alpha image on top) while a soft halo blooms around them.
            // Three rings: a tight core halo (rounds each dot), a mid horizontal
            // pair, and a wide low-alpha horizontal bleed that mimics the
            // composite-video smear of real Apple-1 dots. The halo colour is the
            // phosphor tint pulled a little toward white — a hot phosphor
            // desaturates at the core of its glow.
            if (phosphorGlow) {
                const float dotW = drawSize.x / static_cast<float>(kFbWidth);
                const float dotH = drawSize.y / static_cast<float>(kFbHeight);
                float glowA;   // per-mode base alpha (amber/mono phosphors bloom more)
                switch (monitorMode) {
                case MonitorMode::Amber:      glowA = 0.20f; break;
                case MonitorMode::Monochrome: glowA = 0.22f; break;
                case MonitorMode::Green:
                default:                      glowA = 0.16f; break;
                }
                ImVec4 glowBase = textColor;
                glowBase.x += (1.0f - glowBase.x) * 0.18f;
                glowBase.y += (1.0f - glowBase.y) * 0.18f;
                glowBase.z += (1.0f - glowBase.z) * 0.18f;
                struct GlowTap { float dx, dy, w; };
                static constexpr GlowTap kGlow[] = {
                    {-0.6f,  0.0f, 1.00f}, { 0.6f,  0.0f, 1.00f},   // tight core (H)
                    { 0.0f, -0.6f, 0.62f}, { 0.0f,  0.6f, 0.62f},   //   core (V)
                    {-0.6f, -0.6f, 0.34f}, { 0.6f, -0.6f, 0.34f},   //   core (diag)
                    {-0.6f,  0.6f, 0.34f}, { 0.6f,  0.6f, 0.34f},   //   (rounds the halo)
                    {-1.3f,  0.0f, 0.44f}, { 1.3f,  0.0f, 0.44f},   // mid horizontal
                    {-2.4f,  0.0f, 0.18f}, { 2.4f,  0.0f, 0.18f},   // wide composite bleed
                };
                for (const GlowTap& g : kGlow) {
                    ImVec4 gf = glowBase; gf.w = glowA * g.w;
                    const ImU32 gc = ImGui::ColorConvertFloat4ToU32(gf);
                    const float ox = g.dx * dotW, oy = g.dy * dotH;
                    drawList->AddImage(fbTex,
                        ImVec2(fbP0.x + ox, fbP0.y + oy),
                        ImVec2(fbP1.x + ox, fbP1.y + oy),
                        ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), gc);
                }
            }

            // Crisp dot cores on top of the bloom.
            drawList->AddImage(fbTex, fbP0, fbP1,
                               ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), col);
        } else {
            // Fallback paths: HostAscii debug mode, or charmap without a live
            // renderer (headless). Each is rare and walks the grid linearly.
            for (int y = 0; y < SCREEN_HEIGHT; ++y) {
                for (int x = 0; x < SCREEN_WIDTH; ++x) {
                    unsigned char c = static_cast<unsigned char>(effective[y * SCREEN_WIDTH + x]);
                    const float px = drawMin.x + static_cast<float>(x) * scaledCellW;
                    const float py = drawMin.y + static_cast<float>(y) * scaledCellH;
                    if (useCharmapRenderer) {
                        if (c == 0) continue;
                        const unsigned char glyph = static_cast<unsigned char>(c & 0x7F);
                        drawCharmapGlyph(drawList, px, py, scaledCellW, scaledCellH, glyph, col, true);
                    } else {
                        if (c == 0) c = ' ';
                        if (c == ' ') continue;
                        const float hostTextScale = textScale * hostAsciiGlyphScale;
                        const float charOffsetX = (scaledCellW - charSize.x * hostTextScale) * 0.5f;
                        const float charOffsetY = (scaledCellH - charSize.y * hostTextScale) * 0.5f + scaledCellH * 0.08f;
                        char str[2] = { static_cast<char>(c), 0 };
                        drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize() * hostTextScale,
                                          ImVec2(px + charOffsetX, py + charOffsetY), col, str);
                    }
                }
            }
        }
    }

    // CRT pass 2/2 — dark scanlines on top of the glyphs. Reduced alpha
    // (drawCRTScanlines) keeps the scanline pattern visible across the text
    // without the hard bisecting bars that the pre-split version produced.
    if (crtEffect && !crtStackActive) {
        drawCRTScanlines(crtFullMin.x, crtFullMin.y,
                         crtFullMax.x, crtFullMax.y, useCharmapRenderer);
    }
    // DRAM refresh crosstalk dots — painted on top of scanlines so they
    // remain visible inside the dark mesh. Drawn regardless of crtEffect and
    // of silicon mode: shown by default (dramRefreshDotsEnabled = true) as a
    // permanent part of the Apple-1 screen look. On the shader-CRT path the
    // dots are baked into the framebuffer instead (screenFbDotsBaked — see
    // buildScreenFramebuffer) so they follow the barrel warp; the flat
    // overlay would float above the curved image.
    if (dramRefreshDotsEnabled && !screenFbDotsBaked) {
        drawCRTRefreshDots(drawMin.x, drawMin.y,
                           drawMin.x + drawSize.x, drawMin.y + drawSize.y, useCharmapRenderer);
    }

    ImGui::PopFont();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(2);
}

void Screen_ImGui::deserialize(pom1::SnapshotReader& r)
{
    pom1::Apple1Terminal::deserialize(r);
    screenFbContentValid = false;     // force a fresh render of the restored grid
}

std::string Screen_ImGui::copyTextToClipboard() const
{
    const std::string copied = pom1::screentext::tidy(text());
    ImGui::SetClipboardText(copied.c_str());
    pom1::uiprobe::setf("screen.copied", "%d lines, %zu characters", pom1::screentext::lineCount(copied), copied.size());
    if (copied.empty()) return "The screen is blank: nothing copied";
    return "Copied " + std::to_string(pom1::screentext::lineCount(copied)) + " lines of screen text";
}

std::string Screen_ImGui::saveScreenshot() const
{
    constexpr int kScale = 3;
    std::vector<uint32_t> raster(static_cast<std::size_t>(kRasterWidth) * static_cast<std::size_t>(kRasterHeight));
    pom1::Apple1Terminal::render(raster.data(), false);
    const std::vector<uint32_t> picture = pom1::screenshot::scaled(raster.data(), kRasterWidth, kRasterHeight, kScale);
    std::string path, error;
    if (pom1::screenshot::saveNumbered("screenshots", "pom1_screen_", picture.data(), kRasterWidth * kScale,
                                       kRasterHeight * kScale, path, error)) {
        pom1::uiprobe::set("screen.saved", path);
        return "Saved " + path;
    }
    pom1::uiprobe::set("screen.saved", "ERROR " + error);
    return "Screenshot: " + error;
}
