#include "MainWindow_ImGui.h"
#include "BugReport.h"
#include "UiProbe.h"
#include "PresetFile.h"
#include "PomVersion.h"   // POM1_VERSION_STRING (generated from VERSION)
#include "DebugEditDecisions.h"
#include "MainWindow_Internal.h"
#if POM1_DEVTOOLS
#include "Pom1BenchHost.h"   // complete types for std::unique_ptr members (dtor)
#include "CodeBench.h"
#endif
#include "CliDispatcher.h"
#include "PomRenderer.h"
#include "WiFiModem.h"
#include "TerminalCard.h"
#include "POM1Build.h"
#include "MacNativeFullscreen.h"
#include "LayoutDecisions.h"  // fullscreen / layout arbitration, pure
#include "Disassembler6502.h"
#include "Logger.h"
#include "imgui.h"
#include "third_party/stb/stb_image_write.h"   // decl only; impl lives in main_imgui.cpp

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>

// ImGuiWindow / GetCurrentContext() — live window extent for the WASM canvas;
// ScaleWindowsInViewport + ImGuiViewportP for the interface-zoom rescale.
#include "imgui_internal.h"

#if POM1_IS_WASM
#include <emscripten.h>
#include <emscripten/html5.h>
#endif

namespace {

// Layout constants and helpers (drawing toolbar, monitor tint, viewport
// fitting, vertical chrome) live in MainWindow_Layout.cpp under
// pom1::mainwindow::detail. The using-directive below makes them callable
// unqualified from the renderXxx methods further down in this TU.
using namespace pom1::mainwindow::detail;

// MachineConfig / kMachinePresets / kMachinePresetCount moved to
// MainWindow_Presets.cpp. They remain accessible via the using-directive
// above (pom1::mainwindow::detail) to keep the menu/toolbar code unchanged.

} // namespace

// Single source of truth: keyboard shortcuts with display labels
// Entries with action=nullptr are handled specially in handleGlfwKey

MainWindow_ImGui::MainWindow_ImGui(pom1::IAudioService* audio)
    : injectedAudio_(audio)
{
    createPom1();
    // Default ROMs (overridden on first frame by the default preset)
    loadedRoms.push_back({"Integer BASIC", 0xE000, 0xEFFF});
    loadedRoms.push_back({"Woz Monitor", 0xFF00, 0xFFFF});
    setStatusMessage("Ready", 0.0f);
}

void MainWindow_ImGui::evictMemoryMapRegionsForJukeBox()
{
    // STATIC constexpr, not plain constexpr: a captureless lambda may only use
    // an enclosing local if it does not have to capture it, and MSVC does not
    // grant that for a function-scope constexpr here — it fails with C3493
    // ("cannot be implicitly captured because no default capture mode has been
    // specified") while GCC and Clang accept the same code. Static storage
    // removes the question entirely and keeps the lambda captureless.
    static constexpr uint16_t kWinLo = 0x4000;
    static constexpr uint16_t kWinHi = 0xBFFF;
    auto overlaps = [](uint16_t s, uint16_t e) {
        return s <= kWinHi && e >= kWinLo;
    };
    loadedRoms.erase(
        std::remove_if(loadedRoms.begin(), loadedRoms.end(),
            [&](const LoadedRegion& r) { return overlaps(r.start, r.end); }),
        loadedRoms.end());
    loadedPrograms.erase(
        std::remove_if(loadedPrograms.begin(), loadedPrograms.end(),
            [&](const LoadedRegion& r) { return overlaps(r.start, r.end); }),
        loadedPrograms.end());
}

MainWindow_ImGui::~MainWindow_ImGui()
{
    // --save-tape: flush the deck's capture BEFORE destroyPom1 tears the
    // emulation controller down — saveTape touches the cassette through
    // the EmulationController mutex, which the destroyed EmulationController
    // no longer guards.
    if (!saveTapePath.empty() && emulation) {
        std::string err;
        if (emulation->saveTape(saveTapePath, err, saveTapeProfile))
            pom1::log().info("POM1", "Saved cassette capture to " + saveTapePath);
        else
            pom1::log().error("POM1", "Failed to save cassette capture to '" + saveTapePath + "': " + err);
    }
    if (emulation && uiSnapshot.movieState == 1) saveMovieTake();   // quitting must not lose a take
    destroyPom1();
}

void MainWindow_ImGui::createPom1()
{
    screen = std::make_unique<Screen_ImGui>();
    screen->setCrtEffects(&crtEffects);   // opt-in shader CRT (inert until enabled)
    emulation = std::make_unique<EmulationController>(screen.get(), /*initializeAudioHardware=*/true,
                                                     injectedAudio_);
    memoryViewer = makeMemoryViewer(1);
#if POM1_DEVTOOLS
    // Portable HGR Paint editor (hgrpaint/) driven by its POM1 host: pokes →
    // EmulationController, canvas render → GEN2 GraphicsCard, files → controller +
    // stb_image_write. See hgrpaint/IHgrPaintHost.h.
    // &window is the slot main_imgui.cpp fills in after window creation; the
    // hosts dereference it lazily at file-pick time to parent the native dialog.
    hgrPaintHost = std::make_unique<Pom1HgrPaintHost>(emulation.get(), &window);
    hgrPaintEditor = std::make_unique<hgrpaint::HgrPaintEditor>(hgrPaintHost.get());
    // Sprite editor shares the HGR paint host (same IHgrPaintHost seam).
    hgrSpriteEditor = std::make_unique<hgrsprite::HgrSpriteEditor>(hgrPaintHost.get());
    tmsPaintHost = std::make_unique<Pom1TmsPaintHost>(emulation.get(), &window);
    tmsPaintEditor = std::make_unique<tmspaint::TmsPaintEditor>(tmsPaintHost.get());
    // Sprite editor shares the TMS paint host (same ITmsPaintHost seam).
    tmsSpriteEditor = std::make_unique<tmssprite::TmsSpriteEditor>(tmsPaintHost.get());
    // Audio editors: beeper SFX (preview via the ACI cassette pulse path) + SID
    // tracker (preview by poking the live SID chip). Same host + window-slot shape.
    sfxHost = std::make_unique<Pom1SfxHost>(emulation.get(), &window);
    sfxEditor = std::make_unique<sfxbeep::SfxEditor>(sfxHost.get());
    sidHost = std::make_unique<Pom1SidHost>(emulation.get(), &window);
    sidTrackerEditor = std::make_unique<sidtrack::SidTrackerEditor>(sidHost.get());
#endif
    // Republie cpuRunning=true (le constructeur publie une fois avant runRequested.store(true)).
    emulation->startCpu();
    emulation->copySnapshot(uiSnapshot);

    // Démarrer le CPU automatiquement pour que le Woz Monitor fonctionne
    cpuRunning = true;
    stepMode = false;
    
    setStatusMessage("System initialized - WOZ Monitor loaded at 0xFF00 - CPU started", 3.0f);
}

void MainWindow_ImGui::destroyPom1()
{
    // Les unique_ptr se détruisent automatiquement. Hand every texture back
    // to the renderer — destroyTexture is null-safe on both backends so
    // double-shutdown (releaseGLResources then ~MainWindow_ImGui) is OK.
    auto* r = pom1::renderer();
    auto drop = [&](pom1::Texture*& t) {
        if (t && r) r->destroyTexture(t);
        t = nullptr;
    };
    drop(tms9918Texture);
    drop(graphicsCardTexture);
    drop(gt6144Texture);
    drop(aboutPhotoTexture);
    aboutPhotoWidth = aboutPhotoHeight = 0;
    aboutPhotoLoadTried = false;
    drop(apple50LogoTexture);
    apple50LogoWidth = apple50LogoHeight = 0;
    apple50LogoLoadTried = false;
    drop(appIconTexture);
    appIconWidth = appIconHeight = 0;
    appIconLoadTried = false;
    imageToApple1.releaseTextures();
    // Table-driven photo windows: one loop covers all eight. The previous
    // hand-written list silently omitted three of them (Copson, Happy Woz,
    // P-LAB TMS9918), leaking those textures on every renderer teardown.
    for (PhotoWindowState& ps : photoState_) {
        drop(ps.tex);
        ps.width = ps.height = 0;
        ps.loadTried = false;
    }
    drop(pr40MechPhotoTexture);
    pr40MechPhotoWidth = pr40MechPhotoHeight = 0;
    pr40MechPhotoLoadTried = false;
    drop(keyboardPhotoTexture);
    keyboardPhotoWidth = keyboardPhotoHeight = 0;
    keyboardPhotoLoadTried = false;
}

