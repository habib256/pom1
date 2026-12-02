// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// MainWindow_Presets.cpp — table of machine presets and the
// applyMachineConfig / applyPendingLayout / getPreset* methods of
// MainWindow_ImGui that consume it. Kept in its own TU so the preset table
// is one self-contained chunk; this is the natural future migration point
// to load presets from an external JSON/YAML file.

#include "MainWindow_ImGui.h"
#include "UiProbe.h"
#include "UserLayouts.h"
#include "Utf8Path.h"
#include "MainWindow_Internal.h"
#include "POM1Build.h"
#include "MacNativeFullscreen.h"
#include "WindowGeometry.h"  // macOS fullscreen space is invisible to GLFW
#include "LayoutDecisions.h"  // the persist/restore/reset arbitration, pure
#include "PresetDecisions.h"  // what applying a preset MEANS, pure
#include "Logger.h"
#include "ResourceLocator.h"  // pom1::executableDirectory() for exe-relative ini_defaults/
#if POM1_DEVTOOLS
#include "CodeBench.h"   // codeBench_->loadStarterForTargetIfClean() in DevBench presets
#include "Pom1BenchHost.h" // benchHost_->targetFor / selectTargetExplicit for the chooser's language launch
#endif
#include "NativeFileDialog.h" // `native_dialogs` preference lives in ini/ui.settings
#include "CardTopology.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "IconsFontAwesome6.h"
#include "PomRenderer.h"   // POM1 icon + Apple-50 logo textures on the chooser

#if !POM1_IS_WASM
#include <GLFW/glfw3.h>
#else
#include <emscripten.h>   // EM_ASM — FS.syncfs flush of the IDBFS-backed ini/
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pom1::mainwindow::detail {

// The kMachinePresets[] table itself now lives in MachinePresets.cpp / .h —
// a UI-free TU, so the CLI parser can read the preset list without linking
// ImGui + GLFW (see MachinePresets.h for the rationale). This TU keeps only
// what genuinely needs the live UI: applyMachineConfig, the layout
// persistence and the ImGui geometry helper below. The table's names stay
// reachable unqualified here because pom1::mainwindow::detail is nested
// inside pom1.

ImVec2 computePresetLayoutExtent(const MachineConfig& cfg, ImVec2 appleScreenFallbackSize)
{
    ImVec2 extent(0.0f, 0.0f);
    for (int i = 0; i < cfg.layoutCount; ++i) {
        const auto& p = cfg.layout[i];
        float w = p.size.x;
        float h = p.size.y;
        if ((w <= 0.0f || h <= 0.0f) && std::string_view(p.name) == "Apple 1 Screen") {
            if (w <= 0.0f) w = appleScreenFallbackSize.x;
            if (h <= 0.0f) h = appleScreenFallbackSize.y;
        }
        if (w <= 0.0f || h <= 0.0f) continue;
        extent.x = std::max(extent.x, p.pos.x + w);
        extent.y = std::max(extent.y, p.pos.y + h);
    }
    return extent;
}

} // namespace pom1::mainwindow::detail

// ---------------------------------------------------------------------------
// MainWindow_ImGui method implementations
// ---------------------------------------------------------------------------

namespace {
using namespace pom1::mainwindow::detail;

// First of `candidates` that resolves through POM1's single search order
// (`ResourceLocator.h`). The candidates are alternative NAMES (BASIC.aci vs
// BASIC.ogg), not alternative places to look — the places are the locator's
// business, and spelling them here is what used to make a preset find its
// cassette from the repo root and not from `build/`.
std::string findFirstExistingPath(const std::vector<const char*>& candidates)
{
    const pom1::ResourceLocator res = pom1::ResourceLocator::defaultLocator();
    for (const char* rel : candidates) {
        if (!rel) continue;
        if (const std::filesystem::path p = res.find(rel); !p.empty())
            return pom1::utf8(p);
    }
    return {};
}
}

void MainWindow_ImGui::applyPendingLayout(const char* windowName)
{
    // Use FirstUseEver so preset-driven positions only apply when the
    // window has no saved state in the active preset's ini yet (see
    // savePresetLayout / loadPresetLayout for the ini/imgui_preset_NN.ini
    // + ini/preset_NN.size sidecar pair). After the first boot the user's
    // drags/resizes are persisted there and take precedence on subsequent
    // loads of the same preset (delete that file to restore the default).
    // Within a session, the condition also means that re-applying the same
    // preset leaves the user's customisations intact.
    // During a layout reset (resetActivePresetLayout) force the factory
    // position/size onto live windows with ImGuiCond_Always and KEEP the entry
    // so it re-applies every frame until layoutResetForceFrames drains; normal
    // switches use FirstUseEver and consume the entry once.
    for (auto it = pendingLayout.begin(); it != pendingLayout.end(); ++it) {
        if (it->name != windowName) continue;
        const pom1::layout::PlacementApply a =
            pom1::layout::placementApply(true, layoutResetForceFrames > 0);
        const ImGuiCond cond = a.always ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
        ImGui::SetNextWindowPos(it->pos, cond);
        if (it->size.x > 0.0f)
            ImGui::SetNextWindowSize(it->size, cond);
        if (a.consume)
            pendingLayout.erase(it);
        return;
    }
}

// Default OS-window size for a preset: the layout bounding box (with a fallback
// extent for the font-metric-dependent Apple 1 screen), floored at the POM1
// Fantasy frame so switching presets never shrinks the window. Shared by
// applyMachineConfig (first-use sizing) and resetActivePresetLayout.
void MainWindow_ImGui::defaultOsWindowSize(int presetIndex, int& outW, int& outH) const
{
    outW = windowedWidth;
    outH = windowedHeight;
    if (presetIndex < 0 || presetIndex >= kMachinePresetCount) return;
    const MachineConfig* cfgPtr = machinePresetAt(presetIndex);
    if (!cfgPtr) return;
    const MachineConfig& cfg = *cfgPtr;

    ImGui::PushFont(ImGui::GetIO().Fonts->Fonts[0]);
    const ImVec2 charSize = ImGui::CalcTextSize("M");
    ImGui::PopFont();
    const ImVec2 cell = Screen_ImGui::computeApple1CellDimensions(charSize);
    const float sw = cell.x * Screen_ImGui::kApple1Columns * screen->scale
                     + uiPx(kApple1ImGuiWinPadW);
    const float sh = cell.y * Screen_ImGui::kApple1Rows * screen->scale
                     + uiPx(kApple1ImGuiWinPadH);
    const ImVec2 extent = computePresetLayoutExtent(cfg, ImVec2(sw, sh));
    // Floor at the last preset (POM1 Fantasy) extent — the canonical frame.
    const ImVec2 fantasyExtent = computePresetLayoutExtent(
        kMachinePresets[pom1::presetIndex(kDefaultPresetId)], ImVec2(sw, sh));

    pom1::layout::OsWindowSizeInputs in;
    in.screenW        = sw;
    in.screenH        = sh;
    in.verticalChrome = apple1LayoutVerticalChrome();
    in.extraW         = kApple1GlfwExtraW;
    in.extentW        = extent.x;
    in.extentH        = extent.y;
    in.floorExtentW   = fantasyExtent.x;
    in.floorExtentH   = fantasyExtent.y;
    in.rightPad       = 10.0f;
    in.bottomPad      = uiPx(kStatusBarBandHeight + kApple1WindowDecorationSlop);
    const pom1::layout::OsWindowSize sz = pom1::layout::computeOsWindowSize(in);
    outW = sz.w;
    outH = sz.h;
}

#if POM1_IS_WASM
// WASM canvas size for a preset — the browser analog of defaultOsWindowSize,
// but deliberately WITHOUT the POM1 Fantasy floor: on the web the canvas IS
// the whole app surface, so a bare Apple-1 profile should give a small canvas
// and a fully-loaded profile a large one (that is what "adapt to each profile"
// means here). Uses the preset's *declared* layout table so the size is right
// the instant the profile changes rather than waiting on the live ImGui
// bounding box.
void MainWindow_ImGui::computeWasmCanvasSize(int presetIndex, int& outW, int& outH) const
{
    outW = wasmCanvasPixelW;
    outH = wasmCanvasPixelH;
    if (presetIndex < 0 || presetIndex >= kMachinePresetCount) return;
    const MachineConfig* cfgPtr = machinePresetAt(presetIndex);
    if (!cfgPtr) return;
    const MachineConfig& cfg = *cfgPtr;

    ImGui::PushFont(ImGui::GetIO().Fonts->Fonts[0]);
    const ImVec2 charSize = ImGui::CalcTextSize("M");
    ImGui::PopFont();
    const ImVec2 cell = Screen_ImGui::computeApple1CellDimensions(charSize);
    const float sw = cell.x * Screen_ImGui::kApple1Columns * screen->scale
                     + uiPx(kApple1ImGuiWinPadW);
    const float sh = cell.y * Screen_ImGui::kApple1Rows * screen->scale
                     + uiPx(kApple1ImGuiWinPadH);
    const ImVec2 extent = computePresetLayoutExtent(cfg, ImVec2(sw, sh));

    // Same arithmetic as defaultOsWindowSize, with NO Fantasy floor (see the
    // note above, and OsWindowSizeInputs::floorExtentW) and the clamps the
    // per-frame path used: floor for usability, cap for safety.
    pom1::layout::OsWindowSizeInputs in;
    in.screenW        = sw;
    in.screenH        = sh;
    in.verticalChrome = apple1LayoutVerticalChrome();
    in.extraW         = kApple1GlfwExtraW;
    in.extentW        = extent.x;
    in.extentH        = extent.y;
    in.rightPad       = 8.0f;
    in.bottomPad      = 8.0f;
    in.minW = 320; in.minH = 240;
    in.maxW = 4096; in.maxH = 4096;
    const pom1::layout::OsWindowSize sz = pom1::layout::computeOsWindowSize(in);
    outW = sz.w;
    outH = sz.h;
}
#endif

// Carry out a decided silicon-fidelity bundle. Twelve assignments used to sit
// inline in applyMachineConfig and twelve more in the Silicon Strict master
// button, each with a comment asking the reader to keep the two lists in sync —
// which is what a rule stated twice always costs. The rule itself is now
// pom1::presets::siliconFidelity(); this is the single place that applies it.
//
// `pushToEmulation` is false on the preset path: the same values already travel
// in the CardConfigurationRequest and the controller applies them inside the
// topology transaction, so pushing them here would be a second, unsynchronised
// write to a machine that is mid-swap.
void MainWindow_ImGui::applySiliconFidelity(const pom1::presets::SiliconFidelity& f,
                                            bool pushToEmulation)
{
    siliconStrictModeEnabled      = f.siliconStrict;
    oorStrictModeEnabled          = f.outOfRangeStrict;
    dramRefreshEnabled            = f.dramRefresh;
    vramNoiseOnResetEnabled       = f.vramNoiseOnReset;
    systemRamNoiseOnResetEnabled  = f.systemRamNoiseOnReset;
    cpuDecimalBugEnabled          = f.cpuDecimalBugNMOS;
    gen2RandomPowerOnEnabled      = f.gen2RandomPowerOn;
    gen2RandomLatchEnabled        = f.gen2RandomLatch;
    gen2RandomFloatingBusEnabled  = f.gen2RandomFloatingBus;
    gen2RandomScannerPhaseEnabled = f.gen2RandomScannerPhase;
    gen2RandomDramNoiseEnabled    = f.gen2RandomDramNoise;
    if (!pushToEmulation) return;
    emulation->setSiliconStrictMode(f.siliconStrict);
    emulation->setOutOfRangeStrictMode(f.outOfRangeStrict);
    emulation->setDramRefreshEnabled(f.dramRefresh);
    emulation->setVramNoiseOnReset(f.vramNoiseOnReset);
    emulation->setSystemRamNoiseOnReset(f.systemRamNoiseOnReset);
    emulation->setCpuDecimalBugNMOS(f.cpuDecimalBugNMOS);
    emulation->setGen2RandomPowerOn(f.gen2RandomPowerOn);
}

void MainWindow_ImGui::loadIncomingLayout(int presetIndex)   // never inside a frame
{
    // Clear ImGui's accumulated window settings before loading the
    // incoming preset's ini. Without this, each per-preset ini grows on
    // every save to include every window ever seen across any preset
    // (TMS9918 entries end up in the Bare Apple-1 ini, etc.) because
    // LoadIniSettingsFromDisk merges into an already-populated settings
    // store.
    //
    // Use ImGui::ClearIniSettings() rather than SettingsWindows.clear()
    // directly: the public API also resets each ImGuiWindow's
    // SettingsOffset back to -1. Clearing just the chunk stream leaves
    // live windows pointing at freed memory (ImVector::clear frees the
    // buffer), and FindWindowSettingsByWindow follows the stale offset
    // via ptr_from_offset on the next save/read — segfault on the second
    // preset switch.
    ImGui::ClearIniSettings();

    // Try loading the INCOMING preset's saved layout. When found, ImGui
    // merges the file's window states into the live context — windows that
    // were positioned by hand in a previous session snap back. When no file
    // exists (first time this preset is used), the pendingLayout defaults
    // above provide the initial arrangement and the GLFW OS window is
    // sized to contain it via computePresetLayoutExtent.
    const bool layoutLoaded = loadPresetLayout(presetIndex);
#if !POM1_IS_WASM
    if (!layoutLoaded && window) {
        if (osWindowIsFullscreen()) {
            // Fullscreen session: the OS frame is the screen and stays that way
            // (same rule as loadPresetLayout). Only the Apple 1 Screen window
            // needs re-expanding — the pendingLayout defaults just installed are
            // windowed-frame coordinates.
            armFullscreenScreenExpand();
        } else {
            // No saved size — derive a default OS-window bounding box from the
            // preset's layout table (factored so resetActivePresetLayout reuses it).
            int glfwW = 0, glfwH = 0;
            defaultOsWindowSize(presetIndex, glfwW, glfwH);
            glfwSetWindowSize(window, glfwW, glfwH);
        }
    }
#else
    // WASM: resize the HTML canvas to the incoming profile — ONCE, here, on the
    // profile change (not every frame). We store the target in wasmCanvasPixelW/H;
    // the main loop (main_imgui.cpp) issues emscripten_set_canvas_element_size
    // only when the element size actually differs, so no profile change means no
    // resize. In browser fullscreen the main loop uses the CSS viewport instead
    // and reads this value again only when fullscreen is exited.
    (void)layoutLoaded;
    computeWasmCanvasSize(presetIndex, wasmCanvasPixelW, wasmCanvasPixelH);
#endif
}

void MainWindow_ImGui::applyMachineConfig(int presetIndex)
{
    if (presetIndex < 0 || presetIndex >= kMachinePresetCount) return;
    const MachineConfig* cfgPtr = machinePresetAt(presetIndex);
    if (!cfgPtr) return;
    const MachineConfig& cfg = *cfgPtr;
    const PresetId presetId = presetIdFromIndex(presetIndex);
    const CardSet presetCards = cfg.enabledCards();

    // Save the OUTGOING preset's layout (ImGui window positions + GLFW
    // window size) before we swap anything. Skipped on boot (activePreset
    // is -1) and on self-reapply (same index — nothing to migrate).
    if (activePresetIndex >= 0 && activePresetIndex != presetIndex) {
        savePresetLayout(activePresetIndex);
        // Évite d'écrire la géométrie du preset sortant dans le .ini entrant.
        memoryBarLastGeomValid = false;
        memoryBarHLastGeomValid = false;
    }

    // Reset transient UI state (dialogs, tutorial windows, help viewers,
    // Memory Viewer / Debugger / Memory Map Grid, card windows) so windows
    // that were open under the outgoing preset don't stay open under
    // the incoming one — the incoming preset's layout table is the sole
    // source of truth for what's visible. Each `showXxx` is then
    // re-enabled by the layout-driven auto-show loop further below, if
    // the new preset declares that panel.
    for (const WindowDescriptor& w : windowRegistry()) {
        if (w.resetOnPresetSwitch)
            this->*(w.show) = false;
    }
    // Two pieces of transient state that hang off panels the loop just closed.
    codeTankPendingWozRunAt   = 0.0;
    bringTms9918WindowToFront = false;

    screen->setShowBanner(pom1::presets::showsBanner(presetId));

    // Silicon-fidelity power-on state (RAM size + VRAM/RAM cold-boot noise) is
    // consumed by the hardReset() below — resetMemory() seeds main RAM and
    // TMS9918::reset() seeds VRAM. ARM these BEFORE the reset, or the boot frame
    // shows the lenient bistable VRAM and the silicon-faithful noise only lands
    // on a later manual reset (user-visible bug: TMS sprites that depend on the
    // uninitialised-SAT noise rendered too cleanly on silicon presets at boot).
    const bool fantasyPreset = isFantasyPreset(presetId);
    // The whole silicon-fidelity bundle is ONE decision, and it is stated once —
    // pom1::presets::siliconFidelityForPreset. The Silicon Strict master button
    // (MainWindow_SiliconStrict.cpp) composes the same struct, so the two paths
    // can no longer drift; pinned by preset_decisions_smoke.
    const pom1::presets::SiliconFidelity fidelity =
        pom1::presets::siliconFidelityForPreset(presetId);
    presetRamKB = cfg.ramKB;

    // Whether this apply performs the destructive reset — the first-invocation
    // skip and the silicon-preset exception to it are documented on the rule
    // itself (pom1::presets::coldResetOnApply).
    const bool coldResetPreset =
        pom1::presets::coldResetOnApply(presetAppliedOnce, presetId);
    presetAppliedOnce = true;
    loadedPrograms.clear();
    loadedRoms.clear();

    // RAM size + the fidelity bundle were decided above, before the boot reset,
    // so the power-on noise lands on the very first frame.
    applySiliconFidelity(fidelity);

    // The transaction opens HERE, with the topology, because that is what the
    // rest of this function reads back through currentCards(): a preset
    // REPLACES the machine rather than amending it, and the staged set is what
    // the menus and toolbar chips show until the commit lands. The sixteen
    // mirror booleans that used to sit here said the same thing a second time.
    auto& req = stageCardConfiguration();
    req.cards = presetCards;
    req.mode = fantasyPreset
        ? pom1::TopologyMode::Fantasy : pom1::TopologyMode::Strict;

    // The card panels above were closed by the registry loop; what is left here
    // is board state the preset carries.
    jukeBoxJumper   = cfg.jukeBox.jumper;
    jukeBoxChipMode = cfg.jukeBox.chipMode;
    codeTankJumper  = cfg.codeTank.jumper;

    // Layout-driven auto-show: every panel named in the preset's layout table
    // opens on load, resolved against windowRegistry() by TITLE. Keeping the
    // decision in the layout table means every preset independently declares
    // which panels to open, and POM1 Fantasy — whose layout lists "Apple 1
    // Screen" + "Welcome" + "Apple-1 Cassette Deck" — still boots with the same
    // three windows as before. Going through the registry rather than a
    // hand-written `if (n == title) showX = true;` chain removes the FOURTH
    // recitation of the window set (persistence, the menus, kDockLayout[] and
    // this one) — and with it the class of bug where a layout table names a
    // window whose branch nobody remembered to add.
    for (int i = 0; i < cfg.layoutCount; ++i) {
        std::string_view n = cfg.layout[i].name;
        // "Apple 1 Screen" is always visible and owns no show flag.
        if (n == "Apple 1 Screen") continue;
        // Legacy alias accepted by hand-written layout tables.
        if (n == "P-LAB CodeTank") n = "P-LAB CodeTank Library";
        for (const WindowDescriptor& w : windowRegistry()) {
            if (n != std::string_view(w.title)) continue;
#if POM1_IS_WASM
            // Desktop-only panels, and the Terminal Card whose card this build
            // removes from every preset below, must not be auto-opened here.
            if (w.desktopOnly || w.gate == CardId::TerminalCard) break;
#endif
            this->*(w.show) = true;
            break;
        }
    }

    // Compose plug intents. Cassette audio source is always
    // re-plugged — CassetteDevice exists independently of the ACI and
    // produces the audible tape output through the mixer.
    // One reference for the whole composition: the first stage seeds the
    // transaction, and a preset REPLACES the topology rather than amending it.
    req.jukeBoxJumper = cfg.jukeBox.jumper;
    req.jukeBoxChipMode = cfg.jukeBox.chipMode;
    req.codeTankJumper = cfg.codeTank.jumper;
    req.codeTankRomPath =
        (cfg.codeTank.romPath ? cfg.codeTank.romPath : std::string());
    req.systemRomProfile = pom1::presets::romProfileFor(cfg, fantasyPreset);
    req.loadKrusader = cfg.krusader;
    req.loadCffa1Firmware = cfg.hasCard(CardId::Cffa1);
    req.coldReset = coldResetPreset;
    req.animateBoot = pom1::presets::animatesBoot(presetId);
    req.activateCassetteAudio = true;
    req.presetRamKB = cfg.ramKB;
    req.siliconStrict         = fidelity.siliconStrict;
    req.outOfRangeStrict      = fidelity.outOfRangeStrict;
    req.vramNoiseOnReset      = fidelity.vramNoiseOnReset;
    req.systemRamNoiseOnReset = fidelity.systemRamNoiseOnReset;
    req.cpuDecimalBugNMOS     = fidelity.cpuDecimalBugNMOS;
    req.dramRefresh           = fidelity.dramRefresh;
    req.gen2RandomPowerOn     = fidelity.gen2RandomPowerOn;
#if !POM1_IS_WASM
    // Native builds retain the preset's Terminal Card intent.
#else
    req.cards.remove(CardId::TerminalCard);
#endif
    stagedCassetteAudioActive  = true;
    stagedPresetTapePath.clear();
    stagedPresetTapeForceProgramMode = false;
    stagedPresetTapeAutoPlay = false;
    // Which tape a preset preloads, and whether it is DATA or deck music, is
    // pure (pom1::presets::tapeFor); resolving the candidates on disk is not.
    const pom1::presets::PresetTape tape = pom1::presets::tapeFor(cfg, presetId);
    if (!tape.candidates.empty()) {
        stagedPresetTapePath = findFirstExistingPath(tape.candidates);
        stagedPresetTapeForceProgramMode = tape.forceProgramMode;
        stagedPresetTapeAutoPlay         = tape.autoPlay;
        if (stagedPresetTapePath.empty() && tape.missingWarning)
            pom1::log().warn("POM1", tape.missingWarning);
    }
    // The controller loads these ROMs inside the topology transaction below;
    // this list is presentation metadata only.
    for (const pom1::presets::RomSpan& r : pom1::presets::romInventoryFor(cfg, fantasyPreset))
        loadedRoms.push_back({r.name, r.start, r.end});

    // Populate pending layout positions. These are `FirstUseEver` hints
    // applied in applyPendingLayout(); they only take effect for windows
    // that don't already have an entry in the loaded ini file below.
    pendingLayout.clear();
    for (int i = 0; i < cfg.layoutCount; i++) {
        const auto& p = cfg.layout[i];
        pendingLayout.push_back({p.name, toImVec2(p.pos), toImVec2(p.size)});
    }

    if (cfg.hasCard(CardId::JukeBox))
        evictMemoryMapRegionsForJukeBox();

    // The ImGui half (empty the settings store, load the incoming ini) must not
    // run inside a frame, whose first windows were laid out under the old
    // settings. The machine half above is done NOW — the DevBench loads a program
    // on its next line — and the layout half waits for beforeFrame().
    const ImGuiContext* frame = ImGui::GetCurrentContext();
    if (frame && frame->WithinFrameScope) deferredLayoutPreset_ = presetIndex;
    else loadIncomingLayout(presetIndex);

    activePresetIndex = presetIndex;

    // Indices 0-2 are the DevBench profiles (CC65 / TMS9918 / GEN2 HGR). When
    // the user picks one from the Presets menu, open the POM1 Bench and load
    // the matching ASM starter sketch. DevBench preset N maps identically to
    // ASM target N in kP1Targets[] (Pom1BenchTargets.cpp). If the editor is
    // dirty, keep the user's code and just log a notice — they can pick New
    // from the toolbar to force-reset. Skipped when applyMachineConfig is
    // being driven BY the Bench's own target picker (otherwise picking a C
    // target — which also maps to preset 0/1/2 — would wipe the C sketch back
    // to asm); see Pom1BenchHost::onTargetSelected.
#if POM1_DEVTOOLS
    if (pom1::presets::isDevBenchPreset(presetId) && !suppressDevBenchAutoload) {
        ensureBench();
        showBench = true;
        if (!codeBench_->loadStarterForTargetIfClean(presetIndex)) {
            pom1::log().info("DevBench",
                             std::string("Preset switched to '") + cfg.name +
                             "' but the Bench sketch was modified - kept "
                             "user's code (use New in the Bench to reset).");
        }
    }
#endif

    if (!composingBootConfiguration)
        applyPendingCardConfiguration();
    setStatusMessage(std::string("Preset: ") + cfg.name, 3.0f);
}

// Boot profile chooser — a full-viewport preset selector shown before any other
// UI at startup (see the boot gate in render()). Picking a profile applies it
// via applyBootConfig() and dismisses the chooser. Preset indices come from the
// named PresetId values; the default is explicit rather than inferred from
// table position.
void MainWindow_ImGui::renderProfileChooser()
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(vp->Size, ImGuiCond_Always);
    // Dark, focused backdrop so the selector reads as a boot screen.
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(10, 12, 18, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
    ImGui::Begin("##ProfileChooser", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBringToFrontOnFocus |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                 // Écran de boot plein cadre : jamais ancrable (le DockSpace
                 // n'est de toute façon pas soumis tant qu'il est affiché).
                 ImGuiWindowFlags_NoDocking);

    const float winW = ImGui::GetWindowWidth();
    // Three side-by-side columns (Machines / Create / Development). Clamp to the
    // viewport so a small OS window at boot never pushes the columns off-screen.
    const float colW = std::min(1080.0f, winW - 40.0f);
    const float indent = (winW - colW) * 0.5f;

    // Anchor the column near the top of the viewport (small margin), rather
    // than vertically centered.
    ImGui::Dummy(ImVec2(0.0f, 24.0f));

    auto centeredScaledText = [&](const char* txt, float scale, ImU32 col) {
        ImGui::SetWindowFontScale(scale);
        const float tw = ImGui::CalcTextSize(txt).x;
        ImGui::SetCursorPosX((winW - tw) * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::TextUnformatted(txt);
        ImGui::PopStyleColor();
        ImGui::SetWindowFontScale(1.0f);
    };
    // A chooser button carries an action: apply a machine preset, or launch a
    // graphical language (a DevBench BASIC/LOGO target). -1 fields = "not this".
    int chosenPreset      = -1;
#if POM1_DEVTOOLS
    int chosenLang        = -1;   // DevBench language axis (2=BASIC, 3=LOGO)
    int chosenMachine     = -1;   // DevBench machine axis (see kP1Machines[])
    int chosenPaint       = -1;   // 0 = HGR Painter, 1 = TMS9918 Painter
    int chosenAudio       = -1;   // 0 = Beeper SFX, 1 = SID Tracker
#endif
    int chosenGame        = -1;   // kChooserGames[] index (CodeTank cartridges)
    // A profile row: accent-coloured button (width w) + a dim wrapped description.
    // onClick writes the chosen action; the caller runs it after ImGui::End().
    auto actionButton = [&](const char* label, const char* desc,
                            ImU32 base, ImU32 hov, ImU32 act, float w, float h,
                            const std::function<void()>& onClick) {
        ImGui::PushStyleColor(ImGuiCol_Button, base);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hov);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, act);
        if (ImGui::Button(label, ImVec2(w, h))) onClick();
        ImGui::PopStyleColor(3);
        if (desc && *desc) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(133, 143, 163, 255));
            ImGui::TextWrapped("%s", desc);
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }
    };
    auto presetButton = [&](const char* label, const char* desc, int preset,
                            ImU32 base, ImU32 hov, ImU32 act, float w, float h) {
        actionButton(label, desc, base, hov, act, w, h,
                     [&, preset]() { chosenPreset = preset; });
    };
#if POM1_DEVTOOLS
    auto langButton = [&](const char* label, const char* desc, int lang, int machine,
                          ImU32 base, ImU32 hov, ImU32 act, float w, float h) {
        actionButton(label, desc, base, hov, act, w, h,
                     [&, lang, machine]() { chosenLang = lang; chosenMachine = machine; });
    };