// Open (or amend) the pending card-configuration transaction. See the header
// for why every write to stagedCardConfiguration has to come through here.
void MainWindow_ImGui::setCardPlugged(pom1::CardId card, bool plugged)
{
    emulation->setCardEnabled(card, plugged);
    emulation->copySnapshot(uiSnapshot);
}

void MainWindow_ImGui::plugGen2(bool attached)
{
    emulation->setHgrFramebufferAttached(attached);
    emulation->copySnapshot(uiSnapshot);
}

pom1::CardConfigurationRequest& MainWindow_ImGui::stageCardConfiguration()
{
    // Board options ride the seed too: planConfiguration() re-configures every
    // target card, so an amend carrying a stale jumper would silently revert a
    // jumper the user set through the Hardware menu since the last commit.
    pom1::MachineTopologySeed live;
    live.cards           = emulation->getEnabledCards();
    live.jukeBoxJumper   = emulation->getJukeBoxJumper();
    live.jukeBoxChipMode = emulation->getJukeBoxChipMode();
    live.codeTankJumper  = emulation->getCodeTankJumper();
    return stagedCardConfiguration.stage(live);
}

// Commit the preset/CLI hardware intent synchronously. Safe on repeat: the
// request is cleared after the transaction, and a drain with nothing staged
// is a genuine no-op rather than a request for the empty machine.
//
// That distinction is load-bearing. CardConfigurationRequest::cards is an
// ABSOLUTE target set: MachineCoordinator detaches everything the request does
// not name. The load paths and the DevBench call this up front to flush a
// preset's plugs before starting the CPU, and applyMachineConfig() has usually
// drained already — so an unguarded repeat applied the empty topology and
// unplugged every card. That is what silently broke BBS auto-dial: loading
// software/NET/bbs.*.txt swept the Wi-Fi modem off the bus microseconds before
// the program at $0280 started writing to the ACIA at $B000.
void MainWindow_ImGui::applyPendingCardConfiguration()
{
    if (!stagedCardConfiguration.pending()) return;
    const bool runCassettePreload = stagedCassetteAudioActive;
    if (stagedCardConfiguration.request().cards.contains(pom1::CardId::JukeBox))
        evictMemoryMapRegionsForJukeBox();

    // Attach the complete topology before activating producers or loading a
    // tape. In particular, loadTape() inspects the ACI attachment to choose
    // pulse/program mode versus raw audio-stream mode.
    const pom1::CardConfigurationResult topologyResult =
        emulation->applyCardConfiguration(stagedCardConfiguration.request());
    if (!topologyResult) {
        pom1::log().error("POM1", "rejected deferred card topology: " +
                         topologyResult.message);
        loadedRoms.clear();
        setStatusMessage(topologyResult.message, 5.0f);
    }
    // Cassette source activation is part of the controller transaction. The
    // staged flag below now gates only the optional tape preload.

    // Preload the cassette AFTER the ACI plug-in above, not before.
    // loadTape() checks CassetteDevice::aciActive to pick the pulse path
    // (ACI plugged → program tape) vs the audio-stream path (ACI unplugged
    // → raw playback). Running this before the deferred ACI enable would
    // lock every preload into audio-stream mode regardless of preset. No
    // Cassette preload: preset-specific tape only (POM1 Fantasy → WOZ_talk,
    // Integer-BASIC presets → BASIC.aci) or an explicit CLI --tape auto-play.
    // Other presets leave the deck alone on switch.
    std::string preloadTapePath;
    bool preloadTapeAutoPlay = false;
    bool preloadTapeForceProgramMode = false;
    if (runCassettePreload && initialTapeAutoPlay && !initialTapePath.empty()) {
        preloadTapePath = initialTapePath;
        preloadTapeAutoPlay = true;
    } else if (runCassettePreload && !stagedPresetTapePath.empty()) {
        preloadTapePath = stagedPresetTapePath;
        preloadTapeAutoPlay = stagedPresetTapeAutoPlay;
        preloadTapeForceProgramMode = stagedPresetTapeForceProgramMode;
    }

    if (topologyResult && runCassettePreload && !preloadTapePath.empty()) {
        std::string err;
        const bool ok = preloadTapeForceProgramMode
            ? emulation->loadProgramTape(preloadTapePath, err)
            : emulation->loadTape(preloadTapePath, err);
        if (ok) {
            if (preloadTapeAutoPlay) emulation->playTape();
            pom1::log().debug("POM1",
                std::string("Preloaded cassette: ") + preloadTapePath);
        } else {
            pom1::log().error("POM1",
                std::string("Failed to preload cassette '") +
                preloadTapePath + "': " + err);
        }
    }
    stagedCardConfiguration.clear();
    stagedCassetteAudioActive = false;
    stagedPresetTapePath.clear();
    stagedPresetTapeForceProgramMode = false;
    stagedPresetTapeAutoPlay = false;

    // CLI phase-C: run deferred verbs right after the preset's cards are
    // fully plugged. Gated on the one-shot flag so a later
    // later preset transaction does not
    // re-execute the CLI batch.
    if (!deferredCliActionsConsumed) {
        deferredCliActionsConsumed = true;
        if (!deferredCliActions.empty()) {
            pom1::runDeferredActions(deferredCliActions, *emulation);
            deferredCliActions.clear();
        }
    }
}

void MainWindow_ImGui::applyBootConfig(int presetIndex)
{
    // Apply the chosen preset now that ImGui is ready, then layer the CLI
    // overrides on top. applyMachineConfig handles the GLFW OS-window resize
    // itself (restoring the layout's main-window line or a layout-derived default).
    // Called from the boot gate (explicit --preset) or the profile chooser.
    composingBootConfiguration = true;
    applyMachineConfig(presetIndex);
    composingBootConfiguration = false;
    applyBootCliOverrides();
    applyPendingCardConfiguration();
}