#endif
    auto columnHeader = [&](const char* txt) {
        ImGui::TextColored(ImVec4(0.55f, 0.60f, 0.70f, 1.0f), "%s", txt);
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
    };

    // Title — a red apple glyph next to the "POM1" wordmark, the whole row
    // centred. Drawn as two coloured segments at the same big font scale (a
    // single Text can't mix colours), positioned on one baseline.
    const float titleScale = 1.8f;
    ImGui::SetWindowFontScale(titleScale);
    const ImVec2 appleSz = ImGui::CalcTextSize(ICON_FA_APPLE_WHOLE);
    const float  titleGap = ImGui::CalcTextSize(" ").x;
    const ImVec2 wordSz = ImGui::CalcTextSize("POM1");
    ImGui::SetWindowFontScale(1.0f);
    const float rowW = appleSz.x + titleGap + wordSz.x;
    const float rowY = ImGui::GetCursorPosY();
    const float rowX = (winW - rowW) * 0.5f;
    ImGui::SetCursorPos(ImVec2(rowX, rowY));
    ImGui::SetWindowFontScale(titleScale);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(214, 44, 44, 255));   // red apple
    ImGui::TextUnformatted(ICON_FA_APPLE_WHOLE);
    ImGui::PopStyleColor();
    ImGui::SetCursorPos(ImVec2(rowX + appleSz.x + titleGap, rowY));
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(236, 240, 248, 255));
    ImGui::TextUnformatted("POM1");
    ImGui::PopStyleColor();
    ImGui::SetWindowFontScale(1.0f);

    ImGui::Dummy(ImVec2(0.0f, 1.0f));
    centeredScaledText("Choose an Apple-1 profile", 1.0f, IM_COL32(150, 158, 172, 255));
    ImGui::Dummy(ImVec2(0.0f, 10.0f));

    // Top: the flagship "everything plugged" fantasy machine — amber accent,
    // flanked by the POM1 app icon on each side. The
    // row (icon · button · icon) spans colW; the button shrinks to leave room
    // for the icons so the whole thing stays centred. Its caption is drawn
    // centred BELOW the button so it reads as a headline for the selector.
    ensureAppIconTexture();
    const bool haveIcon = appIconTexture && appIconWidth > 0 && appIconHeight > 0;
    const float fIcon = 52.0f;
    const float fGap = 16.0f;
    const float fBtnH = 62.0f;
    const float fBtnW = colW - (haveIcon ? 2.0f * (fIcon + fGap) : 0.0f);
    const float fRowX = (winW - colW) * 0.5f;
    const float fRowY = ImGui::GetCursorPosY();
    auto drawFantasyIcon = [&](float x) {
        ImGui::SetCursorPos(ImVec2(x, fRowY + (fBtnH - fIcon) * 0.5f));
        ImGui::Image(pom1::renderer()->asImTextureID(appIconTexture), ImVec2(fIcon, fIcon));
    };
    if (haveIcon) drawFantasyIcon(fRowX);
    ImGui::SetCursorPos(ImVec2(fRowX + (haveIcon ? fIcon + fGap : 0.0f), fRowY));
    presetButton(ICON_FA_STAR "  POM1 FANTASY Apple-1  " ICON_FA_STAR,
                 /*desc*/ nullptr,
                 pom1::presetIndex(kDefaultPresetId),
                 IM_COL32(150, 108, 30, 255), IM_COL32(190, 142, 46, 255),
                 IM_COL32(120, 86, 22, 255), fBtnW, fBtnH);
    if (haveIcon) drawFantasyIcon(fRowX + fIcon + fGap + fBtnW + fGap);
    ImGui::SetCursorPosY(fRowY + fBtnH);
    ImGui::Dummy(ImVec2(0.0f, 6.0f));
    centeredScaledText("Everything plugged in at once — sound, Wi-Fi, microSD and terminal. "
                       "The all-in-one machine to explore POM1.",
                       1.0f, IM_COL32(133, 143, 163, 255));
    ImGui::Dummy(ImVec2(0.0f, 14.0f));

    // Four columns, each answering "what do you want to do?":
    //   Play     (red)   — insert a CodeTank release cartridge and play (auto
    //                       plugs TMS9918 + CodeTank, jumper set, 4000R typed).
    //   Machines (teal)  — boot a faithful single-card Apple-1 and use it.
    //   Create   (violet)— write graphics programs in BASIC or LOGO (opens the
    //                       Bench with the interpreter live + a starter demo).
    //   Develop  (green) — hand-write 6502 assembly or C in the DevBench.
    // Machine-axis values in the Create column are the kP1Machine* constants
    // (Pom1BenchHost.h), pinned to kP1Machines[] by a static_assert.
    const ImU32 gB = IM_COL32(140, 45, 45, 255), gH = IM_COL32(180, 62, 62, 255),  gA = IM_COL32(110, 34, 34, 255);
    const ImU32 mB = IM_COL32(28, 68, 92, 255),  mH = IM_COL32(42, 96, 126, 255), mA = IM_COL32(20, 52, 74, 255);
#if POM1_DEVTOOLS
    const ImU32 vB = IM_COL32(74, 46, 96, 255),  vH = IM_COL32(102, 64, 132, 255), vA = IM_COL32(56, 34, 74, 255);
    const ImU32 dB = IM_COL32(34, 74, 46, 255),  dH = IM_COL32(48, 100, 64, 255),  dA = IM_COL32(26, 56, 36, 255);
    // Create and Develop are the development environment; without it the
    // chooser is Play + Machines, and the two remaining columns stretch.
    const int chooserColumns = 4;
#else
    const int chooserColumns = 2;
#endif
    if (indent > 0.0f) ImGui::SetCursorPosX(indent);
    if (ImGui::BeginTable("##profilecols", chooserColumns, ImGuiTableFlags_SizingStretchSame, ImVec2(colW, 0.0f))) {
        ImGui::TableNextRow();

        // Column 1 — the CodeTank release cartridges (red accent). One click =
        // cartridge in the slot, jumper set, machine reset, 4000R auto-typed.
        ImGui::TableNextColumn();
        columnHeader(ICON_FA_GAMEPAD "  Play");
        const float gw = ImGui::GetContentRegionAvail().x;
        auto gameButton = [&](const char* label, const char* desc, int game) {
            actionButton(label, desc, gB, gH, gA, gw, 46.0f,
                         [&, game]() { chosenGame = game; });
            ImGui::Dummy(ImVec2(0.0f, 8.0f));
        };
        gameButton("ARCADE — 3 games",
                   "Galaga, Sokoban and Snake from the ARCADE cartridge menu.", 0);
        gameButton("TETRIS",
                   "Nino Porcino's Tetris (CLASSICS cartridge).", 1);
        gameButton("CHESS",
                   "Graphical chess vs AI or 2-player (CLASSICS cartridge).", 2);
        gameButton("DEMOS — 6 demos",
                   "Life, Mandel, Plasma, Vague, Nyan and the sprite Animals.", 3);

        // Column 2 — faithful single-card machines (teal accent).
        ImGui::TableNextColumn();
        columnHeader(ICON_FA_MICROCHIP "  Machines");
        const float mw = ImGui::GetContentRegionAvail().x;
        presetButton("Apple-1 — Integer BASIC",
                     "The original 1976 board with cassette. Type Integer BASIC or load "
                     "programs from tape.",
                     kPresetIntegerCassette, mB, mH, mA, mw, 46.0f);
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        presetButton("GEN2 HGR — Color",
                     "Uncle Bernie's 280x192 color graphics card, 48 KB RAM. Run the HGR "
                     "demos and games.",
                     kPresetGen2Color, mB, mH, mA, mw, 46.0f);
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        presetButton("TMS9918 — CodeTank",
                     "P-LAB video chip with the CodeTank game cartridge — sprites, tiles "
                     "and three built-in games.",
                     kPresetTMS9918Card, mB, mH, mA, mw, 46.0f);

#if POM1_DEVTOOLS
        // Column 3 — graphical languages (violet accent). Each boots the
        // interpreter live on its card and opens the Bench with a matching
        // demo. Compact form: one dim label per language + two half-width
        // card buttons (HGR / TMS9918); the long blurbs moved to tooltips.
        ImGui::TableNextColumn();
        columnHeader(ICON_FA_PALETTE "  Create");
        const float vw = ImGui::GetContentRegionAvail().x;
        auto langPair = [&](const char* name, const char* what, int lang,
                            int machineHgr, int machineTms,
                            const char* tipHgr, const char* tipTms) {
            ImGui::TextColored(ImVec4(0.72f, 0.66f, 0.82f, 1.0f), "%s", name);
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::TextColored(ImVec4(0.52f, 0.56f, 0.64f, 1.0f), "%s", what);
            const float half = (vw - 8.0f) * 0.5f;
            ImGui::PushID(name);
            langButton("HGR", nullptr, lang, machineHgr, vB, vH, vA, half, 38.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tipHgr);
            ImGui::SameLine(0.0f, 8.0f);
            langButton("TMS9918", nullptr, lang, machineTms, vB, vH, vA, half, 38.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tipTms);
            ImGui::PopID();
        };
        langPair("Applesoft", "graphics BASIC", /*BASIC*/ 2,
                 kP1MachineApplesoftGen2, kP1MachineApplesoftTms,
                 "Color-graphics BASIC (HGR, HPLOT, HCOLOR) on Uncle Bernie's GEN2 card.\n"
                 "Opens the editor with a demo ready to run.",
                 "The same graphics BASIC driving the P-LAB TMS9918 chip.\n"
                 "Opens the editor with a demo ready to run.");
        ImGui::Dummy(ImVec2(0.0f, 12.0f));
        langPair("LOGO", "turtle graphics", /*LOGO*/ 3,
                 kP1MachineLogoGen2, kP1MachineLogoTms,
                 "Turtle graphics (LOGO V2.6) on the GEN2 HGR card.\n"
                 "Draw with TO, REPEAT, FD and TR.",
                 "Turtle graphics (LOGO V2.6) on the P-LAB TMS9918 card.\n"
                 "Draw with TO, REPEAT, FD and TR.");

        // Column 4 — DevBench profiles (green accent).
        ImGui::TableNextColumn();
        columnHeader(ICON_FA_WRENCH "  Develop");
        const float dw = ImGui::GetContentRegionAvail().x;
        presetButton("Assembly / C — Text",
                     "DevBench for hand-written 6502 assembly or C on the plain text "
                     "Apple-1 (cc65 toolchain).",
                     kPresetCC65Bench, dB, dH, dA, dw, 46.0f);
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        presetButton("Assembly / C — HGR",
                     "DevBench targeting Uncle Bernie's GEN2 HGR color card (cc65 "
                     "assembly or C).",
                     kPresetGen2Bench, dB, dH, dA, dw, 46.0f);
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        presetButton("Assembly / C — TMS9918",
                     "DevBench targeting the P-LAB TMS9918 card via the CodeTank "
                     "cartridge (cc65 assembly or C).",
                     kPresetTMS9918Bench, dB, dH, dA, dw, 46.0f);
#endif  // POM1_DEVTOOLS

        ImGui::EndTable();
    }

#if POM1_DEVTOOLS
    // Media tools: direct access to the Paint editors (HGR / TMS9918) and the
    // audio editors (Beeper SFX / SID Tracker) on ONE centred row. Each plugs its
    // matching card and opens the editor — mirroring the Tools-menu actions. Paint
    // buttons keep the amber accent, audio buttons the magenta one.
    ImGui::Dummy(ImVec2(0.0f, 18.0f));
    centeredScaledText(ICON_FA_PAINTBRUSH "  Studio — Paint & Audio editors", 1.0f, IM_COL32(140, 153, 179, 255));
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    {
        // Clamp to the viewport like the columns above — the chooser window has
        // NoScrollbar, so an unclamped 4-button row would clip past the right
        // edge (unreachable buttons) on OS windows narrower than ~1000 px.
        const float ebGap = 14.0f, ebH = 44.0f;
        const float ebW = std::min(240.0f, (std::min(1080.0f, winW - 40.0f) - 3.0f * ebGap) / 4.0f);
        const float ebRowW = 4.0f * ebW + 3.0f * ebGap;   // not `rowW`: shadows
        if (winW > ebRowW) ImGui::SetCursorPosX((winW - ebRowW) * 0.5f);
        const ImU32 pB = IM_COL32(150, 96, 34, 255), pH = IM_COL32(190, 128, 52, 255), pA = IM_COL32(120, 76, 26, 255);
        const ImU32 aB = IM_COL32(120, 60, 96, 255), aH = IM_COL32(152, 78, 124, 255), aA = IM_COL32(96, 48, 76, 255);
        ImGui::PushStyleColor(ImGuiCol_Button, pB);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pH);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, pA);
        if (ImGui::Button(ICON_FA_PAINTBRUSH "  HGR Painter", ImVec2(ebW, ebH))) chosenPaint = 0;
        ImGui::SameLine(0.0f, ebGap);
        if (ImGui::Button(ICON_FA_PAINTBRUSH "  TMS9918 Painter", ImVec2(ebW, ebH))) chosenPaint = 1;
        ImGui::PopStyleColor(3);
        ImGui::SameLine(0.0f, ebGap);
        ImGui::PushStyleColor(ImGuiCol_Button, aB);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, aH);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, aA);
        if (ImGui::Button(ICON_FA_VOLUME_HIGH "  Beeper SFX", ImVec2(ebW, ebH))) chosenAudio = 0;
        ImGui::SameLine(0.0f, ebGap);
        if (ImGui::Button(ICON_FA_MUSIC "  SID Tracker", ImVec2(ebW, ebH))) chosenAudio = 1;
        ImGui::PopStyleColor(3);
    }
#endif  // POM1_DEVTOOLS

    // (The chooser no longer carries an "always start with this profile" box:
    // POM1 boots straight into Fantasy by default, and the startup preference
    // now lives in Settings — "Boot straight into this profile" /
    // "Show profile chooser at startup".)

    // Footer anchored near the bottom of the viewport: a dim, centred nod to
    // Apple's 50th anniversary (1976-2026).
    const char* footer = "Celebrating 50 years of Apple  —  1976-2026";
    const float footY = ImGui::GetWindowHeight() - ImGui::GetTextLineHeight() - 20.0f;
    if (footY > ImGui::GetCursorPosY()) ImGui::SetCursorPosY(footY);
    centeredScaledText(footer, 1.0f, IM_COL32(120, 128, 144, 255));

    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // Enter with nothing else picked = boot the flagship default (POM1 FANTASY),
    // exactly like clicking the big amber button — a one-keystroke "just start".
    if (chosenPreset < 0 && chosenGame < 0 &&
#if POM1_DEVTOOLS
        chosenLang < 0 && chosenPaint < 0 && chosenAudio < 0 &&
#endif
        (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)))
        chosenPreset = pom1::presetIndex(kDefaultPresetId);

    // Run the picked action after ImGui::End() (every path dismisses the chooser).
    if (chosenPreset >= 0) {
        applyBootConfig(chosenPreset);
        showProfileChooser = false;
#if POM1_DEVTOOLS
    } else if (chosenLang >= 0) {
        launchLanguageFromChooser(chosenLang, chosenMachine);
        showProfileChooser = false;
    } else if (chosenPaint >= 0) {
        launchPaintEditorFromChooser(/*tms=*/chosenPaint == 1);
        showProfileChooser = false;
    } else if (chosenAudio >= 0) {
        launchAudioEditorFromChooser(/*sid=*/chosenAudio == 1);
        showProfileChooser = false;
#endif
    } else if (chosenGame >= 0) {
        launchGameFromChooser(chosenGame);
        showProfileChooser = false;
    }
}

// Boot a CodeTank release cartridge straight from the chooser's Play column:
// apply the TMS9918 (CodeTank) preset, swap the queued cartridge + jumper for
// the picked game (staged AFTER applyBootConfig so the cart also wins over a
// --codetank-rom/-jumper CLI override, like the audio branch does for its
// card), then auto-type 4000R once the cold boot settles — the same UX as the
// CodeTank Library window's Run.
void MainWindow_ImGui::launchGameFromChooser(int game)
{
    static const struct { const char* rom; CodeTank::Jumper jumper; } kChooserGames[] = {
        { "roms/codetank/Codetank_ARCADE.rom",   CodeTank::Jumper::Lower16 },  // Galaga/Sokoban/Snake menu
        { "roms/codetank/Codetank_CLASSICS.rom", CodeTank::Jumper::Lower16 },  // Tetris
        { "roms/codetank/Codetank_CLASSICS.rom", CodeTank::Jumper::Upper16 },  // Chess
        { "roms/codetank/Codetank_DEMOS.rom",    CodeTank::Jumper::Lower16 },  // demo menu
    };
    constexpr int kChooserGameCount =
        static_cast<int>(sizeof(kChooserGames) / sizeof(kChooserGames[0]));
    if (game < 0 || game >= kChooserGameCount) return;

    applyBootConfig(kPresetTMS9918Card);
    // applyBootConfig() already committed the preset's topology, so the cart
    // override opens a second transaction on top of the live machine and is
    // committed here. Amending without draining would leave it open until some
    // unrelated load flushed it.
    stageCardConfiguration().codeTankRomPath = kChooserGames[game].rom;
    stageCardConfiguration().codeTankJumper  = kChooserGames[game].jumper;
    codeTankJumper         = kChooserGames[game].jumper;
    applyPendingCardConfiguration();
    // ~3 s: covers the power-on scenario, mirroring the CodeTank Library's
    // kCodeTankColdBootSeconds.
    codeTankPendingWozRunAt = ImGui::GetTime() + 3.0;
}