void MainWindow_ImGui::applyBootCliOverrides()
{
    auto queueCard = [this](pom1::CardId card, bool enabled) {
        if (enabled) stageCardConfiguration().cards.add(card);
        else stageCardConfiguration().cards.remove(card);
    };
    // The P-LAB Terminal Card stays UNPLUGGED at startup regardless of the
    if (terminalCardOverride) {
        queueCard(pom1::CardId::TerminalCard, true);
        emulation->setCardEnabled(pom1::CardId::TerminalCard, true);
    } else {
        queueCard(pom1::CardId::TerminalCard, false);
        showTerminalCard = false;
        emulation->setCardEnabled(pom1::CardId::TerminalCard, false);
    }
    if (telemetryPortOverride > 0 || !telemetryLogPath.empty()) {
        if (telemetryPortOverride > 0)
            emulation->setTelemetryListenPort(static_cast<uint16_t>(telemetryPortOverride));
        if (!telemetryLogPath.empty())
            emulation->setTelemetryLogFile(telemetryLogPath);
        emulation->setTelemetryEnabled(true);
    }
    // CLI --enable / --disable rewrites the deferred request. Also update the UI-facing bool so the
    // toolbar chip and menu checkmark match the override before the
    // plug actually fires. Applied after applyMachineConfig + the
    // --terminal override so explicit --disable terminal can still
    // override --terminal when both are set.
    for (const auto& o : cardOverrides) {
        switch (o.card) {
            case pom1::CliCard::Aci:
                queueCard(pom1::CardId::Aci, o.enable);
                // The extended page ships plugged wherever the ACI is, and
                // Memory cascades it off with the card. Overrides are applied
                // in command-line order, so a later `--disable xaci` still
                // wins and leaves a stock Woz ACI.
                queueCard(pom1::CardId::ExtendedAci, o.enable);
                break;
            case pom1::CliCard::Sid:
                queueCard(pom1::CardId::Sid, o.enable);
                if (o.enable) queueCard(pom1::CardId::SidSpecialEdition, false);
                break;
            case pom1::CliCard::SidSE:
                queueCard(pom1::CardId::SidSpecialEdition, o.enable);
                if (o.enable) { queueCard(pom1::CardId::Sid, false);
                                queueCard(pom1::CardId::Tms9918, false);
                                // SID-SE unplugs TMS9918, which yanks its CodeTank
                                // daughterboard — mirror the Tms9918-disable case
                                // below and the Hardware-menu SID-SE path.
                                queueCard(pom1::CardId::CodeTank, false); }
                break;
            case pom1::CliCard::MicroSD:
                queueCard(pom1::CardId::MicroSD, o.enable);
                // microSD ($6000-$7FFF Applesoft Lite EEPROM) is mutually
                // exclusive with the CodeTank ROM window — mirror Memory.
                if (o.enable) { queueCard(pom1::CardId::CodeTank, false); }
                break;
            case pom1::CliCard::Tms9918:
                queueCard(pom1::CardId::Tms9918, o.enable);
                if (o.enable) queueCard(pom1::CardId::SidSpecialEdition, false);
                // CodeTank is a daughterboard of the TMS9918 — yanking the
                // host yanks the daughterboard with it.
                if (!o.enable) { queueCard(pom1::CardId::CodeTank, false); }
                break;
            case pom1::CliCard::A1IoRtc:
                queueCard(pom1::CardId::A1IoRtc, o.enable); break;
            case pom1::CliCard::Hgr:
                emulation->setHgrFramebufferAttached(o.enable);
                break;   // passive; no pending flag
            case pom1::CliCard::Cffa1:
                queueCard(pom1::CardId::Cffa1, o.enable); break;
            case pom1::CliCard::Krusader: {
                // Krusader is a ROM image, not a peripheral. Loading it
                // is supported (reloadKrusader); unloading would require
                // a hard reset to clear the ROM window — skipped, the
                // user should pick a preset that doesn't include it.
                if (o.enable) {
                    std::string err;
                    if (emulation->reloadKrusader(err))
                        loadedRoms.push_back({"Krusader", 0xE000, 0xFFFF});
                } else {
                    pom1::log().warn("CLI",
                        "--disable krusader: ROM unload not supported — pick a "
                        "preset without Krusader instead.");
                }
                break;
            }
            case pom1::CliCard::WifiModem:
                queueCard(pom1::CardId::WifiModem, o.enable); break;
            case pom1::CliCard::TerminalCard:
#if !POM1_IS_WASM
                queueCard(pom1::CardId::TerminalCard, o.enable);
                if (!o.enable) emulation->setCardEnabled(pom1::CardId::TerminalCard, false);
#endif
                break;
            case pom1::CliCard::JukeBox:
                queueCard(pom1::CardId::JukeBox, o.enable);
                if (o.enable) { queueCard(pom1::CardId::CodeTank, false); }
                break;
            case pom1::CliCard::CodeTank:
                queueCard(pom1::CardId::CodeTank, o.enable);
                if (o.enable) {
                    queueCard(pom1::CardId::JukeBox, false);
                    // microSD's Applesoft Lite EEPROM ($6000-$7FFF) sits
                    // inside the CodeTank window — evict it, and the IEC
                    // add-on riding on its VIA with it.
                    queueCard(pom1::CardId::MicroSD, false);
                    queueCard(pom1::CardId::Iec, false);
                    // CodeTank is a daughterboard of the TMS9918 — schedule
                    // the host so the configuration transaction plugs it first
                    // (TMS9918 is finalized before CodeTank in that order).
                    queueCard(pom1::CardId::Tms9918, true);
                    queueCard(pom1::CardId::SidSpecialEdition, false);
                }
                break;
            case pom1::CliCard::Pr40:
                queueCard(pom1::CardId::Pr40, o.enable);
                if (!o.enable) emulation->setCardEnabled(pom1::CardId::Pr40, false);
                break;
            case pom1::CliCard::GT6144:
                queueCard(pom1::CardId::Gt6144, o.enable);
                if (!o.enable) emulation->setCardEnabled(pom1::CardId::Gt6144, false);
                break;
            case pom1::CliCard::ExtendedAci:
                queueCard(pom1::CardId::ExtendedAci, o.enable);
                // Daughterboard rule: the extended page rides the ACI's PROM
                // socket, so --enable xaci implies --enable aci.
                if (o.enable) queueCard(pom1::CardId::Aci, true);
                else emulation->setCardEnabled(pom1::CardId::ExtendedAci, false);
                break;
            case pom1::CliCard::IEC:
                queueCard(pom1::CardId::Iec, o.enable);
                if (o.enable) {
                    queueCard(pom1::CardId::MicroSD, true);
                }
                break;
        }
    }
    if (sidChipOverride) {
        // Applied directly: libresidfp accepts a chip-model swap at any
        // time and will replay the last register state onto the new chip.
        emulation->setSIDChipModel(*sidChipOverride);
    }
    if (jukeBoxJumperOverride) {
        jukeBoxJumper        = *jukeBoxJumperOverride;
        stageCardConfiguration().jukeBoxJumper = *jukeBoxJumperOverride;
    }
    if (jukeBoxChipModeOverride) {
        jukeBoxChipMode        = *jukeBoxChipModeOverride;
        stageCardConfiguration().jukeBoxChipMode = *jukeBoxChipModeOverride;
    }
    if (codeTankJumperOverride) {
        codeTankJumper        = *codeTankJumperOverride;
        stageCardConfiguration().codeTankJumper = *codeTankJumperOverride;
    }
    if (!codeTankRomPathOverride.empty()) {
        stageCardConfiguration().codeTankRomPath = codeTankRomPathOverride;
        codeTankRomPathOverride.clear();
    }
    if (siliconStrictModeOverride) {
        // Override the preset default (set by applyMachineConfig from
        // !fantasyPreset). Applied directly: the flag has no plug rail.
        const bool v = *siliconStrictModeOverride;
        emulation->setSiliconStrictMode(v);
        siliconStrictModeEnabled = v;
        emulation->setCpuDecimalBugNMOS(v);
        cpuDecimalBugEnabled = v;
    }
    if (dramRefreshOverride) {
        // --dram-refresh / --no-dram-refresh: override the preset default
        // (applyMachineConfig sets dramRefreshEnabled = !fantasyPreset).
        // Mirror the headless path so the flag works in GUI mode too.
        const bool v = *dramRefreshOverride;
        emulation->setDramRefreshEnabled(v);
        dramRefreshEnabled = v;
    }
    if (displayFieldSyncOverride) {
        // --display-field-sync: no preset ever arms this one, so the flag is
        // the only way in besides the Silicon Strict inspector's checkbox.
        const bool v = *displayFieldSyncOverride;
        emulation->setDisplayFieldSync(v);
        displayFieldSyncEnabled = v;
    }
    if (initialExecutionSpeed) {
        executionSpeed = *initialExecutionSpeed;
        emulation->setExecutionSpeedCyclesPerFrame(executionSpeed);
    }
    if (cpuMaxSpeedOnBoot) {
        executionSpeed = 1000000;
        emulation->setExecutionSpeedCyclesPerFrame(executionSpeed);
    }
    // --tape preload is done later, inside the deferred-card-enable
    // handler, so that setACIEnabled(true) has actually flipped
    // CassetteDevice::aciActive before loadTape() decides between
    // pulse mode and audio-stream mode. See that block for details.

    // --tape preload is done later, inside the deferred-card-enable handler,
    // so that setACIEnabled(true) has actually flipped CassetteDevice::aciActive
    // before loadTape() decides between pulse mode and audio-stream mode.
}