#if POM1_DEVTOOLS
// Open a pixel-art editor straight from the chooser. Plug the matching graphics
// machine (its Paint editor needs a live card to draw into) and raise the editor
// window — mirroring the Tools-menu actions that plug the card on open.
void MainWindow_ImGui::launchPaintEditorFromChooser(bool tms)
{
    if (tms) {
        applyBootConfig(kPresetTMS9918Card);
        stageCardConfiguration().cards.add(CardId::Tms9918);
        applyPendingCardConfiguration();
        showTMS9918 = true;
        showTMSPaintEditor = true;
    } else {
        applyBootConfig(kPresetGen2Color);
        showGraphicsCard = true;
        emulation->setHgrFramebufferAttached(true);
        emulation->copySnapshot(uiSnapshot);
        showHGRPaintEditor = true;
    }
}

// Open an audio editor straight from the chooser. Boot a plain Apple-1 with the
// ACI (kPresetIntegerCassette) as the base machine, then raise the editor
// window. The card plug is staged AFTER applyBootConfig and committed here,
// like launchPaintEditorFromChooser — staging it before would let a CLI
// --enable sid-se/jukebox override queued by applyBootConfig evict the SID
// the user just asked for.
void MainWindow_ImGui::launchAudioEditorFromChooser(bool sid)
{
    applyBootConfig(kPresetIntegerCassette);
    if (sid) {
        stageCardConfiguration().cards.add(CardId::Sid);
        // A1-SID evicts its bus rivals (A1-AUDIO SE shares $C800-$CFFF, the
        // Juke-Box latch sits at $CA00) — clear their pendings too so the
        // finalize pass can't plug one and evict the SID right back.
        stageCardConfiguration().cards.remove(CardId::SidSpecialEdition);
        stageCardConfiguration().cards.remove(CardId::JukeBox);
        applyPendingCardConfiguration();
        showSidTracker = true;
    } else {
        // kPresetIntegerCassette carries the ACI (cfg.cards queues the deferred
        // plug), but a persistent CLI `--disable aci` override is re-applied
        // inside every applyBootConfig — re-assert the pendings after the call
        // (like the SID branch above) so the editor never falls back on its
        // render guard's same-frame emergency plug (silent-card-on-boot).
        stageCardConfiguration().cards.add(CardId::Aci);
        applyPendingCardConfiguration();
        showSfxEditor = true;
    }
}

// Boot straight into a graphical language environment from the chooser. These
// are DevBench "targets" (Applesoft-on-video or LOGO), not plain machine
// presets: selectTargetExplicit() switches to the target's machine preset
// (window layout + OS window size via applyMachineConfig) AND cold-starts the
// in-ROM interpreter to its prompt, then we drop the target's starter demo into
// the Bench editor so Run works immediately. Resolving the target through
// targetFor() (not a literal kP1Targets[] index) keeps this robust against a
// target-table reorder and against the WASM build's trimmed table.
void MainWindow_ImGui::launchLanguageFromChooser(int benchLang, int benchMachine)
{
    ensureBench();
    const int target = benchHost_->targetFor(benchLang, benchMachine);
    if (target < 0) {
        setStatusMessage("This graphical language target is unavailable", 3.0f);
        return;
    }
    showBench = true;
    codeBench_->prepareTargetWithStarter(target);
    // Re-assert the CLI card overrides over the target's preset and commit them
    // in the same breath, exactly as applyBootConfig() does. Leaving the
    // transaction open would defer the overrides to whatever committed next.
    applyBootCliOverrides();
    applyPendingCardConfiguration();
}
#endif  // POM1_DEVTOOLS

// GUI-free preset application for --headless. Mirrors the machine-config
// essence of applyMachineConfig() — RAM size, strict modes, card plugs, BASIC
// ROM, Krusader — but without ImGui (no ini/layout/window) and without the
// staged transaction: the request is built once, here, and committed once, so
// the GUI's stage/commit rail has no headless equivalent. Cascades
// (CodeTank→TMS9918, IEC→microSD) and mutex evictions are handled inside the
// EmulationController setters; the preset config is already mutex-consistent.
void MainWindow_ImGui::applyHeadlessConfig(EmulationController& emu, int presetIndex)
{
    if (!machinePresetAt(presetIndex)) return;
    // A built-in preset knows whether it multiplexes from its identity; an
    // external one (--preset-file, src/PresetFile.h) has no PresetId and says
    // so in the file. Both then take the SAME path below — a second way to
    // apply a machine is exactly the duplication PresetDecisions.h exists to
    // prevent.
    applyHeadlessConfig(emu, *machinePresetAt(presetIndex),
                        machinePresetMode(presetIndex) == pom1::TopologyMode::Fantasy);
}

void MainWindow_ImGui::applyHeadlessConfig(EmulationController& emu,
                                           const MachineConfig& cfg, bool fantasy)
{
    pom1::log().info("POM1", std::string("headless preset: ") + cfg.name +
                     " (" + std::to_string(cfg.ramKB) + "K)");

    // Headless = tests / golden-image regression / CI: force the deterministic
    // GEN2 cold state (documented latch + zeroed DRAM + cycleCounter=0 + fixed
    // xorshift seed) regardless of the preset's Fantasy bit. The GUI path
    // mirrors !fantasyPreset because users want hardware fidelity there;
    // headless callers want reproducibility (--dump-gen2-frame /
    // gfx_regress_gen2_testcard depend on it).
    pom1::CardConfigurationRequest request;
    request.cards = cfg.enabledCards();
    request.mode = fantasy ? pom1::TopologyMode::Fantasy : pom1::TopologyMode::Strict;
    request.jukeBoxJumper = cfg.jukeBox.jumper;
    request.jukeBoxChipMode = cfg.jukeBox.chipMode;
    request.codeTankJumper = cfg.codeTank.jumper;
    if (cfg.codeTank.romPath) request.codeTankRomPath = cfg.codeTank.romPath;
    // Same rule as the GUI path — one function, so a headless boot cannot load a
    // different BASIC than the profile the user sees.
    request.systemRomProfile = pom1::presets::romProfileFor(cfg, fantasy);
    request.loadKrusader = cfg.krusader;
    request.loadCffa1Firmware = cfg.hasCard(CardId::Cffa1);
    request.presetRamKB = cfg.ramKB;
    // Deliberately NOT pom1::presets::siliconFidelityForPreset(): headless is
    // tests and golden-image regression, so only the two knobs that change the
    // MEMORY MAP are armed, and the GEN2 power-on state stays deterministic (see
    // the note above). Arming the noise bundle here would make
    // gfx_regress_gen2_testcard non-reproducible.
    request.siliconStrict = !fantasy;
    request.outOfRangeStrict = !fantasy;
    request.gen2RandomPowerOn = false;
    const pom1::CardConfigurationResult topologyResult =
        emu.applyCardConfiguration(request);
    if (!topologyResult) {
        pom1::log().error("POM1", std::string("rejected preset topology: ") +
                         cfg.name + " (" + topologyResult.message + ")");
        return;
    }

    // System BASIC/Monitor, optional Krusader and CFFA1 firmware were loaded
    // inside applyCardConfiguration(), before the target cards became visible.
}

// Forwarders onto the UI-free accessors in MachinePresets.cpp. Kept as static
// members because the UI calls them through MainWindow_ImGui everywhere; new
// non-UI callers should use pom1::machinePresetCount/Name directly.
int MainWindow_ImGui::getPresetCount()
{
    return pom1::machinePresetCount();
}

const char* MainWindow_ImGui::getPresetName(int index)
{
    return pom1::machinePresetName(index);
}

// ---------------------------------------------------------------------------
// Per-preset layout persistence — each preset index has its own ini file in
// ini/imgui_preset_NN.ini (ImGui-managed window positions/sizes) plus a
// sidecar ini/preset_NN.size (text "W H" for the GLFW OS window). Swapping
// presets saves the outgoing profile's layout and loads the incoming one.
// The directory is created on demand the first time a save occurs.
// ---------------------------------------------------------------------------

namespace {

std::string iniPathForPreset(int idx)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "ini/imgui_preset_%02d.ini", idx);
    return std::string(buf);
}

std::string sizePathForPreset(int idx)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "ini/preset_%02d.size", idx);
    return std::string(buf);
}

std::string windowsPathForPreset(int idx)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "ini/preset_%02d.windows", idx);
    return std::string(buf);
}

/** Shipped under repo `ini_defaults/` (tracked in git) — the curated factory
 *  layout baseline for every preset on a fresh, config-less install. Resolved
 *  through POM1's single search order (`ResourceLocator.h`): cwd-relative
 *  first (dev: repo root or `build/`), then exe-relative so the packaged
 *  builds find it regardless of working directory — <exe>/ini_defaults/,
 *  macOS <exe>/../Resources/, AppImage <exe>/../share/POM1/. */
std::string findIniDefaultsFile(const char* basename)
{
    // This function used to spell out that whole order by hand — four cwd
    // prefixes, then executableDirectory() plus the macOS Resources/ and
    // AppImage share/POM1/ layouts. It IS ResourceLocator's order, so it is now
    // ResourceLocator's copy of it.
    return pom1::utf8(pom1::ResourceLocator::defaultLocator()
        .find(std::string("ini_defaults/") + basename));
}

bool copyIniDefaultsFileTo(const char* basename, const std::string& destPath)
{
    namespace fs = std::filesystem;
    const std::string src = findIniDefaultsFile(basename);
    if (src.empty()) return false;
    std::error_code ec;
    if (fs::path parent = pom1::fsPath(destPath).parent_path(); !parent.empty())
        fs::create_directories(parent, ec);
    fs::copy_file(pom1::fsPath(src), pom1::fsPath(destPath), fs::copy_options::none, ec);
    return !ec;
}

// The sidecar FORMAT and the off-screen rescue rule live in WindowGeometry
// (pure, no GLFW) so they can be tested headless — see
// tests/window_geometry_smoke_test.cpp. What stays here is the file plumbing
// and the GLFW monitor enumeration.
using pom1::wingeom::OsWindowGeom;

#if !POM1_IS_WASM
// Reading a sidecar back is a native-only concern: loadPresetLayout's whole
// OS-window block is compiled out in the browser, where the canvas size comes
// from computeWasmCanvasSize instead. WRITING one is not — pregenerateMissing-
// PresetLayouts seeds .size files on every platform — so saveSizeFile below
// stays unguarded.
bool loadSizeFile(int idx, OsWindowGeom& g)
{
    std::ifstream f(pom1::fsPath(sizePathForPreset(idx)));
    if (!f) return false;
    return pom1::wingeom::parseSizeSidecar(f, g);
}
#endif

bool saveSizeFile(int idx, const OsWindowGeom& g)
{
    std::ofstream f(pom1::fsPath(sizePathForPreset(idx)));
    if (!f) return false;
    return pom1::wingeom::writeSizeSidecar(f, g);
}

#if !POM1_IS_WASM
// Clamp a restored window rect so its title bar stays reachable on SOME
// monitor. Guards against layouts saved on a since-unplugged second screen
// (the classic "my window restored off-screen" trap). If the rect overlaps
// no monitor's work area by at least kMinVisible px, snap it into the
// primary monitor's work area.
void clampToVisibleMonitor(GLFWwindow* /*window*/, OsWindowGeom& g)
{
    // Gather what GLFW knows, then let the pure rule decide.
    std::vector<pom1::wingeom::Rect> areas;
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    areas.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        pom1::wingeom::Rect r;
        glfwGetMonitorWorkarea(monitors[i], &r.x, &r.y, &r.w, &r.h);
        areas.push_back(r);
    }
    pom1::wingeom::Rect primary;
    bool havePrimary = false;
    if (GLFWmonitor* p = glfwGetPrimaryMonitor()) {
        glfwGetMonitorWorkarea(p, &primary.x, &primary.y, &primary.w, &primary.h);
        havePrimary = true;
    }
    pom1::wingeom::clampToWorkAreas(g, areas, havePrimary ? &primary : nullptr);
}
#endif

// WASM: ini/ is mounted on IDBFS (see shell.html preRun) — writes only reach
// IndexedDB after an FS.syncfs flush. Debounced JS-side so bursts of saves
// coalesce into one IndexedDB transaction.
void syncIniToIdbfs()
{
#if POM1_IS_WASM
    EM_ASM({
        if (typeof FS === 'undefined' || !FS.syncfs) return;
        if (Module.pom1IniSyncPending) return;
        Module.pom1IniSyncPending = true;
        setTimeout(function() {
            Module.pom1IniSyncPending = false;
            FS.syncfs(false, function(err) {
                if (err) console.warn('POM1 ini sync failed:', err);
            });
        }, 250);
    });
#endif
}

/** Flush Memory Map Bar geometry into ImGui .ini settings before SaveIniSettingsToDisk.
 *  1) Prefer the live ImGuiWindow when it exists (same frame ordering issues as before).
 *  2) Else use the last Pos/Size captured while the bar was visible — so shutdown or
 *     preset switch after closing the bar still persists position in imgui_preset_NN.ini. */
void syncMemoryBarIniToDisk(const char* windowName,
                            bool storedGeomValid,
                            const ImVec2& storedPos,
                            const ImVec2& storedSize)
{
    ImGuiContext& g = *GImGui;
    if (ImGuiWindow* window = ImGui::FindWindowByName(windowName)) {
        if (window->Flags & ImGuiWindowFlags_NoSavedSettings)
            return;
        ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByWindow(window);
        if (!settings) {
            settings = ImGui::CreateNewWindowSettings(window->Name);
            window->SettingsOffset = g.SettingsWindows.offset_from_ptr(settings);
        }
        if (settings->ID != window->ID)
            return;
        settings->Pos = ImVec2ih(window->Pos);
        settings->Size = ImVec2ih(window->SizeFull);
        settings->IsChild = (window->Flags & ImGuiWindowFlags_ChildWindow) != 0;
        settings->Collapsed = window->Collapsed;
        settings->WantDelete = false;
        return;
    }
    if (!storedGeomValid || storedSize.x <= 0.0f || storedSize.y <= 0.0f)
        return;

    const ImGuiID id = ImHashStr(windowName);
    ImGuiWindowSettings* settings = ImGui::FindWindowSettingsByID(id);
    if (!settings)
        settings = ImGui::CreateNewWindowSettings(windowName);
    if (settings->ID != id)
        return;
    settings->Pos = ImVec2ih(storedPos);
    settings->Size = ImVec2ih(storedSize);
    settings->IsChild = false;
    settings->Collapsed = false;
    settings->WantDelete = false;
}

} // namespace