bool MainWindow_ImGui::wantsContinuousRender() const
{
    if (!uiIdleThrottle_) return true;            // feature disabled → always 60 Hz
    if (!uiSettingsLoaded_) return true;          // first frames — settings not read yet
    // The fullscreen re-expand settles on DisplaySize standing still, so it
    // needs frames to observe. At the 5 Hz idle floor an AppKit transition
    // would resolve in seconds instead of milliseconds — and the pre-expand
    // frames show the screen window at its windowed size.
    if (fullscreenExpand_.pending()) return true;
    if (statusTimer > 0.0f) return true;          // status-bar message fading
    if (debugPanels.heatmapLive()) return true;   // the Memory Heatmap fades with emulated time
    if (screen && screen->hasPendingOutput()) return true;   // Apple-1 printing / boot
    // Card framebuffers: real change detection (GEN2 render() diff, TMS/GT
    // upload dirty-gate) stamps lastCardFbChangeTime. Full rate holds for a
    // grace period after the last actual pixel change — a game on a static
    // title screen idles; the ~5 Hz floor keeps running the detection, so a
    // resuming animation restores full rate within one idle tick (≤200 ms).
    if (ImGui::GetTime() - lastCardFbChangeTime < 2.0) return true;
    // NOTE: the CRT shader being enabled is deliberately NOT a continuous-
    // render condition (it is ON by default — it would disable the idle
    // throttle entirely). The only motion it owns is the phosphor-persistence
    // trail, which finishes fading at the idle floor (~5 frames ≈ 1 s) after
    // the screen goes static; active content is already covered by the
    // pending-output / card-window conditions above.
    return false;
}

void MainWindow_ImGui::armFullscreenScreenExpand()
{
    // Seed the settle baseline with the size we can see right now. Every caller
    // runs inside a frame, but guard anyway: applyMachineConfig/loadPresetLayout
    // are also reachable from the headless CLI paths, where there is no context.
    const ImVec2 ds =
        ImGui::GetCurrentContext() ? ImGui::GetIO().DisplaySize : ImVec2(0.0f, 0.0f);
    fullscreenExpand_.arm(ds.x, ds.y);
}

bool MainWindow_ImGui::osWindowIsFullscreen() const
{
    if (fullscreen) return true;          // POM1's own toggle (also the WASM path)
#if !POM1_IS_WASM
    if (!window) return false;
    // A glfwSetWindowMonitor() fullscreen entered by any other route, then
    // AppKit's fullscreen space — invisible to GLFW, so it needs the Cocoa seam.
    if (glfwGetWindowMonitor(window) != nullptr) return true;
    if (pom1::macWindowIsNativeFullscreen(window)) return true;
#endif
    return false;
}

// ---------------------------------------------------------------------------
// Registry-driven window dispatch.
//
// One loop replacing 51 hand-written `if (showX) renderX();` lines. The three
// conditions it applies are exactly what those lines said, now as data:
//
//   gate        — the card must be plugged (Juke-Box plugged && showJukeBox).
//                 Separate from `show` on purpose: closing a panel must not
//                 unplug its card, and unplugging must not forget the panel
//                 was open, so the two flags cannot be merged.
//   desktopOnly — the old `#if !POM1_IS_WASM` around a call site. Compiled out
//                 rather than tested at runtime, as before.
//   render      — nullptr for the windows drawn by a bespoke block in render()
//                 (they need geometry from DisplaySize, a card auto-plugged on
//                 open, or an else-branch on close).
//
// Submission order is now registry order rather than the old hand-written
// sequence. That is safe: Dear ImGui derives z-order from its focus list, not
// from the order Begin() is called in, and each bespoke block keeps its own
// SetNextWindowSize/applyPendingLayout immediately before its Begin(). The one
// ordering rule that IS load-bearing — renderDockSpace() before the first
// dockable Begin() — is unaffected: it runs at the top of render().
void MainWindow_ImGui::renderRegisteredWindows()
{
    for (const auto& d : windowRegistry()) {
        if (!d.render) continue;                       // bespoke block below
#if POM1_IS_WASM
        if (d.desktopOnly) continue;
#endif
        if (d.gate != pom1::CardId::Invalid && !cardPlugged(d.gate))
            continue;                                  // card unplugged
        if (!(this->*(d.show))) continue;              // user closed it
        (this->*(d.render))();
    }
}

void MainWindow_ImGui::render()
{
    float deltaTime = ImGui::GetIO().DeltaTime;
    // Global UI settings (theme + HiDPI scale) need a live ImGui context, so
    // they load on the first frame rather than in the constructor.
    if (!uiSettingsLoaded_) {
        uiSettingsLoaded_ = true;
        loadUiSettings();

        // A ROM POM1 could not find is served from a compiled-in copy, which
        // keeps the machine bootable — but silently, and the machine is then not
        // the one the user thinks they have (only the Monitor and the two ACI
        // pages have fallbacks; BASIC and the card ROMs simply are not there).
        // The cause is almost always the executable running outside its own
        // directory. Said ONCE, on the first frame, and left on screen: a
        // timed-out message would be gone before the user finished reading the
        // black screen that prompted them to look.
        const std::vector<std::string> fallbacks = emulation->romFallbacksUsed();
        if (!fallbacks.empty()) {
            std::string list;
            for (const auto& f : fallbacks) {
                if (!list.empty()) list += ", ";
                list += f;
            }
            setStatusMessage("ROMs not found (" + list + ") - built-in copies used. "
                             "Is POM1 running outside its own folder?", 0.0f);
            pom1::log().warn("POM1", "ROM fallback in use: " + list +
                                     " - check the working directory (roms/ not found)");
        }
    }
    // Follow the monitor's content scale (window dragged to a HiDPI screen, OS
    // scale changed). No-op unless it actually moved — see setUiDpiScale.
    syncUiDpiScale();
    // A zoom change queued a window-rect rescale; apply it here, before the
    // first Begin() of the frame, the same point at which ImGui applies its own
    // DPI rescale. Floating windows follow the zoom; docked ones are re-laid by
    // their node anyway (splitters keep their share of the dockspace).
    if (std::fabs(uiPendingWindowScale_ - 1.0f) > 0.001f) {
        ImGui::ScaleWindowsInViewport(
            static_cast<ImGuiViewportP*>(ImGui::GetMainViewport()),
            uiPendingWindowScale_);
        uiPendingWindowScale_ = 1.0f;
    }
#if !POM1_IS_WASM
    // Track the WINDOWED rect while neither maximized, fullscreen nor
    // iconified — savePresetLayout persists this rect (plus the flags), so a
    // maximized/fullscreen session still restores a sane underlying window.
    // osWindowIsFullscreen() (not `fullscreen`) so a macOS native fullscreen
    // space doesn't overwrite the windowed rect with the screen size.
    if (window && pom1::layout::shouldTrackWindowedRect(
                      osWindowIsFullscreen(),
                      glfwGetWindowAttrib(window, GLFW_MAXIMIZED) != 0,
                      glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0)) {
        glfwGetWindowPos(window, &windowedPosX, &windowedPosY);
        glfwGetWindowSize(window, &windowedWidth, &windowedHeight);
    }
#endif
    updateStatus(deltaTime);
    emulation->copySnapshot(uiSnapshot);
    cpuRunning = uiSnapshot.cpuRunning;

    // Typed only into the machine it was armed for (PresetDecisions.h).
    using WozRun = pom1::presets::PendingWozRun::Verdict;
    switch (codeTankPendingWozRun_.tick(codeTankPendingWozRunAt, ImGui::GetTime(),
                                        emulation->programGeneration(),
                                        cardPlugged(pom1::CardId::CodeTank))) {
    case WozRun::Fire:
        for (const char* p = "4000R\r"; *p; ++p) emulation->queueKey(*p);
        [[fallthrough]];
    case WozRun::Drop: codeTankPendingWozRunAt = 0.0; break;
    default: break;
    }

    // Drag-and-drop, deferred here from the GLFW callback (see
    // queueDroppedFiles). Runs BEFORE the first Begin() of the frame because a
    // load can raise window flags (showLoadDialog, showCassetteDeck, a card
    // panel) that this same frame must honour.
    processDroppedFiles();
    // Drain a layout reset (Settings ▸ Layouts ▸ factory layout). applyPendingLayout
    // forces the factory geometry with ImGuiCond_Always while this is >0; once
    // it hits 0 the (kept) entries are dropped so normal FirstUseEver resumes.
    if (layoutResetForceFrames > 0) {
        if (--layoutResetForceFrames == 0)
            pendingLayout.clear();
    }
    // MemoryViewer setters are only consumed by render(), so don't bother
    // wiring them when the window is closed. The pointer hand-off in
    // updateLiveMemory() is cheap, but skipping the whole block keeps the
    // hot frame path tighter (and matches the fast-path mindset of the
    // perf passes — no work for invisible widgets).
    if (showMemoryViewer) feedMemoryViewer(*memoryViewer);
    for (std::size_t i = 0; i < moreViewers_.size(); ++i)        // Memory Viewer 2-4: built when first shown
        if (this->*kMoreViewerShown[i]) feedMemoryViewer(*(moreViewers_[i] ? moreViewers_[i] : moreViewers_[i] = makeMemoryViewer(static_cast<int>(i) + 2)));

#if POM1_IS_WASM
    // Sync fullscreen flag with browser state (user may exit via Escape)
    EmscriptenFullscreenChangeEvent fsStatus;
    if (emscripten_get_fullscreen_status(&fsStatus) == EMSCRIPTEN_RESULT_SUCCESS) {
        fullscreen = fsStatus.isFullscreen;
    }
#endif

    // Boot flow decided on the very first frame. Precedence:
    //   1. explicit --preset (defaultPresetIndex >= 0)      → boot that preset
    //   2. ini/startup auto=1,preset=N (chooser "remember") → boot preset N
    //   3. ini/startup chooser=1 (opt-in)                   → show the chooser
    //   4. DEFAULT (no preference)                          → boot POM1 Fantasy
    // The full-viewport chooser suppresses ALL other UI until dismissed;
    // applyBootConfig runs straight in for the boot-a-preset paths. Headless
    // never reaches render(), so it is unaffected.
    if (!bootChooserDecided) {
        bootChooserDecided = true;
        int startupPreset = -1;
        if (defaultPresetIndex >= 0 && defaultPresetIndex < kMachinePresetCount) {
            applyBootConfig(defaultPresetIndex);      // CLI --preset wins
        } else if (readStartupPreset(startupPreset)) {
            applyBootConfig(startupPreset);           // opt-in ini/startup preset
        } else if (startupShowsChooser()) {
            showProfileChooser = true;                // opt-in ini/startup chooser
        } else {
            // NOT `count - 1`: that was "default = last", true only while
            // kMachinePresets[] was the whole world. One registered external
            // preset (--preset-file / presets/) and the last index is a user's
            // file. kDefaultPresetId names the shipped default explicitly.
            applyBootConfig(pom1::presetIndex(pom1::kDefaultPresetId));
        }
    }
    // --fullscreen (kiosk). Enforced every frame rather than once at boot:
    // applyBootConfig() → loadPresetLayout() restores whatever geometry the
    // preset saved, and so does every later preset switch, either of which
    // would drop a kiosk back into a small window on a black desktop.
    // Unticking Settings ▸ Fullscreen clears the flag, so the escape hatch
    // survives. Keyed on osWindowIsFullscreen(), not the `fullscreen` member:
    // a window the user green-buttoned into a macOS native space already fills
    // the screen, and forcing glfwSetWindowMonitor on top of an AppKit space
    // would stack a second, different fullscreen on it.
    if (cliForcedFullscreen_ && !osWindowIsFullscreen())
        setOsFullscreen(true);

    debugPanels.heatmapFrame(*emulation);   // its recording runs only while drawn: before any early return
    if (showProfileChooser) {
        renderProfileChooser();
        return;
    }

    // Fenêtre principale avec menu
    if (ImGui::BeginMainMenuBar()) {
        renderMenuBar();
        ImGui::EndMainMenuBar();
    }

    // Barre d'outils sous le menu
    renderToolbar();

    // Hôte de docking : occupe toute la bande entre la barre d'outils et la
    // barre de statut. DOIT être soumis avant le premier Begin() d'une fenêtre
    // ancrable — tout ce qui suit dans render() en dépend (voir
    // MainWindow_Dock.cpp).
    renderDockSpace();

    // Fenêtre de l'écran (centrale)
    // Au premier frame, dimensionner selon l'écran Apple 1 (40x24 * scale)
    static bool firstFrame = true;
    static bool wasFullscreen = false;
    if (firstFrame) {
        ImGui::PushFont(ImGui::GetIO().Fonts->Fonts[0]);
        ImVec2 charSize = ImGui::CalcTextSize("M");
        ImGui::PopFont();
        const ImVec2 cell = Screen_ImGui::computeApple1CellDimensions(charSize);
        float sw = cell.x * Screen_ImGui::kApple1Columns * screen->scale + uiPx(kApple1ImGuiWinPadW);
        float sh = cell.y * Screen_ImGui::kApple1Rows * screen->scale + uiPx(kApple1ImGuiWinPadH);
        const float toolbarBottom = ImGui::GetFrameHeight() + uiPx(kToolbarBandHeight);
        ImGui::SetNextWindowPos(ImVec2(10, toolbarBottom + uiPx(kGapBelowToolbarBeforeApple1)),
                                ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(sw, sh), ImGuiCond_FirstUseEver);
        firstFrame = false;
        // Boot machine config (applyBootConfig) is applied from the boot gate
        // above — either straight in on an explicit --preset, or once the user
        // picks a profile in renderProfileChooser(). Nothing preset-related
        // happens here anymore; this block only sizes the Apple 1 screen window.
    }

    // Resize Apple 1 screen window on fullscreen transitions. Keyed on
    // osWindowIsFullscreen() so macOS' green button behaves exactly like the
    // Display Settings checkbox instead of leaving the screen window at its
    // windowed size in the middle of a fullscreen space.
    const bool osFullscreenNow = osWindowIsFullscreen();
    if (osFullscreenNow != wasFullscreen) {
        ImGuiIO& fsio = ImGui::GetIO();
        const float toolbarBottom = ImGui::GetFrameHeight() + uiPx(kToolbarBandHeight);
        if (osFullscreenNow) {
            armFullscreenScreenExpand();
        } else {
            // Restore to default Apple 1 size
            ImGui::PushFont(fsio.Fonts->Fonts[0]);
            ImVec2 charSize = ImGui::CalcTextSize("M");
            ImGui::PopFont();
            const ImVec2 cell = Screen_ImGui::computeApple1CellDimensions(charSize);
            float sw = cell.x * Screen_ImGui::kApple1Columns * screen->scale + uiPx(kApple1ImGuiWinPadW);
            float sh = cell.y * Screen_ImGui::kApple1Rows * screen->scale + uiPx(kApple1ImGuiWinPadH);
            ImGui::SetNextWindowPos(ImVec2(10, toolbarBottom + uiPx(kGapBelowToolbarBeforeApple1)));
            ImGui::SetNextWindowSize(ImVec2(sw, sh));
            fullscreenExpand_.cancel();          // drop a switch-armed expand
        }
        wasFullscreen = osFullscreenNow;
    }
    {
        const ImVec2 ds = ImGui::GetIO().DisplaySize;
        if (fullscreenExpand_.step(ds.x, ds.y)) {
            const float toolbarBottom = ImGui::GetFrameHeight() + uiPx(kToolbarBandHeight);
            ImGui::SetNextWindowPos(ImVec2(0, toolbarBottom));
            ImGui::SetNextWindowSize(ImVec2(ds.x, ds.y - toolbarBottom));
        }
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 5.0f));
    applyPendingLayout("Apple 1 Screen");
    ImGui::Begin("Apple 1 Screen");
    screen->render();
    ImGui::End();
    ImGui::PopStyleVar();

    // Visualiseur de mémoire
    if (showMemoryViewer) {
        ImGuiIO& mio = ImGui::GetIO();
        // Width: "0x0000 " (7ch) + 16*"00 " (48ch) + " " (1ch) + 16 ASCII (16ch) + margins ~= 82 chars
        float charW = ImGui::CalcTextSize("0").x;
        float memViewerW = charW * 82.0f + ImGui::GetStyle().WindowPadding.x * 2.0f;
        ImGui::SetNextWindowPos(ImVec2(mio.DisplaySize.x - memViewerW - 10, 30), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(memViewerW, mio.DisplaySize.y * 0.45f), ImGuiCond_FirstUseEver);
        ImGui::Begin("Memory Viewer", &showMemoryViewer);
        memoryViewer->render();
        ImGui::End();
    }

    // Console de débogage
    if (showDebugger) {
        ImGuiIO& dio = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(dio.DisplaySize.x - 410, dio.DisplaySize.y * 0.48f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(400, dio.DisplaySize.y * 0.45f), ImGuiCond_FirstUseEver);
        renderDebugDialog();
    }

    // Every window whose drawing is a bare member call is dispatched from the
    // registry (windowRegistry(), MainWindow_Presets.cpp) — 51 hand-written
    // `if (showX) renderX();` lines used to sit here, a fourth recitation of the
    // same window set alongside persistence, the menus and kDockLayout[]. The
    // windows still drawn by hand below are the ones that need surrounding
    // state: geometry from DisplaySize, a card auto-plugged on open, or an
    // else-branch on close. Their rows carry render == nullptr.
    renderRegisteredWindows();

    // Carte mémoire

    // Dialogues
    // The eight simple photo windows are table-driven (see photoWindowDefs()).
    renderSimplePhotoWindows();