void MainWindow_ImGui::savePresetLayout(int idx)
{
    if (idx < 0 || idx >= kMachinePresetCount) return;
    std::error_code ec;
    std::filesystem::create_directories("ini", ec);
    if (ec) {
        pom1::log().warn("Layout",
            "create_directories(ini) failed: " + ec.message());
        return;
    }
    const std::string iniPath = iniPathForPreset(idx);
    syncMemoryBarIniToDisk("Memory Map Bar", memoryBarLastGeomValid,
                           memoryBarLastPos, memoryBarLastSize);
    syncMemoryBarIniToDisk("Memory Map Bar (Horizontal)", memoryBarHLastGeomValid,
                           memoryBarHLastPos, memoryBarHLastSize);
    ensureWindowSettingsHandler();  // so SaveIniSettingsToDisk emits [POM1Windows]
    ImGui::SaveIniSettingsToDisk(iniPath.c_str());  // geometry + window presence
    // Presence now lives in the .ini; drop any migrated legacy sidecar.
    std::filesystem::remove(pom1::fsPath(windowsPathForPreset(idx)), ec);
    pom1::log().debug("Layout",
        "Saved preset " + std::to_string(idx) + " → " + iniPath);
#if !POM1_IS_WASM
    if (window) {
        // Persist the WINDOWED rect (windowedPos/Width members, tracked every
        // frame while the window is neither maximized nor fullscreen — see
        // render()) plus the maximized/fullscreen flags, so a maximized or
        // fullscreen session restores with a sane underlying windowed rect.
        // Which rect and which mode go into the sidecar is pure policy —
        // pom1::layout::decidePersistedGeometry, pinned by
        // layout_decisions_smoke §2 (the kiosk exemption, the macOS space, and
        // GLFW_MAXIMIZED being meaningless inside one). This side only reads
        // the window.
        pom1::layout::SaveInputs in;
        glfwGetWindowSize(window, &in.liveW, &in.liveH);
        glfwGetWindowPos(window, &in.liveX, &in.liveY);
        in.windowedW = windowedWidth;
        in.windowedH = windowedHeight;
        in.windowedX = windowedPosX;
        in.windowedY = windowedPosY;
        in.maximizedAttrib     = glfwGetWindowAttrib(window, GLFW_MAXIMIZED) != 0;
        in.nativeFullscreen    = pom1::macWindowIsNativeFullscreen(window);
        in.anyFullscreen       = osWindowIsFullscreen();
        in.cliForcedFullscreen = cliForcedFullscreen_;
        const OsWindowGeom g = pom1::layout::decidePersistedGeometry(in);
        if (g.w > 0 && g.h > 0) saveSizeFile(idx, g);
    }
#endif
    syncIniToIdbfs();
}

bool MainWindow_ImGui::loadPresetLayout(int idx)
{
    if (idx < 0 || idx >= kMachinePresetCount) return false;
    const std::string path = iniPathForPreset(idx);
    std::error_code ec;
    if (!std::filesystem::exists(pom1::fsPath(path), ec)) return false;
    ensureWindowSettingsHandler();   // register before parsing presence
    iniHadPresenceSection_ = false;
    std::string ini;   // read, minus any DockId naming a node the file does not define
    if (!pom1::layout::readLayoutIni(path, ini)) return false;
    ImGui::LoadIniSettingsFromMemory(ini.data(), ini.size());  // geometry + [POM1Windows] presence
    // Migrate a pre-existing ini/preset_NN.windows sidecar (or an ini_defaults/
    // seed) only when the .ini itself carried no presence section. Overrides the
    // card-driven defaults applyMachineConfig set; savePresetLayout then folds it
    // into the .ini and removes the sidecar.
    if (!iniHadPresenceSection_)
        loadWindowFlags(idx);
#if !POM1_IS_WASM
    if (window) {
        OsWindowGeom g;
        const bool haveSize = loadSizeFile(idx, g);
        if (haveSize) clampToVisibleMonitor(window, g);
        // WHICH geometry applies is pure policy — pom1::layout::planLayoutRestore,
        // pinned branch by branch by layout_decisions_smoke §3. The two rules
        // that keep getting rediscovered live there: fullscreen is a SESSION
        // property and never a per-profile one (switching profile must not yank
        // the user out of it, and on macOS the setFrame: behind glfwSetWindowSize
        // is ignored inside a space anyway), and a native space is never
        // re-entered programmatically — only the green button owns it. This side
        // is left with the GLFW calls.
        const pom1::layout::RestorePlan plan =
            pom1::layout::planLayoutRestore(haveSize, g, osWindowIsFullscreen());
        if (plan.adoptWindowedRect) {
            // Adopt the incoming profile's windowed rect so LEAVING fullscreen
            // later lands on it.
            windowedWidth  = g.w;
            windowedHeight = g.h;
            if (g.havePos) { windowedPosX = g.x; windowedPosY = g.y; }
        }
        if (plan.action == pom1::layout::RestoreAction::EnterOwnFullscreen) {
            GLFWmonitor* monitor = glfwGetPrimaryMonitor();
            const GLFWvidmode* mode = monitor ? glfwGetVideoMode(monitor) : nullptr;
            if (monitor && mode) {
                glfwSetWindowMonitor(window, monitor, 0, 0,
                                     mode->width, mode->height, mode->refreshRate);
                fullscreen = true;
            }
        }
        if (plan.applyPos)  glfwSetWindowPos(window, g.x, g.y);
        if (plan.applySize) glfwSetWindowSize(window, g.w, g.h);
        if (plan.maximize)
            glfwMaximizeWindow(window);
        else if (plan.unmaximize && glfwGetWindowAttrib(window, GLFW_MAXIMIZED))
            glfwRestoreWindow(window);
        // The .ini just loaded was authored for a windowed frame, so the Apple 1
        // Screen would sit in a corner of the display — re-expand it, exactly as
        // the windowed→fullscreen transition does.
        if (plan.armExpand) armFullscreenScreenExpand();
    }
#endif
    return true;
}