#if POM1_DEVTOOLS
    if (showHGRPaintEditor) {
        // Opening the editor implies you want the GEN2 HGR card live so strokes
        // appear on screen — auto-enable it, mirroring the file-dialog behaviour.
        if (!cardPlugged(pom1::CardId::Gen2)) {
            emulation->setHgrFramebufferAttached(true);
            emulation->copySnapshot(uiSnapshot);
            showGraphicsCard = true;
        }
        const float w = GraphicsCard::kHiresWidth * 3.0f + 40.0f;
        const float h = GraphicsCard::kHiresHeight * 3.0f + 180.0f;
        ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
        applyPendingLayout("HGR Paint Editor");
        if (ImGui::Begin("HGR Paint Editor", &showHGRPaintEditor))
            hgrPaintEditor->render(uiSnapshot.memory);
        ImGui::End();
    }
    if (showHGRSpriteEditor) {
        // Opening the sprite editor implies you want the GEN2 HGR card live so the
        // Stamp/preview target a real page — auto-enable it (menu also does this).
        if (!cardPlugged(pom1::CardId::Gen2)) {
            emulation->setHgrFramebufferAttached(true);
            emulation->copySnapshot(uiSnapshot);
            showGraphicsCard = true;
        }
        ImGui::SetNextWindowSize(ImVec2(760, 560), ImGuiCond_FirstUseEver);
        applyPendingLayout("HGR Sprite Editor");
        if (ImGui::Begin("HGR Sprite Editor", &showHGRSpriteEditor))
            hgrSpriteEditor->render(uiSnapshot.memory);
        ImGui::End();
    }
    if (showTMSPaintEditor) {
        // Opening the editor implies you want the TMS9918 card live so strokes
        // appear on screen — auto-plug it, mirroring the HGR Paint behaviour.
        if (!cardPlugged(pom1::CardId::Tms9918)) {
            showTMS9918 = true;
            setCardPlugged(pom1::CardId::Tms9918, true);   // evicts A1-AUDIO SE
        }
        const float w = TMS9918::kScreenWidth * 3.0f + 200.0f;
        const float h = TMS9918::kScreenHeight * 3.0f + 200.0f;
        ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
        applyPendingLayout("TMS9918 Paint Editor");
        if (ImGui::Begin("TMS9918 Paint Editor", &showTMSPaintEditor))
            tmsPaintEditor->render();
        ImGui::End();
    }
    if (showTMSSpriteEditor) {
        // Opening the sprite editor implies you want the TMS9918 card live so the
        // sprite you draw appears on screen — auto-plug it (menu also does this).
        if (!cardPlugged(pom1::CardId::Tms9918)) {
            showTMS9918 = true;
            setCardPlugged(pom1::CardId::Tms9918, true);   // evicts A1-AUDIO SE
        }
        ImGui::SetNextWindowSize(ImVec2(760, 560), ImGuiCond_FirstUseEver);
        applyPendingLayout("TMS9918 Sprite Editor");
        if (ImGui::Begin("TMS9918 Sprite Editor", &showTMSSpriteEditor))
            tmsSpriteEditor->render();
        ImGui::End();
    }
    if (showSfxEditor) {
        // The beeper previews through the ACI speaker — make sure it's plugged.
        // The extended page rides along, as everywhere else the ACI is plugged.
        if (!cardPlugged(pom1::CardId::Aci)) {
            emulation->setCardEnabled(pom1::CardId::Aci, true);
            setCardPlugged(pom1::CardId::ExtendedAci, true);   // cascade-plugs the ACI
        }
        // On open, eject any mp3/ogg audio-stream tape: a stream tape owns the
        // audio callback, so the 1-bit pulse preview would be silent while it
        // plays. One-shot on the rising edge (no per-frame lock).
        if (!sfxEditorWasOpen_) {
            if (emulation->ejectAudioStreamTape())
                setStatusMessage("Ejected audio-stream tape for Beeper SFX preview", 2.5f);
            sfxEditorWasOpen_ = true;
        }
        ImGui::SetNextWindowSize(ImVec2(560, 440), ImGuiCond_FirstUseEver);
        applyPendingLayout("Beeper SFX Editor");
        if (ImGui::Begin("Beeper SFX Editor", &showSfxEditor))
            sfxEditor->render();
        ImGui::End();
    } else {
        sfxEditorWasOpen_ = false;
    }
    if (showSidTracker) {
        // The tracker previews by poking the live SID chip — plug the A1-SID card.
        if (!cardPlugged(pom1::CardId::Sid)) setCardPlugged(pom1::CardId::Sid, true);
        // Keep the SID clocked even when the CPU is stopped, so preview notes are
        // audible while paused (cleared on the closed/collapsed branches below).
        emulation->setSidLivePreview(true);
        ImGui::SetNextWindowSize(ImVec2(640, 620), ImGuiCond_FirstUseEver);
        applyPendingLayout("SID Tracker");
        if (ImGui::Begin("SID Tracker", &showSidTracker))
            sidTrackerEditor->render();
        else {
            emulation->setSidLivePreview(false);  // collapsed: stop clocking the SID
            sidTrackerEditor->onWindowHidden();   // collapsed: release the keyboard grab
        }
        ImGui::End();
    } else if (sidTrackerEditor) {
        emulation->setSidLivePreview(false);       // closed: stop clocking the SID
        sidTrackerEditor->onWindowHidden();        // closed: release the keyboard grab
    }
#endif  // POM1_DEVTOOLS
    // DevBench inspector: always available (reads the value snapshot, not the
    // live card) so it can be opened even when the TMS9918 is unplugged.

    // Barre de statut
    renderStatusBar();

#if POM1_IS_WASM
    // Canvas Web : la taille (hors plein écran) est fixée UNE fois par changement
    // de profil dans applyMachineConfig → computeWasmCanvasSize, jamais recalculée
    // par frame. En plein écran navigateur c'est la boucle principale
    // (main_imgui.cpp) qui suit la taille CSS du viewport ; wasmCanvasPixelW/H
    // n'est relu qu'à la sortie du plein écran. Rien à faire ici en fin de frame.
#endif

    // Autosave débouncé du layout (fenêtres déplacées / ouvertes / fermées) —
    // après tous les widgets pour que la frame courante soit déjà intégrée.
    maybeAutosaveLayout(deltaTime);

    // Après tous les widgets (barre d’outils, menus, débogueur) pour que la vitesse
    // soit poussée vers l’émulation dès le clic, pas au frame suivant.
    updateCpuExecution(deltaTime);
}


// Implémentation des actions

void MainWindow_ImGui::quit()
{
    glfwSetWindowShouldClose(window, GLFW_TRUE);
}

void MainWindow_ImGui::reset()
{
    // The user-facing RESET (toolbar button, CPU menu, virtual keyboard's red
    // key) matches the physical Apple-1 RESET line: a warm reset that always
    // returns to the Woz Monitor '\' prompt, regardless of any "run on reset"
    // vector a loaded program installed. RAM is preserved.
    emulation->warmResetToMonitor();
    setStatusMessage("RESET - back to Woz Monitor", 2.0f);
}

void MainWindow_ImGui::hardReset()
{
    emulation->hardReset();
    if (screen) screen->resetDisplay(); // replay shift-register power-on pattern
    // The cassette deck is an external peripheral — a hard reset of the
    // Apple 1 does not touch its transport state, counter, volume, loaded
    // tape, or in-flight recording. Matches how a real tape player would
    // keep playing / staying at its position while you power-cycle the
    // computer it's plugged into.
    loadedPrograms.clear();
    loadedRoms.clear();
    loadedRoms.push_back({"Integer BASIC", 0xE000, 0xEFFF});
    loadedRoms.push_back({"Woz Monitor", 0xFF00, 0xFFFF});
    // A hard reset is a power-cycle of the Apple-1: it must NOT auto-connect the
    // P-LAB Terminal Card (which opens a TCP listener on :6502). The card keeps
    // whatever state the user left it in — like the cassette deck above, and
    // matching the startup behaviour. --terminal and the Hardware menu still
    // plug it on demand.
    setStatusMessage("Hard reset done - Memory cleared", 2.0f);
}

void MainWindow_ImGui::debugCpu()
{
    showDebugger = !showDebugger;
}

void MainWindow_ImGui::configScreen()
{
    showScreenConfig = true;
}

void MainWindow_ImGui::configMemory()
{
    showMemoryConfig = true;
}

void MainWindow_ImGui::copyBugReport()
{
    pom1::bugreport::Facts f;
    f.version = POM1_VERSION_STRING;
    f.platform = pom1::bugreport::platformName();
    f.renderer = pom1::bugreport::rendererName();
    f.devtools = POM1_DEVTOOLS != 0;
    f.preset = pom1::machinePresetName(activePresetIndex);
    f.mode = pom1::machinePresetMode(activePresetIndex) == pom1::TopologyMode::Strict ? "strict" : "fantasy";
    f.ramKB = uiSnapshot.ramSizeKB;
    for (std::size_t i = 0; i < pom1::kCardCount; ++i)
        if (cardPlugged(static_cast<pom1::CardId>(i))) f.cards.emplace_back(pom1::presetfile::canonicalCardName(static_cast<pom1::CardId>(i)));
    f.running = uiSnapshot.cpuRunning; f.pc = uiSnapshot.programCounter; f.cycles = uiSnapshot.emulatedCycles;
    f.a = uiSnapshot.accumulator; f.x = uiSnapshot.xRegister; f.y = uiSnapshot.yRegister;
    f.sp = uiSnapshot.stackPointer; f.p = uiSnapshot.statusRegister; f.cyclesPerFrame = executionSpeed;
    f.windowW = static_cast<int>(ImGui::GetIO().DisplaySize.x); f.windowH = static_cast<int>(ImGui::GetIO().DisplaySize.y);
    f.uiScale = uiScale_;
    const std::string report = pom1::bugreport::text(f);
    ImGui::SetClipboardText(report.c_str());
    pom1::uiprobe::setf("ui.bugReport", "%zu characters, %zu cards", report.size(), f.cards.size());
    setStatusMessage("Bug report copied: paste it under your description at github.com/habib256/pom1/issues/new", 8.0f);
}

void MainWindow_ImGui::about()
{
    showAbout = true;
}

// applyPendingLayout, applyMachineConfig, getPresetCount, getPresetName
// moved to MainWindow_Presets.cpp.


void MainWindow_ImGui::setStatusMessage(const std::string& message, float duration)
{
    statusMessage = message;
    // Per-call-site durations (2-3 s typical) decayed too fast to read while
    // the user was still focused on the action that produced the message.
    // A single multiplier keeps every call site honest without a sweep.
    // `duration == 0.0f` means "persistent" — the `duration > 0` gate in
    // updateStatus only advances the timer for positive values, so the
    // multiplier can't accidentally shorten the sticky "Ready" default.
    constexpr float kStatusDurationMultiplier = 2.5f;
    statusTimer = duration * kStatusDurationMultiplier;
}

void MainWindow_ImGui::updateStatus(float deltaTime)
{
    if (statusTimer > 0.0f) {
        statusTimer -= deltaTime;
        if (statusTimer <= 0.0f) {
            statusMessage = "Ready";
        }
    }
}

// `deltaTime` is read ONLY on the WASM branch below, so the native build sees
// an unused parameter. Commenting the name out to silence -Wunused-parameter is
// what broke the Emscripten build while every native job stayed green: keep the
// name and mark it maybe_unused instead.
void MainWindow_ImGui::updateCpuExecution([[maybe_unused]] float deltaTime)
{
    emulation->setExecutionSpeedCyclesPerFrame(executionSpeed);
#if POM1_IS_WASM
    emulation->pumpEmulationMainThread(static_cast<double>(deltaTime));
#endif
}

void MainWindow_ImGui::startCpu()
{
    cpuRunning = true;
    stepMode = false;
    emulation->startCpu();
    setStatusMessage("CPU started - Running", 2.0f);
}

void MainWindow_ImGui::stopCpu()
{
    cpuRunning = false;
    // Cancel any pending DevBench CodeTank autostart ("4000R\r" queued by the
    // Run pill ~1 s out): the user explicitly halted, so don't let the deferred
    // keystroke re-launch the program the next time the CPU runs.
    codeTankPendingWozRunAt = 0.0;
    emulation->stopCpu();
    setStatusMessage("CPU stopped", 2.0f);
}