// ---------------------------------------------------------------------------
// Window registry — single source of truth for every dismissable window.
//
// Adding a window means adding ONE row here. Presence persistence (the
// [POM1Windows][Open] section the settings handler writes into each preset
// .ini) and persistentWindowFlags() are both derived from this table, so the
// open/closed state of tutorials, peripheral panels and info/photo windows is
// covered automatically — no hand-maintained allow-list to drift out of sync.
// Only the transient file/config dialogs opt out (persistPresence=false):
// re-opening a half-finished "Save As" on a preset switch would be a bug, so
// they are excluded by data, explicitly, rather than by silent omission.
//
// `key` is the stable persistence token (never rename it — it is what lands in
// the .ini); `title` documents the ImGui Begin() title ImGui already keys the
// window's geometry by. `kind` is informational/grouping only today.
// ---------------------------------------------------------------------------
const std::vector<MainWindow_ImGui::WindowDescriptor>&
MainWindow_ImGui::windowRegistry()
{
    using K  = WindowKind;
    using MW = MainWindow_ImGui;
    static const std::vector<WindowDescriptor> kReg = {
        // key                    title                                        show flag                    kind            persist
        // ── Tools ───────────────────────────────────────────────────────────────────────────────────────────────────────────
#if POM1_DEVTOOLS
        { "Bench",                "POM1 Bench",                                &MW::showBench,              K::Tool,        true  , &MW::renderBenchWindow, CardId::Invalid, false, DockSlot::Workspace, /*resetOnPresetSwitch*/ false },
#endif
        { "Telemetry",            "Telemetry Side Channel",                    &MW::showTelemetry,          K::Tool,        true  , &MW::renderTelemetryWindow, CardId::Invalid, false, DockSlot::Bottom, /*resetOnPresetSwitch*/ false },
        { "TMS9918Inspector",     "TMS9918 VDP Inspector",                     &MW::showTMS9918Inspector,   K::Tool,        true  , &MW::renderTMS9918InspectorWindow, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "SiliconStrict",        "Silicon Strict Inspector",                  &MW::showSiliconStrictWindow,K::Tool,        true  , &MW::renderSiliconStrictWindow, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "MemoryViewer",         "Memory Viewer",                             &MW::showMemoryViewer,       K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "MemoryViewer2",        "Memory Viewer 2",                           &MW::showMemoryViewer2,      K::Tool,        true, &MW::renderMemoryViewer2, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "MemoryViewer3",        "Memory Viewer 3",                           &MW::showMemoryViewer3,      K::Tool,        true, &MW::renderMemoryViewer3, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "MemoryViewer4",        "Memory Viewer 4",                           &MW::showMemoryViewer4,      K::Tool,        true, &MW::renderMemoryViewer4, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "Debugger",             "CPU Debug Console",                         &MW::showDebugger,           K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Bottom, /*resetOnPresetSwitch*/ false },
        { "Watch",                "Watch",                                     &MW::showWatch,              K::Tool,        true, &MW::renderWatchWindow,       CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "Disassembly",          "Disassembly",                               &MW::showDisassembly,        K::Tool,        true, &MW::renderDisassemblyWindow, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "Profiler",             "Profiler",                                  &MW::showProfiler,           K::Tool,        true, &MW::renderProfilerWindow,    CardId::Invalid, false, DockSlot::Bottom, /*resetOnPresetSwitch*/ false },
        { "MemoryHeatmap",        "Memory Heatmap",                            &MW::showMemoryHeatmap,      K::Tool,        true, &MW::renderMemoryHeatmapWindow, CardId::Invalid, false, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "RewindTimeline",       "State Rewind",                              &MW::showRewindTimeline,     K::Tool,        true  , &MW::renderRewindTimelineWindow, CardId::Invalid, /*desktopOnly*/ true, DockSlot::Right, /*resetOnPresetSwitch*/ false },
        { "MemoryMapGrid",        "Memory Map Grid",                           &MW::showMemoryMapGrid,      K::Tool,        true  , &MW::renderMemoryMapGridWindow, CardId::Invalid, false, DockSlot::Workspace },
        { "MemoryBar",            "Memory Map Bar",                            &MW::showMemoryBar,          K::Tool,        true  , &MW::renderMemoryBarWindow },
        { "MemoryBarH",           "Memory Map Bar (Horizontal)",               &MW::showMemoryBarH,         K::Tool,        true  , &MW::renderMemoryBarHorizontalWindow },
        // ── Peripheral / card panels ──────────────────────────────────────────────────────────────────────────────────────────
        { "CassetteDeck",         "Apple-1 Cassette Deck",                     &MW::showCassetteDeck,       K::Peripheral,  true  , &MW::renderCassetteDeckWindow, CardId::Invalid, false, DockSlot::Workspace },
        { "GraphicsCard",         "Uncle Bernie's GEN2 HGR Graphic Card",      &MW::showGraphicsCard,       K::Peripheral,  true  , &MW::renderGraphicsCardWindow, CardId::Gen2, false, DockSlot::Workspace },
#if POM1_DEVTOOLS
        { "HGRPaintEditor",       "HGR Paint Editor",                          &MW::showHGRPaintEditor,     K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Workspace, /*resetOnPresetSwitch*/ false },
        { "HGRSpriteEditor",      "HGR Sprite Editor",                         &MW::showHGRSpriteEditor,    K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Workspace, /*resetOnPresetSwitch*/ false },
        { "TMSPaintEditor",       "TMS9918 Paint Editor",                      &MW::showTMSPaintEditor,     K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Workspace, /*resetOnPresetSwitch*/ false },
        { "TMSSpriteEditor",      "TMS9918 Sprite Editor",                     &MW::showTMSSpriteEditor,    K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Workspace, /*resetOnPresetSwitch*/ false },
        { "SfxEditor",            "Beeper SFX Editor",                         &MW::showSfxEditor,          K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Workspace, /*resetOnPresetSwitch*/ false },
        { "SidTracker",           "SID Tracker",                               &MW::showSidTracker,         K::Tool,        true, nullptr, CardId::Invalid, false, DockSlot::Workspace, /*resetOnPresetSwitch*/ false },
#endif
        { "TMS9918",              "P-LAB Graphic Card (TMS9918)",              &MW::showTMS9918,            K::Peripheral,  true  , &MW::renderTMS9918Window, CardId::Tms9918, false, DockSlot::Workspace },
        { "GT6144",               "SWTPC GT-6144 Graphic Terminal",            &MW::showGT6144,             K::Peripheral,  true  , &MW::renderGT6144Window, CardId::Gt6144, false, DockSlot::Workspace },
        { "IECCard",              "IEC Disk",                                  &MW::showIECCard,            K::Peripheral,  true  , &MW::renderIECCardWindow, CardId::Iec, false, DockSlot::Bottom },
        { "WiFiModem",            "P-LAB Wi-Fi Modem",                         &MW::showWiFiModem,          K::Peripheral,  true  , &MW::renderWiFiModemWindow, CardId::WifiModem, false, DockSlot::Bottom },
        { "TerminalCard",         "P-LAB Terminal Card",                       &MW::showTerminalCard,       K::Peripheral,  true  , &MW::renderTerminalCardWindow, CardId::TerminalCard, false, DockSlot::Bottom },
        { "PR40",                 "SWTPC PR-40 Printer",                       &MW::showPR40,               K::Peripheral,  true  , &MW::renderPR40Window, CardId::Pr40, false, DockSlot::Bottom },
        { "A1IO_RTC",             "P-LAB I/O Board & RTC",                     &MW::showA1IO_RTC,           K::Peripheral,  true  , &MW::renderA1IO_RTCWindow, CardId::A1IoRtc, false, DockSlot::Bottom },
        { "JukeBox",              "P-LAB Juke-Box",                            &MW::showJukeBox,            K::Peripheral,  true  , &MW::renderJukeBoxWindow, CardId::JukeBox },
        { "CodeTankLibrary",      "P-LAB CodeTank Library",                    &MW::showCodeTankLibrary,    K::Peripheral,  true  , &MW::renderCodeTankLibraryWindow, CardId::Invalid, false, DockSlot::Right },
        // ── Tutorials (Help > Tutorials) ──────────────────────────────────────────────────────────────────────────────────────
        { "TutorialIntegerBasic", "Tutorial: Integer BASIC",                   &MW::showTutorialIntegerBasic, K::Tutorial,  true , &MW::renderTutorialIntegerBasicWindow },
        { "TutorialApplesoft",    "Tutorial: Applesoft Lite",                  &MW::showTutorialApplesoft,  K::Tutorial,    true  , &MW::renderTutorialApplesoftWindow },
        { "TutorialMicroSD",      "Tutorial: microSD",                         &MW::showTutorialMicroSD,    K::Tutorial,    true  , &MW::renderTutorialMicroSDWindow },
        { "TutorialCassette",     "Tutorial: Cassette (ACI)",                  &MW::showTutorialCassette,   K::Tutorial,    true  , &MW::renderTutorialCassetteWindow },
        { "TutorialModemBBS",     "Tutorial: Wi-Fi Modem BBS",                 &MW::showTutorialModemBBS,   K::Tutorial,    true  , &MW::renderTutorialModemBBSWindow },
        { "TutorialGT6144",       "Tutorial: SWTPC GT-6144",                   &MW::showTutorialGT6144,     K::Tutorial,    true  , &MW::renderTutorialGT6144Window },
        { "TutorialIECCard",      "Tutorial: IEC",                             &MW::showTutorialIECCard,    K::Tutorial,    true  , &MW::renderTutorialIECCardWindow },
        { "TutorialPR40",         "Tutorial: SWTPC PR-40 Printer",             &MW::showTutorialPR40,       K::Tutorial,    true  , &MW::renderTutorialPR40Window },
        { "TutorialTMS9918",      "Tutorial: P-LAB TMS9918",                   &MW::showTutorialTMS9918,    K::Tutorial,    true  , &MW::renderTutorialTMS9918Window },
        { "TutorialA1IORTC",      "Tutorial: P-LAB A1-IO & RTC",               &MW::showTutorialA1IORTC,    K::Tutorial,    true  , &MW::renderTutorialA1IORTCWindow },
        { "TutorialSID",          "Tutorial: A1-SID / A1-AUDIO SE",            &MW::showTutorialSID,        K::Tutorial,    true  , &MW::renderTutorialSIDWindow },
        { "TutorialGEN2HGR",      "Tutorial: Uncle Bernie's GEN2 HGR",         &MW::showTutorialGEN2HGR,    K::Tutorial,    true  , &MW::renderTutorialGEN2HGRWindow },
        { "TutorialCFFA1",        "Tutorial: CFFA1 CompactFlash",              &MW::showTutorialCFFA1,      K::Tutorial,    true  , &MW::renderTutorialCFFA1Window },
        { "TutorialJukeBox",      "Tutorial: P-LAB Juke-Box",                  &MW::showTutorialJukeBox,    K::Tutorial,    true  , &MW::renderTutorialJukeBoxWindow },
        { "TutorialTerminalCard", "Tutorial: P-LAB Terminal Card",             &MW::showTutorialTerminalCard, K::Tutorial,  true , &MW::renderTutorialTerminalCardWindow },
        { "TutorialKrusader",     "Tutorial: Krusader",                        &MW::showTutorialKrusader,   K::Tutorial,    true  , &MW::renderTutorialKrusaderWindow },
        // ── Info / credits / photos ───────────────────────────────────────────────────────────────────────────────────────────
        { "About",                "About POM1",                                &MW::showAbout,              K::Info,        true  , &MW::renderAboutDialog },
        { "SpecialThanks",        "Ports & acknowledgements",                  &MW::showSpecialThanks,      K::Info,        true  , &MW::renderSpecialThanksWindow },
        { "HardwareReference",    "Hardware Reference",                        &MW::showHardwareReference,  K::Info,        true  , &MW::renderHardwareReferenceWindow },
        { "SoftwareReference",    "Software Reference",                        &MW::showSoftwareReference,  K::Info,        true  , &MW::renderSoftwareReferenceWindow },
        { "ShortcutsHelp",        "Keyboard Shortcuts",                        &MW::showShortcutsHelp,      K::Info,        true  , &MW::renderShortcutsHelpWindow, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
        { "Welcome",              "Welcome",                                   &MW::showWelcome,            K::Info,        true  , &MW::renderWelcomeWindow },
        { "WozJobsPhoto",         "Woz & Jobs (1976)",                         &MW::showWozJobsPhoto,       K::Info,        true  },
        { "WozJobsRectPhoto",     "Apple-1 Demo Session (1976)",               &MW::showWozJobsRectPhoto,   K::Info,        true  },
        { "TmsBoardPhoto",        "P-LAB TMS9918 Card (Photo)",                &MW::showTmsBoardPhoto,      K::Info,        true  },
        { "Gen2WorkbenchPhoto",   "GEN2 Video Workbench (Photo)",              &MW::showGen2WorkbenchPhoto, K::Info,        true  },
        { "KeyboardPhoto",        "Apple-1 ASCII Keyboard",                    &MW::showKeyboardPhoto,      K::Peripheral,  true  , &MW::renderKeyboardPhotoWindow },
        { "WozPhoto",             "Steve Wozniak (Photo)",                     &MW::showWozPhoto,           K::Info,        true  },
        { "CopsonApple1Photo",    "Apple-1 (Copson) Photo",                    &MW::showCopsonApple1Photo,  K::Info,        true  },
        { "HappyWozPhoto",        "Apple-1 Happy Woz (Photo)",                 &MW::showHappyWozPhoto,      K::Info,        true  },
        { "PlabTms9918Photo",     "P-LAB TMS9918 Board (Photo)",               &MW::showPlabTms9918Photo,   K::Info,        true  },
        // ── Transient dialogs — NOT persisted (would re-pop a file/config op) ─────────────────────────────────────────────────
        { "ScreenConfig",         "Display Settings",                          &MW::showScreenConfig,       K::Dialog,      false , &MW::renderScreenConfigDialog },
        { "CrtSettings",          "CRT Effects",                               &MW::showCrtSettings,        K::Dialog,      false , &MW::renderCrtSettingsWindow, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
        { "MemoryConfig",         "Memory Settings",                           &MW::showMemoryConfig,       K::Dialog,      false , &MW::renderMemoryConfigDialog },
        { "LoadDialog",           "Load Program",                              &MW::showLoadDialog,         K::Dialog,      false , &MW::renderLoadDialog },
        { "LoadTapeDialog",       "Load Tape",                                 &MW::showLoadTapeDialog,     K::Dialog,      false , &MW::renderLoadTapeDialog },
        { "SaveDialog",           "Save Memory",                               &MW::showSaveDialog,         K::Dialog,      false , &MW::renderSaveDialog, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
        { "SaveTapeDialog",       "Save Tape",                                 &MW::showSaveTapeDialog,     K::Dialog,      false , &MW::renderSaveTapeDialog, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
        { "ImageToApple1",        "Image to Apple-1 Text",                     &MW::showImageToApple1,      K::Dialog,      false , &MW::renderImageToApple1Window, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
        { "LoadSnapshotDialog",   "Load Snapshot",                             &MW::showLoadSnapshotDialog, K::Dialog,      false , &MW::renderLoadSnapshotDialog, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
        { "SaveSnapshotDialog",   "Save Snapshot",                             &MW::showSaveSnapshotDialog, K::Dialog,      false , &MW::renderSaveSnapshotDialog, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
        // Boot/relaunch profile selector — a full-viewport overlay, not a saved
        // window. Persisting it would re-open the chooser over the machine on
        // every load. Listed (persist=false) so the completeness audit accounts
        // for every show* flag rather than silently omitting this one.
        // The palette is a Dialog on purpose: K::Dialog rows are omitted from the
        // Windows menu (they are reached from the action that needs them) and
        // skipped by buildPaletteEntries, so the palette does not list itself.
        // persistPresence=false — reopening it on a profile switch would be a bug.
        { "CommandPalette",       "Command Palette",                           &MW::showCommandPalette,     K::Dialog,      false , &MW::renderCommandPalette },
        { "ProfileChooser",       "Profile Chooser",                           &MW::showProfileChooser,     K::Dialog,      false, nullptr, CardId::Invalid, false, DockSlot::Float, /*resetOnPresetSwitch*/ false },
    };
    return kReg;
}

std::vector<std::pair<const char*, bool*>> MainWindow_ImGui::persistentWindowFlags()
{
    // Derived from windowRegistry(): every row whose presence is part of a
    // saved profile, as a {stable key → this instance's live show* flag} pair.
    std::vector<std::pair<const char*, bool*>> out;
    for (const auto& d : windowRegistry())
        if (d.persistPresence)
            out.push_back({ d.key, &(this->*d.show) });
    return out;
}

// ---------------------------------------------------------------------------
// Presence persistence — folded into the preset .ini via a custom ImGui
// settings handler. ImGui's own ini stores each window's position/size/
// collapsed state but NOT whether the app has it *open* (that lives in the
// show* bools). This handler writes a [POM1Windows][Open] section into the
// same file, so geometry + presence round-trip together through Load/Save-
// IniSettingsFromDisk. Replaces the former ini/preset_NN.windows sidecar.
// ---------------------------------------------------------------------------
void* MainWindow_ImGui::windowSettings_ReadOpen(ImGuiContext*, ImGuiSettingsHandler* h, const char* name)
{
    // Single entry: [POM1Windows][Open]. Returning non-null makes ImGui feed
    // each following line to ReadLine. Record that the .ini carried presence
    // so loadPresetLayout skips the legacy-sidecar migration.
    auto* self = static_cast<MainWindow_ImGui*>(h->UserData);
    if (self && std::strcmp(name, "Open") == 0) {
        self->iniHadPresenceSection_ = true;
        return self;
    }
    return nullptr;
}

void MainWindow_ImGui::windowSettings_ReadLine(ImGuiContext*, ImGuiSettingsHandler* h, void* entry, const char* line)
{
    auto* self = static_cast<MainWindow_ImGui*>(entry ? entry : h->UserData);
    if (!self) return;
    const char* eq = std::strchr(line, '=');
    if (!eq) return;
    const std::string key(line, static_cast<std::size_t>(eq - line));
    const char c = eq[1];
    const bool val = (c == '1' || c == 't' || c == 'T' || c == 'y' || c == 'Y');
    for (const auto& wf : self->persistentWindowFlags())
        if (key == wf.first) { *wf.second = val; break; }
}

void MainWindow_ImGui::windowSettings_WriteAll(ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out_buf)
{
    auto* self = static_cast<MainWindow_ImGui*>(h->UserData);
    if (!self) return;
    out_buf->appendf("[%s][Open]\n", h->TypeName);
    for (const auto& wf : self->persistentWindowFlags())
        out_buf->appendf("%s=%d\n", wf.first, *wf.second ? 1 : 0);
    out_buf->append("\n");
}

void MainWindow_ImGui::ensureWindowSettingsHandler()
{
    if (windowSettingsHandlerRegistered_) return;
    if (ImGui::GetCurrentContext() == nullptr) return;        // need a live context
    if (ImGui::FindSettingsHandler("POM1Windows") != nullptr) {
        windowSettingsHandlerRegistered_ = true;              // already added this session
        return;
    }
    ImGuiSettingsHandler ini_handler;                         // ctor zero-inits the optional fns
    ini_handler.TypeName   = "POM1Windows";
    ini_handler.TypeHash   = ImHashStr("POM1Windows");
    ini_handler.ReadOpenFn = windowSettings_ReadOpen;
    ini_handler.ReadLineFn = windowSettings_ReadLine;
    ini_handler.WriteAllFn = windowSettings_WriteAll;
    ini_handler.UserData   = this;
    ImGui::AddSettingsHandler(&ini_handler);                  // ImGui copies it by value
    windowSettingsHandlerRegistered_ = true;
}

bool MainWindow_ImGui::loadWindowFlags(int idx)
{
    if (idx < 0 || idx >= kMachinePresetCount) return false;
    std::ifstream f(pom1::fsPath(windowsPathForPreset(idx)));
    if (!f) return false;
    // key → "1"/"0", applied only to keys present in the file (a partial file
    // leaves the rest at the applyMachineConfig default).
    const auto flags = persistentWindowFlags();
    std::string line;
    while (std::getline(f, line)) {
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const char c = (eq + 1 < line.size()) ? line[eq + 1] : '0';
        const bool val = (c == '1' || c == 't' || c == 'T' || c == 'y' || c == 'Y');
        for (const auto& wf : flags)
            if (key == wf.first) { *wf.second = val; break; }
    }
    return true;
}

// Settings → "Reset Window Layout": drop the active preset's saved ImGui ini +
// .size sidecar and the live ImGui window settings, re-seed the factory
// positions, force them onto the live windows for a couple of frames, and
// resize the OS window to the preset's default extent. (Placed after the
// iniPathForPreset/sizePathForPreset helpers so they are in scope.)
void MainWindow_ImGui::resetActivePresetLayout()
{
    const int idx = activePresetIndex;
    if (idx < 0 || idx >= kMachinePresetCount) return;
    const MachineConfig* cfgPtr = machinePresetAt(idx);
    if (!cfgPtr) return;
    const MachineConfig& cfg = *cfgPtr;

    keepPreviousLayout();                      // a reset can be taken back: Settings > Layouts > Previous layout
    ImGui::ClearIniSettings();                 // wipe live window settings store
    std::error_code ec;
    std::filesystem::remove(pom1::fsPath(iniPathForPreset(idx)), ec);
    std::filesystem::remove(pom1::fsPath(sizePathForPreset(idx)), ec);
    std::filesystem::remove(pom1::fsPath(windowsPathForPreset(idx)), ec);  // drop saved open/closed set
    memoryBarLastGeomValid  = false;
    memoryBarHLastGeomValid = false;

    // Curated factory layout: when ini_defaults/ ships a snapshot for this
    // preset (DevBench 0-2, CodeTank 9), re-seed and load it so reset restores
    // the FULL reviewed arrangement — every window's geometry, the open/closed
    // set and the OS window size — rather than the sparse hard-coded
    // kMachinePresets[].layout. loadPresetLayout's LoadIniSettingsFromDisk
    // force-applies geometry to live windows and seeds late-materialised ones
    // at creation, exactly like a normal preset switch.
    char iniBase[48], sizeBase[48];
    std::snprintf(iniBase, sizeof(iniBase), "imgui_preset_%02d.ini", idx);
    std::snprintf(sizeBase, sizeof(sizeBase), "preset_%02d.size", idx);
    copyIniDefaultsFileTo(sizeBase, sizePathForPreset(idx));  // OS window size sidecar
    const bool curated =
        copyIniDefaultsFileTo(iniBase, iniPathForPreset(idx)) && loadPresetLayout(idx);
    // What a reset has to do beyond the files is pure policy —
    // pom1::layout::planLayoutReset, pinned by layout_decisions_smoke §5.
    const pom1::layout::ResetPlan plan =
        pom1::layout::planLayoutReset(curated, osWindowIsFullscreen());

    pendingLayout.clear();
    if (curated) {
        layoutResetForceFrames = plan.forceFrames;   // 0 — the ini already applied
        setStatusMessage("Window layout reset to factory default", 2.5f);
        return;
    }

    // No curated seed — rebuild from the hard-coded layout table and force it
    // onto live windows for a couple of frames.
    for (int i = 0; i < cfg.layoutCount; ++i) {
        const auto& p = cfg.layout[i];
        pendingLayout.push_back({p.name, toImVec2(p.pos), toImVec2(p.size)});
    }
    layoutResetForceFrames = plan.forceFrames;

#if !POM1_IS_WASM
    if (window && plan.resizeOsWindow) {
        int glfwW = 0, glfwH = 0;
        defaultOsWindowSize(idx, glfwW, glfwH);
        glfwSetWindowSize(window, glfwW, glfwH);
    }
    if (window && plan.dropScreenPlacement) {
        // Fullscreen: the table's coordinates are windowed-frame ones, so the
        // Apple 1 Screen would be force-moved into the top-left corner of a
        // screen-sized frame. Its entry goes first — the force applies with
        // ImGuiCond_Always and applyPendingLayout runs AFTER the expand's
        // SetNextWindowSize, so keeping it stamps the windowed rect back over
        // the expand. Every other window still gets the factory arrangement
        // inside the fullscreen frame.
        pendingLayout.erase(
            std::remove_if(pendingLayout.begin(), pendingLayout.end(),
                           [](const PendingWindowPlacement& p) {
                               return p.name == "Apple 1 Screen";
                           }),
            pendingLayout.end());
    }
    if (window && plan.armExpand)
        armFullscreenScreenExpand();
#endif
    setStatusMessage("Window layout reset to preset default", 2.5f);
}

// Settings → "Reset ALL Presets' Layouts": delete every preset's saved ImGui
// ini + .size, re-seed fresh factory files for all of them, and reset the
// active preset's live windows now. Other presets snap to their defaults the
// next time they are loaded.
void MainWindow_ImGui::resetAllPresetLayouts()
{
    std::error_code ec;
    for (int i = 0; i < kMachinePresetCount; ++i) {
        std::filesystem::remove(pom1::fsPath(iniPathForPreset(i)), ec);
        std::filesystem::remove(pom1::fsPath(sizePathForPreset(i)), ec);
        std::filesystem::remove(pom1::fsPath(windowsPathForPreset(i)), ec);
    }
    resetActivePresetLayout();             // wipes live state + active files, resizes OS window
    pregenerateMissingPresetLayouts();     // re-write factory ini/.size for all presets
    setStatusMessage("All preset window layouts reset to factory default", 3.0f);
}

// ---------------------------------------------------------------------------
// pregenerateMissingPresetLayouts -- write out default ini/imgui_preset_NN.ini
// + ini/preset_NN.size for every preset that doesn't have one yet, using the
// hard-coded `kMachinePresets[i].layout` defaults (window name + pos + size).
// For any index, when `ini_defaults/imgui_preset_NN.ini` and
// `ini_defaults/preset_NN.size` ship under the tracked `ini_defaults/` dir,
// those curated files are copied instead — they are the canonical factory
// defaults (keep in sync with kMachinePresets[NN]). Shipped for all 13 presets
// (0-12): the curated layouts under ini_defaults/ are the default baseline for
// every profile on a fresh, config-less install.
//
// Called once at boot. Ensures the ini/ directory is fully populated even
// before the user visits each preset, so that:
//   1. Defaults are always discoverable and editable on disk.
//   2. The ini files act as a versioned snapshot of the canonical layouts.
//   3. Users can hand-edit any preset's layout without having to first launch
//      it (handy for kiosk / repo-shipping setups).
//
// Does NOT overwrite existing ini files — user customisations are preserved.
// ---------------------------------------------------------------------------
void MainWindow_ImGui::pregenerateMissingPresetLayouts()
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories("ini", ec);
    if (ec) return;

    int generated = 0;
    for (int idx = 0; idx < kMachinePresetCount; ++idx) {
        // Seed the open/closed-window sidecar from ini_defaults/ when a curated
        // one ships there — lets a saved arrangement become the default baseline
        // on a fresh (config-less) install. Never overwrites a user's own.
        const std::string winPath = windowsPathForPreset(idx);
        if (!fs::exists(pom1::fsPath(winPath), ec)) {
            char winBase[48];
            std::snprintf(winBase, sizeof(winBase), "preset_%02d.windows", idx);
            copyIniDefaultsFileTo(winBase, winPath);
        }

        const std::string iniPath = iniPathForPreset(idx);
        const std::string sizePath = sizePathForPreset(idx);
        const bool iniExists  = fs::exists(pom1::fsPath(iniPath), ec);
        const bool sizeExists = fs::exists(pom1::fsPath(sizePath), ec);
        if (iniExists && sizeExists) continue;

        const MachineConfig* cfgPtr = machinePresetAt(idx);
    if (!cfgPtr) return;
    const MachineConfig& cfg = *cfgPtr;

        // Write the .ini file with one [Window][...] section per layout entry.
        if (!iniExists) {
            char iniBase[48];
            std::snprintf(iniBase, sizeof(iniBase), "imgui_preset_%02d.ini", idx);
            bool seededFromDefaults = copyIniDefaultsFileTo(iniBase, iniPath);
            if (!seededFromDefaults) {
                std::ofstream f(pom1::fsPath(iniPath));
                if (!f) continue;
                for (int i = 0; i < cfg.layoutCount; ++i) {
                    const MachineWindowPlacement& w = cfg.layout[i];
                    f << "[Window][" << w.name << "]\n";
                    f << "Pos=" << static_cast<int>(w.pos.x) << ','
                                << static_cast<int>(w.pos.y) << '\n';
                    if (w.size.x > 0.0f && w.size.y > 0.0f) {
                        f << "Size=" << static_cast<int>(w.size.x) << ','
                                      << static_cast<int>(w.size.y) << '\n';
                    }
                    f << '\n';
                }
            }
        }

        // Write the .size file with the bounding box of the layout, plus a
        // small floor matching the canonical Fantasy preset (last entry) so
        // that no preset starts smaller than the reference frame.
        if (!sizeExists) {
            char sizeBase[48];
            std::snprintf(sizeBase, sizeof(sizeBase), "preset_%02d.size", idx);
            bool seededFromDefaults = copyIniDefaultsFileTo(sizeBase, sizePath);
            if (!seededFromDefaults) {
                // Need a fallback Apple-1 screen size — use the spec's size if
                // present, else a reasonable 843x701 baseline.
                ImVec2 fallback(843.0f, 701.0f);
                for (int i = 0; i < cfg.layoutCount; ++i) {
                    if (std::string(cfg.layout[i].name) == "Apple 1 Screen"
                        && cfg.layout[i].size.x > 0.0f) {
                        fallback = toImVec2(cfg.layout[i].size);
                        break;
                    }
                }
                // Third caller of the same rule (with the seeded-file pads and
                // no screen-window base): bounding box, floored at the explicit
                // default Fantasy preset's reference frame.
                const MachineConfig& fantasy =
                    kMachinePresets[pom1::presetIndex(kDefaultPresetId)];
                pom1::layout::OsWindowSizeInputs in;
                const ImVec2 extent =
                    pom1::mainwindow::detail::computePresetLayoutExtent(cfg, fallback);
                const ImVec2 fext =
                    pom1::mainwindow::detail::computePresetLayoutExtent(fantasy, fallback);
                in.extentW      = extent.x;
                in.extentH      = extent.y;
                in.floorExtentW = fext.x;
                in.floorExtentH = fext.y;
                in.rightPad     = 10.0f;
                in.bottomPad    = 60.0f;
                const pom1::layout::OsWindowSize sz =
                    pom1::layout::computeOsWindowSize(in);
                OsWindowGeom g;
                g.w = sz.w;
                g.h = sz.h;   // no position: factory default leaves placement to the OS
                saveSizeFile(idx, g);
            }
        }
        ++generated;
    }
    if (generated > 0) {
        pom1::log().debug("Layout",
            "Pre-generated " + std::to_string(generated) +
            " preset layout file(s) under ini/");
    }
}

// ---------------------------------------------------------------------------
// Debounced layout autosave. ImGui raises io.WantSaveIniSettings a few seconds
// after any window move/resize/collapse when io.IniFilename == nullptr; window
// presence (the show* flags) never touches ImGui's settings, so it is tracked
// by hashing the persistent-flag bitset. Either signal arms a short debounce,
// then the active preset's whole profile is saved. This is what makes a crash
// (desktop) or a tab close (WASM — the shutdown save never runs there) lose at
// most a few seconds of arrangement instead of the whole session.
// ---------------------------------------------------------------------------
void MainWindow_ImGui::maybeAutosaveLayout(float deltaTime)
{
    if (activePresetIndex < 0 || showProfileChooser) return;
    ImGuiIO& io = ImGui::GetIO();
    bool dirty = false;
    if (io.WantSaveIniSettings) {
        io.WantSaveIniSettings = false;   // consumed — we own persistence
        dirty = true;
    }

    // FNV-1a over the presence bitset — presence changes don't mark ImGui's
    // settings dirty, so they need their own change detection.
    uint64_t h = 1469598103934665603ull;
    for (const auto& wf : persistentWindowFlags())
        h = (h ^ (*wf.second ? 0x9Eu : 0x3Bu)) * 1099511628211ull;
    if (!presenceHashValid_) {
        lastPresenceHash_ = h;
        presenceHashValid_ = true;
    } else if (h != lastPresenceHash_) {
        lastPresenceHash_ = h;
        dirty = true;
    }

    constexpr float kAutosaveDebounceSeconds = 2.0f;
    if (dirty)
        layoutDirtyForSeconds_ = 0.0f;
    else if (layoutDirtyForSeconds_ >= 0.0f)
        layoutDirtyForSeconds_ += deltaTime;

    if (layoutDirtyForSeconds_ >= kAutosaveDebounceSeconds) {
        layoutDirtyForSeconds_ = -1.0f;
        savePresetLayout(activePresetIndex);
    }
}

void MainWindow_ImGui::saveActivePresetLayoutNow()
{
    if (activePresetIndex >= 0)
        savePresetLayout(activePresetIndex);
    saveUiSettings();
    layoutDirtyForSeconds_ = -1.0f;
}

// ---------------------------------------------------------------------------
// Global UI settings — ini/ui.settings. Session-wide (NOT per preset): theme,
// HiDPI mode + manual scale. Tiny key=value file, rewritten on every change.
// On WASM it lives under the IDBFS ini/ mount like the preset layouts.
// ---------------------------------------------------------------------------
// Interface theme + zoom. Both live here because they are ONE operation:
// ImGuiStyle::ScaleAllSizes() is cumulative (it multiplies the live values and
// folds the factor into the style), so applying a zoom twice on a live style
// compounds — padding doubles, then quadruples. Rebuilding the style from a
// default-constructed one on every call makes applyUiTheme() idempotent for a
// given (theme, uiScale_, uiDpiScale_) triple, which is what lets the zoom
// slider re-apply on every nudge. Technique borrowed from POM2's Pom2Theme.
//
// Fonts are NOT re-rasterised: Dear ImGui 1.92's dynamic font system scales
// through style.FontScaleMain (user zoom) and style.FontScaleDpi (monitor
// scale) at draw time, so no atlas rebuild / backend texture refresh is needed
// when the scale changes mid-session.
void MainWindow_ImGui::applyUiTheme(int theme)
{
    uiTheme_ = theme < 0 ? 0 : (theme > 2 ? 2 : theme);

    // Rebuild from pristine — see the note above.
    ImGuiStyle style = ImGuiStyle();
    switch (uiTheme_) {
    case 1:
        ImGui::StyleColorsLight(&style);
        style.FrameBorderSize = 0.0f;
        break;
    case 2: {
        // High contrast: dark base pushed to pure black/white with visible
        // borders — for low-vision use, not aesthetics.
        ImGui::StyleColorsDark(&style);
        ImVec4* c = style.Colors;
        c[ImGuiCol_Text]           = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
        c[ImGuiCol_TextDisabled]   = ImVec4(0.80f, 0.80f, 0.80f, 1.00f);
        c[ImGuiCol_WindowBg]       = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
        c[ImGuiCol_PopupBg]        = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
        c[ImGuiCol_Border]         = ImVec4(1.00f, 1.00f, 1.00f, 0.80f);
        c[ImGuiCol_FrameBg]        = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
        c[ImGuiCol_FrameBgHovered] = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
        c[ImGuiCol_FrameBgActive]  = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
        c[ImGuiCol_TitleBg]        = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
        c[ImGuiCol_TitleBgActive]  = ImVec4(0.15f, 0.15f, 0.60f, 1.00f);
        c[ImGuiCol_MenuBarBg]      = ImVec4(0.05f, 0.05f, 0.05f, 1.00f);
        c[ImGuiCol_CheckMark]      = ImVec4(1.00f, 1.00f, 0.00f, 1.00f);
        c[ImGuiCol_Button]         = ImVec4(0.15f, 0.15f, 0.15f, 1.00f);
        c[ImGuiCol_ButtonHovered]  = ImVec4(0.90f, 0.90f, 0.00f, 1.00f);
        c[ImGuiCol_ButtonActive]   = ImVec4(1.00f, 1.00f, 0.30f, 1.00f);
        c[ImGuiCol_NavCursor]      = ImVec4(1.00f, 1.00f, 0.00f, 1.00f);
        style.FrameBorderSize = 1.0f;
        break;
    }
    default:
        ImGui::StyleColorsDark(&style);
        style.FrameBorderSize = 0.0f;
        break;
    }

    // ── Zoom ──────────────────────────────────────────────────────────────
    // Geometry takes the full product; the fonts take the two factors
    // separately (ImGui multiplies them at draw time). The DPI half is off
    // while the user has unticked "Auto (follow monitor DPI)".
    uiScale_ = std::clamp(uiScale_, kUiScaleMin, kUiScaleMax);
    const float dpi = uiHiDpiAuto_ ? std::clamp(uiDpiScale_, 0.5f, 4.0f) : 1.0f;
    style.ScaleAllSizes(uiScale_ * dpi);
    style.FontScaleMain = uiScale_;
    style.FontScaleDpi  = dpi;

    ImGui::GetStyle() = style;
    // Publish for POM1's own chrome constants (toolbar / status bands), which
    // ScaleAllSizes knows nothing about — see detail::uiPx().
    setUiScaleTotal(uiScale_ * dpi);
}

void MainWindow_ImGui::setUiScale(float scale)
{
    const float v = std::clamp(scale, kUiScaleMin, kUiScaleMax);
    if (std::fabs(v - uiScale_) < 0.0005f) return;
    uiPendingWindowScale_ *= v / uiScale_;
    uiScale_ = v;
    applyUiTheme(uiTheme_);
}

void MainWindow_ImGui::setUiDpiScale(float scale)
{
    // Guard against a windowing system reporting 0 (or something absurd) — a
    // zero scale would collapse every padding and hide the font.
    const float v = (scale > 0.1f && scale < 8.0f) ? scale : 1.0f;
    if (std::fabs(v - uiDpiScale_) < 0.0005f) return;
    const float prev = uiDpiScale_;
    uiDpiScale_ = v;
    if (uiHiDpiAuto_) {
        // Not at boot: the very first seed arrives before any window exists, so
        // the ratio applies to nothing and the ini geometry stays untouched.
        uiPendingWindowScale_ *= v / prev;
        applyUiTheme(uiTheme_);
    }
}

void MainWindow_ImGui::syncUiDpiScale()
{
#if !defined(__APPLE__) && !POM1_IS_WASM
    // macOS scales through the framebuffer (io.DisplayFramebufferScale) and the
    // browser owns devicePixelRatio, so only the X11/Wayland/Win32 path polls.
    if (!uiHiDpiAuto_ || !window) return;
    float xs = 1.0f, ys = 1.0f;
    glfwGetWindowContentScale(window, &xs, &ys);
    setUiDpiScale(xs);
#endif
}

void MainWindow_ImGui::loadUiSettings()
{
    std::ifstream f("ini/ui.settings");
    if (!f) { applyUiTheme(uiTheme_); return; }
    std::string line;
    int   theme = uiTheme_;
    int   hidpiAuto = uiHiDpiAuto_ ? 1 : 0;
    // `hidpi_scale` is the pre-zoom key: a MANUAL font-only scale, meaningful
    // only when hidpi_auto=0. It seeds `ui_scale` when the newer key is absent
    // so a user who had pinned 1.50× keeps their size, now applied to the whole
    // interface instead of the fonts alone.
    float uiScale = -1.0f, hidpiScale = -1.0f;
    // Settings-file generation. Files written before 1.9.4 carry no
    // `settings_version` key; see the migration at the end of this function.
    int   settingsVersion = 0;
    while (std::getline(f, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        pom1::CrtParams& c = crtEffects.params;
        try {
            if      (key == "settings_version") settingsVersion = std::stoi(val);
            else if (key == "theme")       theme      = std::stoi(val);
            else if (key == "hidpi_auto")  hidpiAuto  = std::stoi(val);
            else if (key == "hidpi_scale") hidpiScale = std::stof(val);
            else if (key == "ui_scale")    uiScale    = std::stof(val);
            else if (key == "idle_throttle") uiIdleThrottle_ = (std::stoi(val) != 0);
            // Absent key → keep the per-platform compiled default (ImGui browser
            // on the Raspberry Pi, native picker elsewhere).
            else if (key == "native_dialogs")
                pom1::NativeFileDialog::setEnabled(std::stoi(val) != 0);
            else if (key == "debug_watch")     debugPanels.setWatchText(val);
            else if (key == "audio_muted")  { if (injectedAudio_) injectedAudio_->setMasterMuted(std::stoi(val) != 0); }
            else if (key == "audio_volume") { if (injectedAudio_) injectedAudio_->setMasterVolume(std::stof(val)); }
            else if (key == "crt_enabled")     crtEffects.enabled = (std::stoi(val) != 0);
            else if (key == "crt_brightness")  c.brightness        = std::stof(val);
            else if (key == "crt_contrast")    c.contrast          = std::stof(val);
            else if (key == "crt_saturation")  c.saturation        = std::stof(val);
            else if (key == "crt_hue")         c.hue               = std::stof(val);
            else if (key == "crt_sharpness")   c.sharpness         = std::stof(val);
            else if (key == "crt_persistence") c.persistence       = std::stof(val);
            else if (key == "crt_scanlines")   c.scanlines         = std::stof(val);
            else if (key == "crt_barrel")      c.barrel            = std::stof(val);
            else if (key == "crt_shadowmask") {
                int m = std::stoi(val);
                if (m < 0) m = 0; else if (m > 3) m = 3;
                c.shadowMask = static_cast<pom1::CrtParams::ShadowMask>(m);
            }
            else if (key == "crt_maskstrength") c.shadowMaskStrength = std::stof(val);
            else if (key == "crt_lumgain")      c.luminanceGain      = std::stof(val);
            else if (key == "crt_centerlight")  c.centerLighting     = std::stof(val);
            else if (key == "crt_gamma")        c.phosphorGamma      = std::stof(val);
        } catch (...) { /* ignore malformed line */ }
    }
    // ── Migration v0 → v1 (POM1 1.9.4) ───────────────────────────────────
    // The CRT effects shipped OFF with barrel 0.05; 1.9.4 turns them ON with a
    // lighter, deliberate bow (0.025). Both values live in this
    // file, and a saved value always wins over the compiled default — so every
    // machine that had ever run POM1 kept the old flat look forever, and on the
    // web the IDBFS-persisted copy did the same for returning visitors. That
    // reads as "the WASM build ignores the new default" when in fact it is the
    // stale file talking.
    //
    // A file with no `settings_version` predates 1.9.4: drop its CRT block and
    // take the current defaults once. Anything the user changes afterwards is
    // written back with settings_version=1 and is never touched again — the
    // migration cannot fire twice.
    if (settingsVersion < 1) {
        crtEffects.params  = pom1::CrtParams{};
        crtEffects.enabled = true;
        pom1::log().info("UI", "ui.settings migrated to v1 — CRT effects reset "
                               "to the 1.9.4 defaults (on, barrel 0.025)");
    }

    uiHiDpiAuto_ = (hidpiAuto != 0);
    // Pick the zoom BEFORE the theme apply — applyUiTheme() bakes it into the
    // style, and re-applying is a full style rebuild.
    if (uiScale < 0.0f && !uiHiDpiAuto_ && hidpiScale > 0.0f)
        uiScale = hidpiScale;              // pre-1.9.5 manual font scale
    if (uiScale > 0.0f)
        uiScale_ = std::clamp(uiScale, kUiScaleMin, kUiScaleMax);
    applyUiTheme(theme);
}

void MainWindow_ImGui::saveUiSettings()
{
    std::error_code ec;
    std::filesystem::create_directories("ini", ec);
    std::ofstream f("ini/ui.settings");
    if (!f) return;
    // Generation marker — loadUiSettings() migrates anything older (see there).
    f << "settings_version=1\n"
      << "theme=" << uiTheme_ << '\n'
      << "hidpi_auto=" << (uiHiDpiAuto_ ? 1 : 0) << '\n'
      << "ui_scale=" << uiScale_ << '\n'
      << "idle_throttle=" << (uiIdleThrottle_ ? 1 : 0) << '\n'
      << "native_dialogs=" << (pom1::NativeFileDialog::isEnabled() ? 1 : 0) << '\n'
      << "debug_watch=" << debugPanels.watchText() << '\n';
    if (injectedAudio_)
        f << "audio_muted=" << (injectedAudio_->masterMuted() ? 1 : 0) << '\n'
          << "audio_volume=" << injectedAudio_->masterVolume() << '\n';
    // Universal CRT effect stack — master toggle + shader knob set.
    const pom1::CrtParams& c = crtEffects.params;
    f << "crt_enabled="     << (crtEffects.enabled ? 1 : 0) << '\n'
      << "crt_brightness="  << c.brightness         << '\n'
      << "crt_contrast="    << c.contrast           << '\n'
      << "crt_saturation="  << c.saturation         << '\n'
      << "crt_hue="         << c.hue                << '\n'
      << "crt_sharpness="   << c.sharpness          << '\n'
      << "crt_persistence=" << c.persistence        << '\n'
      << "crt_scanlines="   << c.scanlines          << '\n'
      << "crt_barrel="      << c.barrel             << '\n'
      << "crt_shadowmask="  << static_cast<int>(c.shadowMask) << '\n'
      << "crt_maskstrength="<< c.shadowMaskStrength << '\n'
      << "crt_lumgain="     << c.luminanceGain      << '\n'
      << "crt_centerlight=" << c.centerLighting     << '\n'
      << "crt_gamma="       << c.phosphorGamma      << '\n';
    f.close();
    syncIniToIdbfs();
}

// ---------------------------------------------------------------------------
// Startup profile preference — ini/startup. Written by the Profile Chooser's
// "always start with this profile" checkbox (or the Settings menu toggle);
// read by render()'s boot gate. CLI --preset always wins over it.
// ---------------------------------------------------------------------------
bool MainWindow_ImGui::readStartupPreset(int& presetIndex)
{
    std::ifstream f("ini/startup");
    if (!f) return false;
    std::string line;
    int autoStart = 0, preset = -1;
    while (std::getline(f, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        try {
            if      (key == "auto")   autoStart = std::stoi(val);
            else if (key == "preset") preset    = std::stoi(val);
        } catch (...) { /* ignore malformed line */ }
    }
    if (autoStart != 1 || preset < 0 || preset >= kMachinePresetCount)
        return false;
    presetIndex = preset;
    return true;
}

void MainWindow_ImGui::writeStartupPreset(int presetIndex)
{
    std::error_code ec;
    if (presetIndex < 0) {
        std::filesystem::remove("ini/startup", ec);
    } else {
        std::filesystem::create_directories("ini", ec);
        std::ofstream f("ini/startup");
        if (f) f << "auto=1\npreset=" << presetIndex << '\n';
    }
    syncIniToIdbfs();
}

// True when ini/startup carries the explicit "show the profile chooser at
// startup" opt-in (chooser=1). Kept separate from readStartupPreset because
// the chooser request and an auto-boot preset are mutually exclusive states of
// the same file, and the default (no file) is neither — it boots Fantasy.
bool MainWindow_ImGui::startupShowsChooser()
{
    std::ifstream f("ini/startup");
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (line.substr(0, eq) == "chooser") {
            try { return std::stoi(line.substr(eq + 1)) == 1; }
            catch (...) { return false; }
        }
    }
    return false;
}

void MainWindow_ImGui::writeStartupChooser(bool showChooser)
{
    std::error_code ec;
    if (!showChooser) {
        std::filesystem::remove("ini/startup", ec);   // → default (Fantasy)
    } else {
        std::filesystem::create_directories("ini", ec);
        std::ofstream f("ini/startup");
        if (f) f << "chooser=1\n";
    }
    syncIniToIdbfs();
}

// ---------------------------------------------------------------------------
// OS-level fullscreen (Settings ▸ Fullscreen and CLI --fullscreen).
//
// Kept in one place because the two entry points must agree on the windowed
// rect bookkeeping: glfwSetWindowMonitor() forgets it, so leaving fullscreen
// needs the position/size captured on the way in.
// ---------------------------------------------------------------------------
void MainWindow_ImGui::setOsFullscreen(bool on)
{
#if POM1_IS_WASM
    (void)on;   // browser fullscreen goes through the Emscripten API instead
#else
    if (!window) return;
    if (on) {
        GLFWmonitor* monitor = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = monitor ? glfwGetVideoMode(monitor) : nullptr;
        if (!monitor || !mode) return;   // headless X / no monitor: stay windowed
        if (glfwGetWindowMonitor(window) == nullptr) {
            glfwGetWindowPos(window, &windowedPosX, &windowedPosY);
            glfwGetWindowSize(window, &windowedWidth, &windowedHeight);
        }
        glfwSetWindowMonitor(window, monitor, 0, 0,
                             mode->width, mode->height, mode->refreshRate);
    } else {
        glfwSetWindowMonitor(window, nullptr, windowedPosX, windowedPosY,
                             windowedWidth, windowedHeight, 0);
    }
    fullscreen = on;
#endif
}

// ---------------------------------------------------------------------------
// UI keyboard-navigation mode (F10). While ON, ImGui owns the keyboard
// (Tab / arrows / Space / Enter navigate the UI) and the Apple-1 receives
// nothing; F10 toggles back. The status bar shows "UI NAV" while active.
// ---------------------------------------------------------------------------
void MainWindow_ImGui::setUiNavMode(bool on)
{
    uiNavMode_ = on;
    ImGuiIO& io = ImGui::GetIO();
    if (on)
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    else
        io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
    setStatusMessage(on
        ? "UI keyboard navigation ON (F10 to return keys to the Apple-1)"
        : "Keyboard back to the Apple-1", 3.0f);
}

// ── Settings > Layouts: "Previous layout" and the personal ones ─────────────
// What a layout is, its file and its name are UserLayouts.h (pure, tested);
// this is the ImGui half: capture, the between-frames load, the menu.

namespace {
const std::string kLayoutsDir = "ini/layouts";
}

void MainWindow_ImGui::keepPreviousLayout()
{
    pom1::userlayouts::Snapshot now;
    ensureWindowSettingsHandler();                      // so the text says which windows are open
    std::size_t size = 0;
    const char* text = ImGui::SaveIniSettingsToMemory(&size);
    now.ini.assign(text, size);
#if !POM1_IS_WASM
    if (window && !osWindowIsFullscreen()) glfwGetWindowSize(window, &now.w, &now.h);   // never a fullscreen size
#endif
    if (layoutName_[0]) now.name = layoutName_;         // "Save current": the same capture, under a name
    std::string error, slug;
    const bool kept = layoutName_[0] ? pom1::userlayouts::save(kLayoutsDir, now, slug, error)
                                     : pom1::userlayouts::keepPrevious(kLayoutsDir, now, error);
    if (!kept) setStatusMessage("Layout: " + error, 5.0f);
    else if (layoutName_[0]) setStatusMessage("Layout saved: " + pom1::userlayouts::cleanName(layoutName_), 3.0f);
    layoutName_[0] = '\0';
}

void MainWindow_ImGui::applyUserLayout(const std::string& slug)
{
    // Read it NOW (a file that does not decode changes nothing), keep what is
    // on screen as the previous arrangement, and load between two frames.
    pom1::userlayouts::Snapshot incoming;
    std::string error;
    if (!pom1::userlayouts::load(kLayoutsDir, slug, incoming, error)) { setStatusMessage("Layout: " + error, 5.0f); return; }
    const std::string staged = kLayoutsDir + "/_incoming.tmp";
    const std::string text = pom1::userlayouts::encode(incoming);
    if (!pom1::writeFileAtomic(staged, text.data(), text.size(), error)) { setStatusMessage("Layout: " + error, 5.0f); return; }
    keepPreviousLayout();                               // may overwrite the very file `slug` named
    deferredUserLayout_ = staged;
    setStatusMessage("Layout: " + incoming.name, 3.0f);
}

void MainWindow_ImGui::loadDeferredUserLayout()
{
    if (deferredUserLayout_.empty()) return;
    std::vector<uint8_t> bytes;
    pom1::userlayouts::Snapshot s;
    std::string error;
    const bool read = pom1::readFileBounded(deferredUserLayout_, pom1::userlayouts::kMaxBytes, "window layout", bytes, error) &&
                      pom1::userlayouts::decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), s, error);
    std::error_code ec;
    std::filesystem::remove(pom1::fsPath(deferredUserLayout_), ec);
    deferredUserLayout_.clear();
    if (!read) return;
    ImGui::ClearIniSettings();                          // as a preset switch does (loadIncomingLayout)
    ensureWindowSettingsHandler();
    const std::string ini = pom1::layout::dropDanglingDockIds(s.ini);
    ImGui::LoadIniSettingsFromMemory(ini.data(), ini.size());
#if !POM1_IS_WASM
    // The size it was made at — unless this session fills the screen: fullscreen
    // and maximized belong to the session, never to a layout.
    if (window && s.w > 0 && !osWindowIsFullscreen() && !glfwGetWindowAttrib(window, GLFW_MAXIMIZED))
        glfwSetWindowSize(window, s.w, s.h);
#endif
}

void MainWindow_ImGui::drawLayoutsMenu()
{
    const bool open = ImGui::BeginMenu("Layouts");
    if (pom1::uiprobe::enabled()) {
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        pom1::uiprobe::setf("layouts.menu", "%.1f,%.1f,%.1f,%.1f", a.x, a.y, b.x, b.y);
        pom1::uiprobe::setf("layouts.menuDrawn", "%d", ImGui::GetFrameCount());   // the Settings menu is open NOW
    }
    if (!open) return;
    const auto mark = [](const std::string& key) {
        if (!pom1::uiprobe::enabled()) return;
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        pom1::uiprobe::setf(key, "%.1f,%.1f,%.1f,%.1f", a.x, a.y, b.x, b.y);
    };
    if (ImGui::MenuItem("Previous layout", nullptr, false, pom1::userlayouts::hasPrevious(kLayoutsDir)))
        applyUserLayout(std::string(pom1::userlayouts::kPrevious));
    mark("layouts.Previous");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("The arrangement you had before the last layout you applied\nor the last Reset. Choosing it again flips back.");
    ImGui::Separator();
    ImGui::SetNextItemWidth(pom1::mainwindow::detail::uiPx(180.0f));
    const bool entered = ImGui::InputTextWithHint("##layoutname", "name", layoutName_, sizeof layoutName_,
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
    mark("layouts.name");
    ImGui::SameLine();
    if ((ImGui::Button("Save current") || entered) && layoutName_[0]) keepPreviousLayout();   // under layoutName_
    mark("layouts.Save");
    const std::vector<pom1::userlayouts::Entry> all = pom1::userlayouts::list(kLayoutsDir);
    pom1::uiprobe::setf("layouts.count", "%zu", all.size());
    if (!all.empty()) ImGui::Separator();
    for (const pom1::userlayouts::Entry& e : all) {
        ImGui::PushID(e.slug.c_str());
        // The button FIRST: a menu entry spans the rest of its row, and one
        // drawn before the button lay over it and took its click.
        if (ImGui::SmallButton("forget")) pom1::userlayouts::remove(kLayoutsDir, e.slug);
        mark("layouts.forget." + e.slug);
        ImGui::SameLine();
        if (ImGui::MenuItem(e.name.c_str())) applyUserLayout(e.slug);
        mark("layouts.apply." + e.slug);
        ImGui::PopID();
    }
    ImGui::EndMenu();
}