std::string MainWindow_ImGui::stepCpu()
{
    // Arrêter l'exécution automatique et activer le mode pas à pas
    cpuRunning = false;
    stepMode = true;
    // Same as stopCpu(): a single-step must not be masked by the DevBench
    // CodeTank autostart firing (and queueing "4000R") moments later.
    codeTankPendingWozRunAt = 0.0;
    emulation->stepCpu();
    emulation->copySnapshot(uiSnapshot);

    std::stringstream ss;
    ss << "PC: 0x" << std::hex << std::uppercase << uiSnapshot.programCounter;
    const std::string pcLabel = ss.str();
    setStatusMessage("Step - " + pcLabel, 2.0f);
    return pcLabel;
}

// Continue / Step Over / Step Out / Run-to: the emulation thread steps, the window follows.
void MainWindow_ImGui::debugGo(pom1::debug::Verb verb, uint16_t address)
{
    stepMode = true;
    codeTankPendingWozRunAt = 0.0;
    emulation->debugCommand(pom1::debug::go(verb, address));
    emulation->copySnapshot(uiSnapshot);
    cpuRunning = uiSnapshot.cpuRunning;
}

void MainWindow_ImGui::beforeFrame()
{
    if (const int p = deferredLayoutPreset_; p >= 0) { deferredLayoutPreset_ = -1; loadIncomingLayout(p); }
    loadDeferredUserLayout();
    if (showAtStart_.empty() || ImGui::GetFrameCount() <= 30) return;   // --show: once the layout settled
    for (const WindowDescriptor& w : windowRegistry())
        for (const std::string& wanted : showAtStart_)
            if (pom1::palette::sameIgnoringCase(w.key, wanted)) this->*(w.show) = true;
    showAtStart_.clear();
}

pom1::DebuggerPanels_ImGui::Host MainWindow_ImGui::debugHost()
{
    pom1::DebuggerPanels_ImGui::Host host;
    host.emulation = emulation.get();
    host.snapshot = &uiSnapshot;
    host.symbols = &memoryViewer->symbolTable();
    host.go = [this](pom1::debug::Verb verb, uint16_t address) { debugGo(verb, address); };
    host.status = [this](const std::string& text) { setStatusMessage(text, 4.0f); };
    host.stop = [this] { stopCpu(); }; host.step = [this] { stepCpu(); }; host.reset = [this] { hardReset(); };
    host.reveal = [this](bool listing, uint16_t a) { if (listing) { showDisassembly = true; debugPanels.showInListing(a); }
                                                     else { showMemoryViewer = true; memoryViewer->navigateToAddress(a); } };
    return host;
}

// One viewer's wiring: where its edits go. `instance` 1 is THE Memory Viewer
// (F1, the symbol table every other window reads); 2-4 are the extra ones and
// read its labels.
std::unique_ptr<MemoryViewer_ImGui> MainWindow_ImGui::makeMemoryViewer(int instance)
{
    auto viewer = std::make_unique<MemoryViewer_ImGui>();
    viewer->setWriteCallback([this](uint16_t address, uint8_t value) {
        emulation->writeMemory(address, value);   // a deposit: on the bus (DebugEditDecisions.h)
        emulation->copySnapshot(uiSnapshot);
        const std::string note = pom1::debugedit::editMessage(address, value, uiSnapshot.memory[address]);
        if (!note.empty()) setStatusMessage(note, 5.0f);
    });
    if (instance > 1) viewer->setSymbolSource(&memoryViewer->symbolTable(), instance);
    return viewer;
}

// What a viewer is told each frame it is shown (its setters are only consumed
// by render(): a closed viewer is told nothing).
void MainWindow_ImGui::feedMemoryViewer(MemoryViewer_ImGui& viewer)
{
    viewer.updateLiveMemory(uiSnapshot.memory);
    viewer.setCurrentPC(uiSnapshot.programCounter);
    viewer.setCurrentRegisters(uiSnapshot.accumulator,
                                      uiSnapshot.xRegister,
                                      uiSnapshot.yRegister,
                                      uiSnapshot.statusRegister);
    viewer.setGraphicsCardEnabled(cardPlugged(pom1::CardId::Gen2));
    viewer.setTMS9918Enabled(cardPlugged(pom1::CardId::Tms9918));
    viewer.setSIDEnabled(cardPlugged(pom1::CardId::Sid));
    viewer.setMicroSDEnabled(cardPlugged(pom1::CardId::MicroSD));
    viewer.setWiFiModemEnabled(cardPlugged(pom1::CardId::WifiModem));
    viewer.setTerminalCardEnabled(cardPlugged(pom1::CardId::TerminalCard));
    viewer.setACIEnabled(cardPlugged(pom1::CardId::Aci));
    viewer.setExtendedACIEnabled(cardPlugged(pom1::CardId::ExtendedAci));
    const bool jukeBoxPlugged = cardPlugged(pom1::CardId::JukeBox);
    viewer.setJukeBoxEnabled(jukeBoxPlugged);
    if (jukeBoxPlugged) {
        viewer.setJukeBoxState(
            uiSnapshot.jukeBox.currentPage,
            uiSnapshot.jukeBox.currentSubPage,
            uiSnapshot.jukeBox.pageCount,
            uiSnapshot.jukeBox.jumper,
            uiSnapshot.jukeBox.chipMode);
    }
    viewer.setCodeTankEnabled(cardPlugged(pom1::CardId::CodeTank));
    viewer.setCodeTankJumper(uiSnapshot.codeTank.jumper);
    std::vector<MemoryViewer_ImGui::RomRegion> mvRoms;
    mvRoms.reserve(loadedRoms.size());
    for (const auto& r : loadedRoms)
        mvRoms.push_back({r.start, r.end, r.name});
    viewer.setLoadedRoms(mvRoms);
}

void MainWindow_ImGui::renderMemoryViewerN(std::size_t i)
{
    char title[32];
    std::snprintf(title, sizeof title, "Memory Viewer %zu", i + 2);
    ImGui::SetNextWindowSize(ImVec2(pom1::mainwindow::detail::uiPx(640.0f), pom1::mainwindow::detail::uiPx(420.0f)), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(title, &(this->*kMoreViewerShown[i])) && moreViewers_[i]) moreViewers_[i]->render();
    ImGui::End();
}
void MainWindow_ImGui::renderMemoryViewer2() { renderMemoryViewerN(0); }
void MainWindow_ImGui::renderMemoryViewer3() { renderMemoryViewerN(1); }
void MainWindow_ImGui::renderMemoryViewer4() { renderMemoryViewerN(2); }

void MainWindow_ImGui::renderWatchWindow()
{
    debugPanels.renderWatchWindow(&showWatch, debugHost());
    if (debugPanels.takeWatchDirty()) saveUiSettings();
}
void MainWindow_ImGui::renderDisassemblyWindow() { ImGui::SetNextWindowSize(ImVec2(pom1::mainwindow::detail::uiPx(560.0f), pom1::mainwindow::detail::uiPx(460.0f)), ImGuiCond_FirstUseEver); debugPanels.renderListingWindow(&showDisassembly, debugHost()); }
void MainWindow_ImGui::renderProfilerWindow()    { debugPanels.renderProfilerWindow(&showProfiler, debugHost()); }
void MainWindow_ImGui::renderMemoryHeatmapWindow() { debugPanels.renderHeatmapWindow(&showMemoryHeatmap, debugHost()); }

// 6502 disassembly moved to Disassembler6502.{h,cpp}. This wrapper keeps
// the existing MainWindow_ImGui::disassemble() entry point used by the
// debug UI (and avoids touching MainWindow_ImGui.h's public surface).
std::string MainWindow_ImGui::disassemble(uint16_t pc, int& instrLen)
{
    return pom1::disassemble6502(uiSnapshot.memory.data(), pc, instrLen);
}
