#ifndef MAINWINDOW_IMGUI_H
#define MAINWINDOW_IMGUI_H

#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <memory>
#include <cstdint>
#include <cstring>
#include <GLFW/glfw3.h>
#include "CpuClock.h"
#include "POM1Build.h"
#include "EmulationController.h"
#include "CodeTank.h"
#include "JukeBox.h"
#include "MemoryViewer_ImGui.h"
#if POM1_DEVTOOLS
// The in-app development environment (-DPOM1_DEVTOOLS=OFF drops all of it).
// These are the only editor headers the emulator side ever names; the include
// directories themselves are off the target in an OFF build, so a new one does
// not compile. tools/check_architecture.py counts them either way.
#include "HgrPaintEditor.h"        // hgrpaint/ (portable editor) on the include path
#include "HgrSpriteEditor.h"       // hgrsprite/ (portable sprite editor) on the include path
#include "Pom1HgrPaintHost.h"
#include "TmsPaintEditor.h"        // tmspaint/ (portable editor) on the include path
#include "TmsSpriteEditor.h"       // tmssprite/ (portable sprite editor) on the include path
#include "Pom1TmsPaintHost.h"
#include "SfxEditor.h"             // sfxbeep/ (portable beeper SFX editor) on the include path
#include "Pom1SfxHost.h"
#include "SidTrackerEditor.h"      // sidtrack/ (portable SID tracker) on the include path
#include "Pom1SidHost.h"
#endif
#include "Screen_ImGui.h"
#include "FullscreenExpand.h"
#include "StagedCardConfiguration.h"
#include "PresetDecisions.h"
#include "QuickSlots.h"
#include "CommandPalette.h"
#include "ShortcutTable.h"
#include "Pom1CrtEffects.h"        // universal shader CRT post-process (opt-in)
#include "GraphicsCard.h"
#include "TMS9918.h"
#include "GT6144.h"
#include "CassetteDeck_ImGui.h"
#include "AsciiArtWindow_ImGui.h"
#include "DebuggerPanels_ImGui.h"
#include "CliDispatcher.h"
#include "SID.h"

#if POM1_DEVTOOLS
class Pom1BenchHost;                 // POM1 host for the portable bench editor
namespace bench { class CodeBench; } // bench/CodeBench.h
#endif
namespace pom1 { class IAudioService; }  // AudioService.h — the audio seam
struct ImGuiSettingsHandler;         // imgui_internal.h — custom .ini section handler
namespace pom1 { struct Texture; }   // PomRenderer.h — opaque texture handle

class MainWindow_ImGui
{
#if POM1_DEVTOOLS
    friend class Pom1BenchHost;   // bench host reaches presets + card-enable flags
#endif
public:
    /// `audio` is the machine's audio seam, owned by main(). Passing it is how
    /// the shipped app keeps its core from constructing a host service; with
    /// nothing passed the EmulationController's Memory owns a device of its own
    /// (the path the tests take).
    explicit MainWindow_ImGui(pom1::IAudioService* audio = nullptr);
    ~MainWindow_ImGui();

    void render();
    void beforeFrame();
    // Adaptive-UI throttle (P2-D): true while something on screen genuinely
    // needs full frame rate — pending Apple-1 output, an animating card
    // framebuffer window, the CRT shader's phosphor decay, a status-bar
    // message fading, or the deferred card-plug countdown (frame-counted).
    // The main loop drops to a low idle rate (~5 Hz floor, so any missed
    // condition degrades to 5 fps rather than freezing) when this is false
    // AND no input arrived recently. Desktop only; WASM keeps the browser's
    // requestAnimationFrame pacing.
    bool wantsContinuousRender() const;
    void setWindow(GLFWwindow* win) { window = win; }
    // Free GL resources owned by sub-widgets (the HGR Paint editor's textures)
    // while the context is still current — call before ImGui/GLFW teardown.
    void releaseGLResources() {
#if POM1_DEVTOOLS
        if (hgrPaintEditor) hgrPaintEditor->releaseGL();
        if (hgrSpriteEditor) hgrSpriteEditor->releaseGL();
        if (tmsPaintEditor) tmsPaintEditor->releaseGL();
        if (tmsSpriteEditor) tmsSpriteEditor->releaseGL();
#endif
        // The MainWindow-owned textures (board/about photos, card framebuffers)
        // and the Screen glyph atlas are otherwise deleted by ~MainWindow_ImGui /
        // ~Screen_ImGui, which run at main()'s return — i.e. AFTER glfwTerminate(),
        // so those glDeleteTextures hit a destroyed GL context. Delete them here
        // while the context is live; the destructor calls then no-op (handles 0).
        destroyPom1();
        if (screen) screen->releaseGL();
    }
    static int getPresetCount();
    static const char* getPresetName(int index);
    // GUI-free preset application for --headless (no ImGui / ini / window).
    // Mirrors the machine-config essence of applyMachineConfig — see there.
    static void applyHeadlessConfig(EmulationController& emu, int presetIndex);
    /// Same, for a machine that is not in kMachinePresets[] — an external
    /// preset file. `fantasy` is the file's own `mode`, since it has no
    /// PresetId for isFantasyPreset() to answer from.
    static void applyHeadlessConfig(EmulationController& emu,
                                    const pom1::MachineConfig& cfg, bool fantasy);
    void setDefaultPresetIndex(int index) { defaultPresetIndex = index; }
    void setTerminalCardOverride(bool enable) { terminalCardOverride = enable; }
    /// Monitor content scale from the windowing system (1.0 = 96 dpi). Seeded
    /// by main_imgui right after the GLFW backend is up and refreshed by
    /// syncUiDpiScale(); multiplied by the user's Interface zoom to scale the
    /// whole UI. Ignored while Settings ▸ "Auto (follow monitor DPI)" is off.
    void setUiDpiScale(float scale);
    void setTelemetryPortOverride(int port) { telemetryPortOverride = port; }
    void setTelemetryLogPath(const std::string& p) { telemetryLogPath = p; }
    // Preload a cassette file right after the initial preset applies, and/or
    // dump the deck's recording into `path` on clean shutdown. Both are
    // no-ops when empty. Used by --tape / --save-tape for scripted runs
    // where there is no UI to click through the file dialogs.
    void setInitialTapePath(std::string path) { initialTapePath = std::move(path); }
    void setInitialTapeAutoPlay(bool play)    { initialTapeAutoPlay = play; }
    void setSaveTapePath(std::string path, pom1::TapeExportProfile p) { saveTapePath = std::move(path); saveTapeProfile = p; }
    void loadSymbols(const std::string& path) { memoryViewer->loadSymbolsLogged(path); }   // --symbols
    void loadSourceMap(const std::string& path) { pom1::log().info("CLI", "--source-map: " + debugPanels.loadSourceMap(path)); }
    void showWindowsAtStart(std::vector<std::string> keys) { showAtStart_ = std::move(keys); }   // --show
    // --cpu-max: boot with executionSpeed pinned at 1 000 000 cycles/frame
    // (MAX button in the UI). Scripted runs that drive the ACI through
    // telnet otherwise wait ~30 s of wallclock per tape at the 1× default.
    void setCpuMaxSpeedOnBoot(bool enable) { cpuMaxSpeedOnBoot = enable; }
    // --speed N: override executionSpeed in cycles/frame on the first
    // rendered frame. Loses to --cpu-max when both are set (the
    // constants order: --cpu-max > --speed > preset default).
    void setInitialExecutionSpeed(int cyclesPerFrame) { initialExecutionSpeed = cyclesPerFrame; }
    // CLI --enable / --disable — list of (card, enable) pairs applied as
    // preset overrides inside the first-frame block of render(), right after
    // applyMachineConfig(). The overrides amend stagedCardConfiguration
    // deferred-plug rails so the 15-frame delay still applies.
    void setCardOverrides(std::vector<pom1::CliCardOverride> overrides)
    { cardOverrides = std::move(overrides); }
    // CLI --sid-chip / --jukebox-jumper — set before the deferred plug fires
    // so the card latches onto the chosen model/jumper instead of the preset
    // default.
    void setSidChipOverride(pom1::SID::ChipModel m) { sidChipOverride = m; }
    void setJukeBoxJumperOverride(JukeBox::Jumper j) { jukeBoxJumperOverride = j; }
    void setJukeBoxChipModeOverride(JukeBox::ChipMode m) { jukeBoxChipModeOverride = m; }
    void setCodeTankJumperOverride(CodeTank::Jumper j) { codeTankJumperOverride = j; }
    void setCodeTankRomPathOverride(std::string p) { codeTankRomPathOverride = std::move(p); }
    // CLI --silicon-strict / --no-silicon-strict. Applied on the first frame,
    // *after* the preset's default (!fantasyPreset) so the override wins.
    // Subsequent preset switches reset to default - this is intentional.
    void setSiliconStrictModeOverride(bool enabled) { siliconStrictModeOverride = enabled; }
    void setDramRefreshOverride(bool enabled) { dramRefreshOverride = enabled; }
    void setDisplayFieldSyncOverride(bool enabled) { displayFieldSyncOverride = enabled; }
    // CLI phase-C verbs. Applied once after the staged card transaction
    // reaches zero (the same frame the deferred plug commits).
    void setDeferredCliActions(std::vector<pom1::CliAction> actions)
    { deferredCliActions = std::move(actions); }
    void handleGlfwChar(unsigned int codepoint);
    void handleGlfwKey(int key, int scancode, int action, int mods);

    // Per-preset window-layout persistence. Each preset has its own ImGui
    // ini file + GLFW OS-window size file under ini/. savePresetLayout()
    // writes the current ImGui state and window size for the given preset
    // index; loadPresetLayout() reads them back (ImGui's own load parses
    // window positions/sizes). Called from applyMachineConfig() on every
    // preset switch, and from the main loop on clean shutdown so the
    // user's last layout survives across sessions. Public because
    // main_imgui.cpp's cleanup path must call savePresetLayout() before
    // ImGui::DestroyContext().
    //
    // Window *presence* (which windows are open) is no longer a separate
    // ini/preset_NN.windows sidecar: it is folded into the same preset .ini
    // via a custom ImGuiSettingsHandler that writes a [POM1Windows][Open]
    // section, driven by the window registry below — so geometry AND presence
    // round-trip through one file, in lockstep. loadPresetLayout still reads a
    // legacy .windows sidecar as a one-time migration when the .ini carries no
    // presence section (then savePresetLayout removes the stale sidecar).
    void savePresetLayout(int presetIndex);
    bool loadPresetLayout(int presetIndex);  // returns true if a file was found

    // "Is the OS window currently filling the screen?" — true for POM1's own
    // fullscreen toggle (`fullscreen` / glfwSetWindowMonitor) AND for macOS'
    // native fullscreen space, which GLFW does not model at all (see
    // MacNativeFullscreen.h). Fullscreen is a SESSION property, never a
    // per-preset one: every geometry decision keyed on it must use this, so a
    // profile switch neither yanks the user out of a fullscreen space nor
    // resizes a window AppKit would refuse to resize anyway.
    bool osWindowIsFullscreen() const;

    // Debounced layout autosave — called once per frame from render(). Saves
    // the active preset's layout a couple of seconds after the last window
    // move/resize (io.WantSaveIniSettings, which ImGui raises when
    // io.IniFilename == nullptr) or open/close change (presence hash). Covers
    // crash on desktop and tab-close on WASM, where the shutdown save never
    // runs (the Emscripten main loop does not return).
    void maybeAutosaveLayout(float deltaTime);

    // Save the active preset's layout + global UI settings right now.
    // WASM: called from the shell's pagehide/visibilitychange handler via the
    // exported pom1_save_layout_now() bridge.
    void saveActivePresetLayoutNow();

    // ── Window registry — single source of truth for every dismissable window.
    // One row per window: a stable persistence key, the ImGui Begin() title
    // (the geometry key ImGui already stores in the .ini), the backing show*
    // flag, a kind, and whether the window's open/closed state belongs in a
    // saved profile. Presence persistence and persistentWindowFlags() both
    // derive from this table, so adding a window means adding exactly one row
    // here — tutorials, peripheral panels and info/photo windows are covered
    // automatically; only the transient file/config dialogs opt out via
    // persistPresence=false (excluded by data, never by silent omission).
    //
    // The table was built for persistence and used for nothing else; `render`
    // and `gate` are what turn it into the panel registry it already looked
    // like. Before them, the same 68 windows were recited by hand in three more
    // places — 51 `if (showX) renderX();` lines in render(), the toggles
    // scattered across eight menus, and kDockLayout[] — four parallel lists to
    // keep in step, which is how a window ends up openable but unsaved, or
    // saved but absent from the menu.
    enum class WindowKind { Tool, Peripheral, Tutorial, Info, Dialog };
    // Where buildDefaultDockLayout() parks the window when it has to build the
    // factory arrangement from scratch (fresh profile, a legacy pre-docking ini,
    // or Settings ▸ Reset Windows Layout ▸ "Docking only"). `Float` means "not
    // workspace furniture" — tutorials, photo viewers, About/Welcome, settings
    // panels and transient dialogs are read-then-dismiss. Lived in
    // MainWindow_Dock.cpp as a private enum next to a 26-row title table; the
    // table is gone and the slot rides in the registry row, so a new window
    // declares its dock home in the same place it declares everything else.
    enum class DockSlot { Float, Central, Workspace, Right, Bottom };
    struct WindowDescriptor {
        const char* key;                 // stable persistence key (never rename)
        const char* title;               // ImGui Begin() title
        bool MainWindow_ImGui::* show;   // backing show* flag
        WindowKind  kind;
        bool        persistPresence;     // open/closed saved in the per-preset profile?

        // Rendering. `render == nullptr` means the window is drawn by a bespoke
        // block in render() — it needs surrounding state (geometry computed from
        // DisplaySize, a card auto-plugged on open, an else-branch on close) that
        // a bare member call cannot carry. Those blocks stay where they are; the
        // row still exists so persistence and the menu keep covering it.
        void (MainWindow_ImGui::*render)() = nullptr;
        // Card that must ALSO be plugged for the window to draw. This is the
        // `if (Juke-Box plugged && showJukeBox)` half of the old dispatch: the
        // show* flag is the user's intent, the gate is whether the card is
        // plugged. Keeping them separate is deliberate — closing the panel must
        // not unplug the card, and unplugging must not forget the panel was
        // open. `CardId::Invalid` = ungated. It names the CARD rather than a
        // mirror boolean so the answer comes from currentCards(), which is the
        // machine plus whatever the user has staged, and from nowhere else.
        pom1::CardId gate = pom1::CardId::Invalid;
        // Desktop-only (the old `#if !POM1_IS_WASM` around the call site).
        bool desktopOnly = false;
        // Factory dock home. Default Float = stays floating, which is what the
        // old table expressed by simply not listing the window.
        DockSlot dock = DockSlot::Float;
        // Closed by applyMachineConfig() before the incoming preset's layout
        // table re-opens what it declares. Default TRUE: a window belongs to a
        // preset unless it is something the user actively works IN — the Bench,
        // the editors, the inspectors, the Memory Viewer and the Debugger, which
        // must survive a profile switch. This used to be a 47-line recitation of
        // `showXxx = false;` inside applyMachineConfig, i.e. a second copy of
        // the window set that could (and did) disagree with this table: the IEC
        // tutorial was missing from it, so it alone among sixteen tutorials
        // stayed open across every switch.
        bool resetOnPresetSwitch = true;
    };
    static const std::vector<WindowDescriptor>& windowRegistry();

    /// Draw every registry row that owns a `render` member. Replaces the 51
    /// hand-written dispatch lines; the bespoke blocks in render() cover the
    /// rest. Called from render() at the point the first of those lines sat.
    void renderRegisteredWindows();

    // The subset of windowRegistry() whose presence is persisted, as a
    // {stable key → live show* flag} list bound to this instance. Consumed by
    // the [POM1Windows] settings handler and the legacy-sidecar reader.
    std::vector<std::pair<const char*, bool*>> persistentWindowFlags();
    bool loadWindowFlags(int presetIndex);   // legacy ini/preset_NN.windows reader (migration/seed)

    // Custom ImGuiSettingsHandler round-tripping window presence inside the
    // preset .ini (the [POM1Windows][Open] section). Registered once, lazily,
    // before the first Load/SaveIniSettingsFromDisk.
    void ensureWindowSettingsHandler();
    bool windowSettingsHandlerRegistered_ = false;
    bool iniHadPresenceSection_ = false;   // set when the loaded .ini supplied [POM1Windows]
    static void* windowSettings_ReadOpen(ImGuiContext* ctx, ImGuiSettingsHandler* h, const char* name);
    static void  windowSettings_ReadLine(ImGuiContext* ctx, ImGuiSettingsHandler* h, void* entry, const char* line);
    static void  windowSettings_WriteAll(ImGuiContext* ctx, ImGuiSettingsHandler* h, ImGuiTextBuffer* out_buf);

    // Write default ini/imgui_preset_NN.ini + ini/preset_NN.size for every
    // preset that doesn't have one yet, using the hard-coded defaults from
    // kMachinePresets[].layout. Call once at boot. Never overwrites existing
    // user customisations.
    static void pregenerateMissingPresetLayouts();

    int  getActivePresetIndex() const { return activePresetIndex; }

    /// Render-loop accessor — main_imgui.cpp uses this to poll the Terminal
    /// Card's screenshot-pending flag right after RenderDrawData and write
    /// the PNG before SwapBuffers. Returns null only during the first-frame
    /// window before the controller has been constructed.
    EmulationController* getEmulationController() { return emulation.get(); }

#if POM1_IS_WASM
    /** Taille framebuffer/canvas pour le prochain tour de boucle (hors plein écran navigateur). */
    void getWasmCanvasPixelSize(int& outW, int& outH) const
    {
        outW = wasmCanvasPixelW;
        outH = wasmCanvasPixelH;
    }
    bool isWasmFullscreen() const { return fullscreen; }
#endif

private:
    // Pom1 Apple I Hardware.
    //
    // DECLARATION ORDER IS LOAD-BEARING — `screen` first, `emulation` second,
    // because members die in reverse order and `emulation` outlives nothing.
    // The EmulationController holds a RAW pointer to the screen (it is
    // constructed with `screen.get()` and installs it as Memory's
    // DisplayDevice), and its destructor is the ONLY place the emulation
    // thread is stopped — `~MainWindow_ImGui` does not halt the CPU, and
    // `destroyPom1()` only hands textures back. Declared the other way round,
    // ~Screen_ImGui ran while the emulation thread was still executing, and
    // any `$D012` write in the slice still in flight called `onChar()` on a
    // half-destroyed object — locking its `bufferMutex` after that mutex had
    // been destroyed. Same discipline as `Memory.h`'s AudioDevice-after-its-
    // AudioSources rule, for the same reason. Do not reorder these two.
    std::unique_ptr<Screen_ImGui> screen;
    // Audio seam handed in by main() (nullptr = the controller's Memory builds
    // its own device). Stored because the controller is created in the ctor
    // body, after the member initialiser list has run.
    pom1::IAudioService* injectedAudio_ = nullptr;
    std::unique_ptr<EmulationController> emulation;

    // Universal shader CRT post-process (opt-in). Master ON/OFF + shared knob
    // set drive a per-framebuffer effect stack (text screen + GEN2/TMS/GT-6144
    // cards). Owned here; the screen + hardware windows route their framebuffer
    // draws through it. Persisted under ini/ui.settings (crt_* keys).
    pom1::Pom1CrtEffects crtEffects;
    std::unique_ptr<MemoryViewer_ImGui> memoryViewer;
    // Memory Viewer 2-4 (Windows > Tools): a fixed pool, each a registry row —
    // ImGui, the ini and the dock layout all key a window on its NAME.
    std::array<std::unique_ptr<MemoryViewer_ImGui>, 3> moreViewers_;
    bool showMemoryViewer2 = false, showMemoryViewer3 = false, showMemoryViewer4 = false;
    static constexpr bool MainWindow_ImGui::* kMoreViewerShown[3] = {
        &MainWindow_ImGui::showMemoryViewer2, &MainWindow_ImGui::showMemoryViewer3, &MainWindow_ImGui::showMemoryViewer4};
    std::unique_ptr<MemoryViewer_ImGui> makeMemoryViewer(int instance);
    void feedMemoryViewer(MemoryViewer_ImGui& viewer);
    void renderMemoryViewerN(std::size_t i);
    void renderMemoryViewer2(); void renderMemoryViewer3(); void renderMemoryViewer4();
#if POM1_DEVTOOLS
    // Portable HGR Paint editor (hgrpaint/) + its POM1 host. Host is declared
    // first so it outlives the editor that holds a raw pointer to it.
    std::unique_ptr<Pom1HgrPaintHost> hgrPaintHost;
    std::unique_ptr<hgrpaint::HgrPaintEditor> hgrPaintEditor;
    // GEN2 HGR sprite editor reuses the same POM1 host (Pom1HgrPaintHost implements
    // hgrpaint::IHgrPaintHost), so no extra host is needed.
    std::unique_ptr<hgrsprite::HgrSpriteEditor> hgrSpriteEditor;
    std::unique_ptr<Pom1TmsPaintHost> tmsPaintHost;
    std::unique_ptr<tmspaint::TmsPaintEditor> tmsPaintEditor;
    // Sprite editor reuses the same POM1 host (Pom1TmsPaintHost implements
    // tmspaint::ITmsPaintHost), so no extra host is needed.
    std::unique_ptr<tmssprite::TmsSpriteEditor> tmsSpriteEditor;
    // Audio editors: beeper SFX (ACI 1-bit) + SID tracker, each with its POM1 host.
    std::unique_ptr<Pom1SfxHost> sfxHost;
    std::unique_ptr<sfxbeep::SfxEditor> sfxEditor;
    std::unique_ptr<Pom1SidHost> sidHost;
    std::unique_ptr<sidtrack::SidTrackerEditor> sidTrackerEditor;
#endif
    EmulationSnapshot uiSnapshot;
    
    // Window reference for keyboard callbacks
    GLFWwindow* window = nullptr;

#if POM1_IS_WASM
    int wasmCanvasPixelW = 1200;
    int wasmCanvasPixelH = 800;
#endif

    // Interface state
    bool showMemoryViewer = false;
#if POM1_DEVTOOLS
    bool showHGRPaintEditor = false;
    bool showHGRSpriteEditor = false;
    bool showTMSPaintEditor = false;
    bool showTMSSpriteEditor = false;
    bool showSfxEditor = false;         // Beeper SFX editor (ACI 1-bit)
    bool sfxEditorWasOpen_ = false;     // rising-edge guard: eject stream tape once on open
    bool showSidTracker = false;        // SID tracker
#endif
    bool showDebugger = false;
    bool showWatch = false;
    bool showDisassembly = false;
    bool showProfiler = false;
    bool showMemoryHeatmap = false;
    pom1::DebuggerPanels_ImGui debugPanels;   // DebugSession.h / WatchList.h / DisasmListing.h front end
    bool showRewindTimeline = false;   // State-rewind timeline / scrub panel
    bool showAbout = false;
    bool showSpecialThanks = false;
    bool showHardwareReference = false;
    bool showSoftwareReference = false;
    bool showShortcutsHelp = false;    // Help > Keyboard Shortcuts
    bool showWelcome = false;  // First-boot greeting panel next to the Apple 1 screen
    // Boot profile chooser: a full-viewport preset selector shown before any
    // other UI at startup when no explicit --preset was given. See
    // renderProfileChooser() / the boot gate in render().
    bool showProfileChooser = false;
    bool bootChooserDecided = false;
    // Tutorials (Help > Tutorials). Each opens its own non-blocking window.
    bool showTutorialIntegerBasic = false;
    bool showTutorialApplesoft = false;
    bool showTutorialMicroSD = false;
    bool showTutorialCassette = false;
    bool showTutorialModemBBS = false;
    bool showTutorialGT6144 = false;          // SWTPC GT-6144 Graphic Terminal
    bool showTutorialIECCard = false;         // P-LAB IEC daughterboard
    bool showTutorialPR40 = false;            // SWTPC PR-40 Printer
    bool showTutorialTMS9918 = false;         // P-LAB TMS9918 Graphic Card
    bool showTutorialA1IORTC = false;         // P-LAB A1-IO & RTC
    bool showTutorialSID = false;             // A1-SID / A1-AUDIO SE
    bool showTutorialGEN2HGR = false;         // Uncle Bernie's GEN2 HGR
    bool showTutorialCFFA1 = false;           // CFFA1 CompactFlash
    bool showTutorialJukeBox = false;         // P-LAB Juke-Box
    bool showTutorialTerminalCard = false;    // P-LAB Terminal Card (desktop)
    bool showTutorialKrusader = false;        // Briel Replica-1 Krusader assembler
    bool showScreenConfig = false;
    bool showCrtSettings = false;   // Settings → CRT Effects (shader sliders)
    bool showMemoryConfig = false;
    bool showLoadDialog = false;
    bool showLoadTapeDialog = false;
    bool showCassetteDeck = false;     // Realistic procedural cassette deck
    bool showMemoryMapGrid = false;
    bool showMemoryBar = false;
    bool showMemoryBarH = false;  // wide-short horizontal variant
    // Géométrie des Memory Map Bar pour persistance .ini quand la fenêtre
    // n'est pas soumise ce frame (ex. barre fermée au moment du save).
    ImVec2 memoryBarLastPos{};
    ImVec2 memoryBarLastSize{};
    bool   memoryBarLastGeomValid = false;
    ImVec2 memoryBarHLastPos{};
    ImVec2 memoryBarHLastSize{};
    bool   memoryBarHLastGeomValid = false;
    bool showSaveDialog = false;
    bool showSaveTapeDialog = false;
    bool showImageToApple1 = false;      // DevBench > Image to Apple-1 Text
    bool showLoadSnapshotDialog = false;
    bool showSaveSnapshotDialog = false;
    bool showGraphicsCard = false;
    // All texture handles are opaque pom1::Texture* — owned by the renderer
    // (PomRenderer.h). Created lazily by the matching renderXxx / ensureXxx
    // method, destroyed in releaseGLResources(). nullptr = not yet allocated.
    pom1::Texture* graphicsCardTexture = nullptr;
    pom1::Texture* aboutPhotoTexture = nullptr;
    int aboutPhotoWidth = 0;
    int aboutPhotoHeight = 0;
    bool aboutPhotoLoadTried = false;
    pom1::Texture* apple50LogoTexture = nullptr;
    int apple50LogoWidth = 0;
    int apple50LogoHeight = 0;
    bool apple50LogoLoadTried = false;
    pom1::Texture* appIconTexture = nullptr;
    int appIconWidth = 0;
    int appIconHeight = 0;
    bool appIconLoadTried = false;
    // ── Simple photo windows (Help → Photos) ────────────────────────────
    // Eight windows that differ only in title / file / size floor used to
    // carry an ensure<X>Texture() + render<X>PhotoWindow() pair each, plus
    // four members apiece — ~250 lines and 32 members of pure repetition.
    // They are now one table (kPhotoWindows) + one generic renderer, with the
    // per-window runtime state in photoState_. Only the `show` bools stay
    // named members: the menu toggles them and the per-preset layout ini
    // persists them by member, not by index.
    //
    // Collapsing the teardown into a loop also fixed a real leak: the Copson,
    // Happy-Woz and P-LAB-TMS9918 textures were never destroyed by
    // releaseGLResources() — three of eleven hand-written drop() calls had
    // simply been forgotten, which is the failure mode this shape prevents.
    enum PhotoWindowId {
        kPhotoWozJobs = 0,
        kPhotoWozJobsRect,
        kPhotoTmsBoard,
        kPhotoGen2Workbench,
        kPhotoWoz,
        kPhotoCopsonApple1,
        kPhotoHappyWoz,
        kPhotoPlabTms9918,
        kPhotoWindowCount
    };
    struct PhotoWindowDef {
        const char* title;   // ImGui window title, and the applyPendingLayout key
        const char* file;    // filename under pic/
        const char* label;   // human name for the log warning + "not found" text
        float       minW;    // size floor passed to SetNextWindowSizeConstraints
        float       minH;
        bool MainWindow_ImGui::* show;
    };
    struct PhotoWindowState {
        pom1::Texture* tex = nullptr;
        int  width = 0;
        int  height = 0;
        bool loadTried = false;
    };
    static const std::array<PhotoWindowDef, kPhotoWindowCount>& photoWindowDefs();
    std::array<PhotoWindowState, kPhotoWindowCount> photoState_{};
    void ensurePhotoTexture(int id);
    void renderPhotoWindow(int id);
    void renderSimplePhotoWindows();   // the whole family, one call

    bool showWozJobsPhoto = false;
    bool showWozJobsRectPhoto = false;
    bool showTmsBoardPhoto = false;
    bool showGen2WorkbenchPhoto = false;
    pom1::Texture* pr40MechPhotoTexture = nullptr;
    int pr40MechPhotoWidth = 0;
    int pr40MechPhotoHeight = 0;
    bool pr40MechPhotoLoadTried = false;
    pom1::Texture* keyboardPhotoTexture = nullptr;
    int keyboardPhotoWidth = 0;
    int keyboardPhotoHeight = 0;
    bool keyboardPhotoLoadTried = false;
    bool showKeyboardPhoto = false;
    // Sticky modifier state for the clickable keyboard-photo overlay. SHIFT and
    // CTRL latch on click and auto-release after the next character key.
    bool keyboardPhotoShift = false;
    bool keyboardPhotoCtrl = false;
    char keyboardPhotoLastKey = 0;  // last byte sent — REPT re-sends it.
    bool showWozPhoto = false;
    bool showCopsonApple1Photo = false;
    bool showHappyWozPhoto = false;
    bool showPlabTms9918Photo = false;
    bool showTMS9918 = false;
    pom1::Texture* tms9918Texture = nullptr;
    // Last framebuffer actually uploaded to tms9918Texture (288×216 incl. the
    // R7 border bands). Upload dirty-gate: the snapshot FB is memcmp'd against
    // this every frame and the GPU upload is skipped when identical — a static
    // TMS screen costs a ~249 KB compare (µs) instead of a texture upload.
    std::array<uint32_t, TMS9918::kFullWidth * TMS9918::kFullHeight> tms9918PixelBuf{};
    bool tms9918FbUploaded = false;   // force the very first upload (zeroed buf can match)
    bool showGT6144 = false;
    pom1::Texture* gt6144Texture = nullptr;
    std::array<uint32_t, GT6144::kWidth * GT6144::kHeight> gt6144PixelBuf{};
    // Same dirty-gate for the GT-6144: last uploaded copy + first-upload latch.
    std::array<uint32_t, GT6144::kWidth * GT6144::kHeight> gt6144UploadedBuf{};
    bool gt6144FbUploaded = false;
    // ImGui::GetTime() of the last real card-framebuffer change (GEN2 render()
    // returning true, TMS/GT dirty-gate miss). The adaptive-UI throttle keeps
    // full frame rate for a grace period after this instead of the old coarse
    // "card window open + CPU running" condition — a game sitting on a static
    // title screen now idles too, and the ~5 Hz idle floor re-runs the
    // detection so a resuming animation restores full rate within one tick.
    double lastCardFbChangeTime = 0.0;
    bool showIECCard = false;
    bool showWiFiModem = false;
    bool showTerminalCard = !POM1_IS_WASM;
    bool showTelemetry = false;           // dev telemetry side channel status window
    // Serial Monitor (telemetry) UI state — Phase A of the "POM1 Bench" (Arduino-
    // style in-app SDK). Accumulates the TX wire stream tapped by TelemetryPort
    // and drives synthetic inbound input. See TODO.md › POM1 Bench.
    std::vector<unsigned char> telemetryMonitorBytes;  // accumulated TX wire bytes (capped)
    std::vector<unsigned char> telemetrySchemaFrame;   // latched last schema-frame payload (survives buffer trim)
    std::string telemetryMonitorText;                  // cached hex/text rendering
    uint64_t telemetryLastTxTotal = 0;                 // last Snapshot.txTotal consumed
    bool telemetryMonitorHex = true;                   // hex dump vs raw-text view
    bool telemetryMonitorAutoScroll = true;
    bool telemetryMonitorDirty = false;                // rebuild text cache this frame
    char telemetrySendBuf[256] = {0};                  // Serial Monitor input line
    bool telemetrySendHex = true;                      // interpret input as hex bytes
    char telemetryLogPathBuf[256] = "telemetry_trace.bin";

    // "POM1 Bench" — the portable bench/CodeBench editor driven by a
    // Pom1BenchHost (cc65 toolchain, presets, CodeTank/loadBinary deploy). Both
    // are created lazily on first open. See bench/IBenchHost.h.
#if POM1_DEVTOOLS
    bool showBench = false;
    // Suppresses the DevBench-preset auto-load (open Bench + load asm starter)
    // when applyMachineConfig is being driven BY the Bench's own target picker.
    // Set true by Pom1BenchHost::onTargetSelected around its applyMachineConfig
    // call so the user's current sketch (especially C targets, which still map
    // to DevBench preset 0/1/2) is not overwritten by the asm starter.
    bool suppressDevBenchAutoload = false;
    std::unique_ptr<Pom1BenchHost>     benchHost_;
    std::unique_ptr<bench::CodeBench>  codeBench_;
#endif
    bool showPR40 = false;
    bool showA1IO_RTC = false;
    bool showJukeBox = false;
    JukeBox::Jumper jukeBoxJumper = JukeBox::Jumper::RAM16_ROM32;
    JukeBox::ChipMode jukeBoxChipMode = JukeBox::ChipMode::Flash;
    bool showCodeTankLibrary = false;
    /// ImGui::GetTime() deadline to queue 4000R after CodeTank library insert + hardReset; 0 = none.
    double codeTankPendingWozRunAt = 0.0;
    pom1::presets::PendingWozRun codeTankPendingWozRun_;   // revalidates it each frame
    /// Set from CodeTank Library insert — next TMS9918 Begin() uses SetNextWindowFocus().
    bool bringTms9918WindowToFront = false;
    bool showTMS9918Inspector = false;
    CodeTank::Jumper codeTankJumper = CodeTank::Jumper::Lower16;
    // UI mirror of EmulationController::isSiliconStrictMode(). Resynced from
    // applyMachineConfig() (preset-driven default = !fantasyPreset) and from
    // the Hardware menu toggle. Drives the Hardware menu checkbox state and
    // the STRICT/FANTASY status-bar tag.
    bool siliconStrictModeEnabled = true;
    bool cpuDecimalBugEnabled = true;     // NMOS decimal ADC/SBC bug (Silicon window): strict=on, fantasy=off
    // Silicon Strict Inspector window — opens from the Hardware menu just
    // below the timing toggle. Surfaces drop-diagnostics live + lets the
    // user pick faithful silicon profile toggles (VRAM/RAM cold-boot noise).
    bool showSiliconStrictWindow = false;
    bool vramNoiseOnResetEnabled = false;
    bool systemRamNoiseOnResetEnabled = false;
    bool dramRefreshEnabled = false;
    // Apple-1 display busy model ($D012 PB7) — see src/TerminalTiming.h.
    // Deliberately NOT part of the Silicon Strict master bundle: unlike the
    // knobs beside it, the phase-locked model is reasoned from Woz's
    // shift-register terminal rather than measured on one, so it stays an
    // individual opt-in that a preset never arms.
    bool displayFieldSyncEnabled = false;
    // Stress-test toggle (Silicon Strict Inspector → TMS9918): the frame flag
    // never registers, so unbounded WAIT_VBLANK polls hang. NOT armed by the
    // master switch. Mirrors TMS9918::frameFlagHostile / --tms-frameflag-hostile.
    bool tmsFrameFlagHostileEnabled = false;
    // UI mirror of Memory::isGen2RandomPowerOn(). Defaulted from !fantasyPreset
    // in applyMachineConfig (matches siliconStrictMode), surfaced as a single
    // "Random power-on state" checkbox in the Silicon Strict Inspector's GEN2
    // section. Gates the four GEN2 cold-boot uncertainties at once — see
    // Memory::setGen2RandomPowerOn for the full list.
    bool gen2RandomPowerOnEnabled = true;
    // Individual sub-knobs mirrored from EmulationController (kept in sync by
    // the SILICON STRICT inspector and the master button). The master flag
    // above is left in place for the toolbar/preset path; the 4 below are
    // what the inspector binds to.
    bool gen2RandomLatchEnabled        = true;
    bool gen2RandomFloatingBusEnabled  = true;
    bool gen2RandomScannerPhaseEnabled = true;
    bool gen2RandomDramNoiseEnabled    = true;
    // GEN2 HGR cosmetic monitor controls — per-window state, not silicon.
    int  gen2MonitorMode = 0;       // 0=Colour, 1=Green, 2=Amber, 3=Mono
    // 0=NTSC MAME (LUT), 1=Composite OpenEmulator CPU. Default = OpenEmulator
    // composite (the more faithful NTSC decode). NB: GraphicsCard's OWN member
    // default stays MameLut so the headless golden dump (--dump-gen2-frame builds a
    // fresh GraphicsCard) and gfx_regress_gen2 keep their MAME-LUT reference image.
    int  gen2RenderMode  = 1;
    float gen2PhosphorPersistence = 0.0f;
    float gen2ScanlineAlpha = 0.0f;
    // UI mirror of Memory::isOutOfRangeStrictMode(). Resynced from the same
    // snapshot the Memory Settings dialog reads (uiSnapshot.oorStrictMode).
    // Armed/disarmed by the master Strict/Fantasy switch.
    bool oorStrictModeEnabled = false;
    // POM1's OWN fullscreen (Display Settings checkbox → glfwSetWindowMonitor,
    // or emscripten_request_fullscreen under WASM). It does NOT cover macOS'
    // native fullscreen space — always ask osWindowIsFullscreen() when the
    // question is "does the window currently fill the screen?".
    bool fullscreen = false;
    // --fullscreen (kiosk): keep the OS window fullscreen across preset
    // switches, since every applyBootConfig()/loadPresetLayout() restores the
    // geometry the preset saved. Cleared as soon as the user unticks Settings ▸
    // Fullscreen, so the escape hatch still works, and NOT written back into
    // the preset's .size file (a CLI flag must not rewrite a saved layout).
    bool cliForcedFullscreen_ = false;
    // Pending re-expansion of the Apple 1 Screen window over the whole display.
    // Armed by armFullscreenScreenExpand() from the fullscreen transition in
    // render(), a preset switch landing in a fullscreen session, and a layout
    // reset while fullscreen. The timing rule (settle on DisplaySize rather
    // than count frames, and why) lives in FullscreenExpand.h, tested headless.
    pom1::FullscreenExpandSettler fullscreenExpand_;
    void armFullscreenScreenExpand();
    // Set while AppKit animates OUT of a native fullscreen space, holding the
    // ImGui timestamp of the toggleFullScreen: request (<0 = idle). The style
    // mask stays set for the whole animation, so osWindowIsFullscreen() would
    // keep reporting fullscreen and re-tick the Settings checkbox on the very
    // next frame; a second click would then hand AppKit another toggle and put
    // the window straight back into the space. Also a timeout, so a missed
    // completion cannot wedge the checkbox permanently. The arbitration itself
    // (what the box shows, when the latch retires, what a click means) is pure
    // and lives in LayoutDecisions.h, along with the timeout — this member is
    // only where the value is kept between frames.
    double macNativeExitRequestedAt_ = -1.0;

    // ── Interface zoom ────────────────────────────────────────────────────
    // uiScale_ is the USER zoom (Settings ▸ Interface zoom, persisted
    // `ui_scale`); uiDpiScale_ is the monitor content scale reported by the
    // windowing system, applied only while uiHiDpiAuto_ is on. The effective
    // zoom is their product and it scales the WHOLE interface — ImGui geometry
    // via ImGuiStyle::ScaleAllSizes(), fonts via FontScaleMain/FontScaleDpi,
    // POM1's own toolbar/status bands via detail::uiPx(). Everything goes
    // through applyUiTheme(), which rebuilds the style from scratch because
    // ScaleAllSizes() is cumulative.
    bool  uiHiDpiAuto_ = true;
    float uiScale_     = 1.0f;
    float uiDpiScale_  = 1.0f;
    // Ratio by which the FLOATING windows still have to be rescaled, applied at
    // the top of the next render(). ScaleAllSizes only scales the style, not
    // window rects — without this a floating window keeps its old pixel size
    // and clips its now-larger contents. 1.0 = nothing pending. Only an
    // explicit zoom/DPI change queues a ratio: at boot the geometry restored
    // from ini/ was already saved at the current zoom.
    float uiPendingWindowScale_ = 1.0f;

    // ── Global (not per-preset) UI settings — ini/ui.settings ──────────────
    // Theme + HiDPI scale choice persist across sessions and presets. Loaded
    // lazily on the first render() frame (needs a live ImGui context), saved
    // whenever the user changes one of them. On WASM the file lives under the
    // IDBFS-backed ini/ mount, so it survives page reloads too.
    int  uiTheme_ = 0;              // 0=Dark (default) 1=Light 2=High contrast
    bool uiIdleThrottle_ = true;    // adaptive UI rate (P2-D) — Display Settings toggle
    bool uiSettingsLoaded_ = false;
    void applyUiTheme(int theme);
    void loadUiSettings();
    void saveUiSettings();

    /// Set the user zoom (clamped to detail::kUiScaleMin..Max) and re-apply the
    /// theme. Does nothing when the value is unchanged — re-theming every frame
    /// would rebuild the whole style for nothing.
    void setUiScale(float scale);
    /// Poll the windowing system's content scale and re-apply the theme when it
    /// moved (monitor change, OS scale change). No-op while Auto is off.
    void syncUiDpiScale();

    // ── Layout autosave state (maybeAutosaveLayout) ────────────────────────
    float layoutDirtyForSeconds_ = -1.0f;  // <0 = clean, else time since last change
    uint64_t lastPresenceHash_ = 0;        // FNV of the show* presence bitset
    bool presenceHashValid_ = false;

    // ── UI keyboard-navigation mode (F10) ──────────────────────────────────
    // While ON, ImGui gets full keyboard navigation (Tab/arrows/Space/Enter)
    // and the Apple-1 stops receiving typed keys; F10 toggles back. Gamepad
    // navigation is always on (it never conflicts with the Apple-1 keyboard).
    bool uiNavMode_ = false;
    void setUiNavMode(bool on);

    // ── Startup profile preference — ini/startup ──────────────────────────
    // Startup boot preference (ini/startup). Three states drive render()'s boot
    // gate; CLI --preset always wins over all of them:
    //   * no file            → DEFAULT: boot POM1 Fantasy (the last preset).
    //   * auto=1, preset=N    → boot preset N (the chooser's "always start" box).
    //   * chooser=1           → show the profile chooser at startup (opt-in).
    static bool readStartupPreset(int& presetIndex);   // true = auto-boot a preset
    static bool startupShowsChooser();                 // true = chooser=1 in ini/startup
    static void writeStartupPreset(int presetIndex);   // -1 = clear (→ Fantasy default)
    static void writeStartupChooser(bool showChooser); // true = chooser=1, false = clear

    // Keyboard input
    bool keyboardAutorepeat = false;  // default off: TTL keyboard has no repeat
    bool nextCharIsRepeat = false;    // set by handleGlfwKey, consumed by handleGlfwChar

    // Machine preset layout: pending window repositioning
    struct PendingWindowPlacement {
        std::string name;
        ImVec2 pos;
        ImVec2 size; // (0,0) = don't change size
    };
    std::vector<PendingWindowPlacement> pendingLayout;
    // >0 while a layout reset is in flight: applyPendingLayout uses
    // ImGuiCond_Always (forcing live windows back to the factory positions)
    // instead of FirstUseEver, for this many frames. Cleared per-frame.
    int layoutResetForceFrames = 0;
    int windowedWidth = 1200;
    int windowedHeight = 800;
    int windowedPosX = 100;
    int windowedPosY = 100;
    
    // CPU execution state
    bool cpuRunning = false;
    bool stepMode = false;
    int executionSpeed = POM1_CPU_CYCLES_PER_FRAME_1X_60HZ; // ~1.022727 MHz @ 60 fps
    
    // Status
    std::string statusMessage;
    float statusTimer = 0.0f;

    // Pom1 functions
    void createPom1();
    void destroyPom1();

    // Menu functions
    void renderMenuBar();
    void renderToolbar();
    void renderStatusBar();

    // Docking (MainWindow_Dock.cpp) --------------------------------------
    // Host window + DockSpace occupying everything between the toolbar band
    // and the status bar band. Called once per frame from render(), BEFORE
    // any dockable window's Begin(), and returns the dockspace node id.
    ImGuiID renderDockSpace();
    // Builds the factory dock layout (Apple 1 screen central, video cards to
    // its right, inspectors right/bottom) into `dockspaceId`. Only invoked
    // when the incoming layout carries no [Docking][Data] for that node —
    // i.e. a fresh profile, a legacy pre-docking ini, or a layout reset.
    void buildDefaultDockLayout(ImGuiID dockspaceId);
    // Set by applyMachineConfig / the layout reset so the next
    // renderDockSpace() re-runs buildDefaultDockLayout even if a node exists.
    bool wantDockLayoutRebuild = false;
    
    // Dialog functions
    void renderAboutDialog();
    void ensureAboutPhotoTexture();
    void ensureApple50LogoTexture();
    void ensureAppIconTexture();
    void ensureKeyboardPhotoTexture();
    void renderKeyboardPhotoWindow();
    void sendKeyboardPhotoKey(int keyIndex);
    void ensurePR40MechPhotoTexture();
    void renderSpecialThanksWindow();
    void renderHardwareReferenceWindow();
    void renderSoftwareReferenceWindow();
    void renderShortcutsHelpWindow();
    void renderWelcomeWindow();
    void renderTutorialIntegerBasicWindow();
    void renderTutorialApplesoftWindow();
    void renderTutorialMicroSDWindow();
    void renderTutorialCassetteWindow();
    void renderTutorialModemBBSWindow();
    void renderTutorialGT6144Window();
    void renderTutorialPR40Window();
    void renderTutorialTMS9918Window();
    void renderTutorialA1IORTCWindow();
    void renderTutorialSIDWindow();
    void renderTutorialGEN2HGRWindow();
    void renderTutorialCFFA1Window();
    void renderTutorialJukeBoxWindow();
    void renderTutorialTerminalCardWindow();
    void renderTutorialKrusaderWindow();
    void renderTutorialIECCardWindow();
    void renderIECCardWindow();
    void renderDebugDialog();
    void renderRewindTimelineWindow();
    void renderScreenConfigDialog();
    void renderCrtSettingsWindow();   // Settings → CRT Effects (shader sliders)
    void renderMemoryConfigDialog();
    void renderLoadDialog();
    void renderLoadTapeDialog();
    void renderCassetteDeckWindow();
    struct MemRegion { uint16_t start, end; ImU32 color; const char* label; };
    std::vector<MemRegion> buildMemoryRegions();
    void renderMemoryMapGridWindow();
    void renderMemoryBarWindow();
    void renderMemoryBarHorizontalWindow();
    void renderSaveDialog();
    void renderSaveTapeDialog();
    void renderImageToApple1Window();
    void renderLoadSnapshotDialog();
    void renderSaveSnapshotDialog();
    void renderGraphicsCardWindow();
    void renderTMS9918Window();
    void renderTMS9918InspectorWindow();
    void renderGT6144Window();
    void renderWiFiModemWindow();
    void renderTerminalCardWindow();
    void renderTelemetryWindow();
#if POM1_DEVTOOLS
    void renderBenchWindow();   // thin delegator → codeBench_->render()
    void ensureBench();         // lazy-create benchHost_ + codeBench_
#endif
    void renderA1IO_RTCWindow();
    void renderJukeBoxWindow();
    void renderCodeTankLibraryWindow();
    void renderPR40Window();
    void renderSiliconStrictWindow();

    // Action functions
    void loadMemory();
    void saveMemory();
    void loadTape();
    void saveTape();
    void loadSnapshot();
    void saveSnapshot();
    // Input movies (InputMovie.h): record to movies/, replay from a file.
    void toggleInputMovieRecording();
    void saveMovieTake();
    void runQuickSlot(pom1::QuickSlot request);   // Ctrl+Alt+digit (QuickSlots.h)
    void playInputMovie();
    bool startInputMoviePlayback(const std::string& path, std::string& error);
    // Side-effect bundle shared by the native-picker fast path and the ImGui
    // fallback dialog: load the file, auto-enable matching cards based on the
    // source directory (Graphic HGR/, sdcard/, SOUND SID/, ...), update the
    // Memory Map regions, refresh symbols, and emit a status message. For
    // binary loads `address` is the destination; for hex dumps the address
    // comes from the file (pass 0). Returns true on success.
    bool performMemoryLoad(const std::string& path, int fileType, uint16_t address);
    // Unplug every enabled ROM/IO storage card (microSD, CFFA1, CodeTank,
    // Juke-Box, A1-IO/RTC) so a graphic-card program can load into clean RAM.
    // The multiplexing-Fantasy preset plugs several at once and their bus
    // windows ($2000-$BFFF) shadow a GEN2/GT6144 program loaded there — reads
    // return the ROM, the program never runs → black screen. A graphic-card
    // program is mutually exclusive with all of them under Parmigiani's
    // one-board rule, so this runs BEFORE the load (a single clean load; the
    // program never executes shadowed). Returns the display names unplugged,
    // empty when none were. See FileDialogs.
    std::vector<std::string> evictStorageCards();
    // software/ sub-directory of the single active "content" card (reverse of
    // performMemoryLoad's auto-enable map), or "" when ambiguous (0 or ≥2 cards).
    // Seeds the Load/Save Memory picker into the right folder. See FileDialogs.
    std::string memoryContextSubdir() const;
    // Drain the drag-and-drop queue: route the dropped path to the same action
    // the matching File menu entry would have run (hex dump / binary / snapshot
    // / cassette / .d64), picked from the extension. Called once per frame from
    // render(), NOT from the GLFW callback — see queueDroppedFiles.
    void processDroppedFiles();
    // Paths dropped on the window since the last frame. Filled by the GLFW
    // callback, consumed by processDroppedFiles.
    std::vector<std::string> droppedFiles_;
    void pasteCode();
    // Feed text through the Apple-1 keyboard FIFO (CR-normalised, printable,
    // capped at 4096). Public: the WASM browser-paste hook (pom1_paste_text in
    // main_imgui.cpp) calls it from outside the class; desktop Ctrl+V uses it too.
public:
    void pasteText(const char* text);

    /// Drag-and-drop: record the paths GLFW just handed us. Called from the
    /// GLFW drop callback, which fires inside glfwPollEvents — OUTSIDE the ImGui
    /// frame and before the emulation snapshot of the tick. Loading there would
    /// mutate window flags and card state mid-poll, so the work is deferred to
    /// processDroppedFiles() at the top of the next render().
    void queueDroppedFiles(const char** paths, int count);

    /// CLI `--fullscreen`: open (and stay) fullscreen on the primary monitor.
    /// Call once, right after construction — render() applies it on the frame
    /// after the boot preset has restored its own geometry, and re-applies it
    /// if a later preset switch drops back to windowed.
    void requestCliFullscreen() { cliForcedFullscreen_ = true; }
private:
    /// Move the OS window in/out of fullscreen on the primary monitor, keeping
    /// the windowed rect in windowedPos*/windowed{Width,Height} so leaving
    /// fullscreen lands where the user left it. No-op on WASM (the browser owns
    /// fullscreen — see the Settings checkbox) and headless.
    void setOsFullscreen(bool on);

    void quit();
    void reset();
    void hardReset();
    void debugCpu();
    void configScreen();
    void configMemory();
    void about();
    void copyBugReport();    // Help > Report a Bug (BugReport.h)
    void applyMachineConfig(int presetIndex);
    void loadIncomingLayout(int presetIndex);   // the ImGui half; never inside a frame
    int deferredLayoutPreset_ = -1;             // set by applyMachineConfig when a frame is open
    // Settings > Layouts (UserLayouts.h): "Previous layout" and the personal ones.
    std::string deferredUserLayout_;            // a layout file to load between two frames ("" = none)
    char layoutName_[48] = "";
    void keepPreviousLayout();                  // what is on screen becomes "Previous layout"
    void applyUserLayout(const std::string& slug);
    void loadDeferredUserLayout();              // never inside a frame
    void drawLayoutsMenu();
    std::vector<std::string> showAtStart_;
    // ── Command palette (F9) ──────────────────────────────────────────────
    // Derived, never declared: its entries are built each frame from
    // windowRegistry(), pom1::shortcuts::kBindings and kMachinePresets[], so a
    // new window or profile appears in it the moment it exists. The matching and
    // ranking are pure (CommandPalette.h, pinned by command_palette_smoke); what
    // lives here is the popup and carrying the choice out.
    bool showCommandPalette = false;
    char paletteQuery_[96] = {0};
    int  paletteCursor_ = 0;            ///< highlighted row among the ranked ones
    bool paletteFocusPending_ = false;  ///< take keyboard focus on the frame it opens
    std::vector<pom1::palette::Entry> buildPaletteEntries() const;
    void openCommandPalette();
    void runPaletteEntry(const pom1::palette::Entry& e);
    void renderCommandPalette();

    /// Copy a decided silicon-fidelity bundle into the UI's own flags and push
    /// it to the running machine. The DECISION is pure and lives in
    /// PresetDecisions.h; this is the only place that carries it out, so the
    /// preset path and the Silicon Strict master button cannot state it twice.
    /// `pushToEmulation` is false on the preset path, where the same values
    /// already ride in the CardConfigurationRequest.
    void applySiliconFidelity(const pom1::presets::SiliconFidelity& f,
                              bool pushToEmulation = false);
    // Boot helpers: applyBootConfig applies a preset then layers the CLI
    // overrides on top (the former first-frame block); called either from the
    // boot gate (explicit --preset) or when the profile chooser is picked.
    void applyBootConfig(int presetIndex);
    void applyBootCliOverrides();
    void renderProfileChooser();
    // Boot straight into a graphical language environment from the chooser
    // (Applesoft-on-video or LOGO on GEN2 HGR / TMS9918). Unlike a plain machine
    // preset these are DevBench "targets": cold-start the in-ROM interpreter on
    // the matching graphics card and drop its starter demo into the Bench editor.
    // benchLang / benchMachine are the DevBench New-dialog axes (resolved via
    // Pom1BenchHost::targetFor so a kP1Targets[] reorder can't desync this).
#if POM1_DEVTOOLS
    void launchLanguageFromChooser(int benchLang, int benchMachine);
    // Open a pixel-art editor straight from the chooser: plug the matching
    // graphics machine (GEN2 HGR or TMS9918) and raise its Paint editor window.
    void launchPaintEditorFromChooser(bool tms);
    // Open an audio editor straight from the chooser: boot a plain Apple-1, plug
    // the matching sound card (ACI beeper or A1-SID) and raise its editor window.
    void launchAudioEditorFromChooser(bool sid);
#endif
    // Boot a CodeTank release cartridge from the chooser's Play column: TMS9918
    // preset, then the picked cart/jumper as a second transaction + auto-4000R.
    void launchGameFromChooser(int game);
    // Open (or amend) the pending card-configuration transaction and return the
    // request to write into. EVERY write to stagedCardConfiguration must go
    // through here — see pom1::StagedCardConfiguration for why. Seeds a fresh
    // transaction from the live machine read back off EmulationController.
    pom1::CardConfigurationRequest& stageCardConfiguration();

    /// The topology the UI DISPLAYS: the staged target while a transaction is
    /// open, the machine's published set otherwise. Every "is this card
    /// plugged?" the UI asks must come through here rather than through a
    /// member of its own — the mirror booleans this replaces were a second
    /// copy of the machine's state, and a second copy is a thing that can
    /// disagree. The decision itself is pure and pinned
    /// (pom1::StagedCardConfiguration::effectiveCards, §7 of its smoke test).
    pom1::CardSet currentCards() const
    {
        return stagedCardConfiguration.effectiveCards(uiSnapshot.cards);
    }
    bool cardPlugged(pom1::CardId card) const { return currentCards().contains(card); }

    /// Plug or unplug a card NOW (the immediate path, as opposed to staging it
    /// into a transaction), then re-read the machine so the rest of this frame
    /// sees what the command actually did.
    ///
    /// That second half is what lets the mirror booleans go. A plug cascades —
    /// Parmigiani evictions, daughterboards — and the UI used to keep up by
    /// hand-writing the mirrors of every card the machine was about to evict
    /// ("mirror UI", "sync UI", "mutual exclusion"), which is a second copy of
    /// a rule that already lives in CardTopology. Asking the machine again
    /// costs one snapshot copy per user click and cannot disagree with it.
    void setCardPlugged(pom1::CardId card, bool plugged);

    /// Same for the GEN2 HGR card, which attaches through its framebuffer
    /// rather than through the generic card path.
    void plugGen2(bool attached);
    void applyPendingCardConfiguration();
    void applyPendingLayout(const char* windowName);
    // Restore every window (and the main OS window) to the active preset's
    // factory layout, discarding ini/imgui_preset_NN.ini + .size. Settings menu.
    void resetActivePresetLayout();
    // Same, but for ALL presets: wipes every ini/*.ini + .size, re-seeds the
    // factory files, and resets the active preset live. Settings menu.
    void resetAllPresetLayouts();
    // Default OS-window size for a preset (layout bounding box, floored at the
    // POM1 Fantasy frame). Shared by applyMachineConfig + resetActivePresetLayout.
    void defaultOsWindowSize(int presetIndex, int& outW, int& outH) const;
#if POM1_IS_WASM
    // WASM canvas pixel size for a preset. Like defaultOsWindowSize but WITHOUT
    // the Fantasy floor, so each profile's canvas shrinks/grows to its own
    // declared layout extent. Computed once per profile change in
    // applyMachineConfig (never per-frame) — the main loop then pushes
    // wasmCanvasPixelW/H to the #canvas element.
    void computeWasmCanvasSize(int presetIndex, int& outW, int& outH) const;
#endif

    // CPU execution functions
    void startCpu();
    void stopCpu();
    // Single-step one instruction; returns the post-step PC label
    // ("PC: 0x1234"). Menu/F7 callers ignore the return; the DevBench
    // toolbar surfaces it so a step on a graphics target still confirms.
    std::string stepCpu();
    // Step over: single-step, but run a JSR's subroutine to completion.
    void debugGo(pom1::debug::Verb verb, uint16_t address);
    pom1::DebuggerPanels_ImGui::Host debugHost();
    void renderWatchWindow();
    void renderDisassemblyWindow();
    void renderProfilerWindow();
    void renderMemoryHeatmapWindow();
    void updateCpuExecution(float deltaTime);
    
    // Utility functions
    /// Remove loaded ROM/program regions that overlap the Juke-Box expansion
    /// window ($4000-$BFFF) so the Memory Map matches the card.
    void evictMemoryMapRegionsForJukeBox();

    // ---- Parmigiani's "one board at a time" rule enforcement ----
    // Returns the list of currently-active Parmigiani conflicts as
    // human-readable strings (e.g. "GEN2 HGR ↔ A1-IO RTC ($2000-$200F)").
    // Empty when the plugged-card combo is silicon-valid. Used by the
    // Silicon Strict Inspector for the "Active conflicts" section and
    // by the strict-mode master switch to decide what to auto-unplug.
    std::vector<std::string> listParmigianiConflicts() const;
    // Auto-unplugs the secondary card in every active conflict (deterministic
    // priority order — see implementation). Returns a description of what
    // was unplugged so callers can echo it via setStatusMessage. No-op when
    // no conflicts are active.
    std::string resolveParmigianiConflicts();
    // Returns true when the requested stable card identity would create a
    // new conflict against the currently
    // plugged cards. Used to gate MenuItem / toolbar toggles in strict mode.
    bool wouldCreateConflict(pom1::CardId card) const;
    // Inline gate for MenuItem / toolbar handlers. When the user asks for a
    // plug that silicon-strict mode forbids (per wouldCreateConflict), emit a
    // status message and answer true — REFUSED — so the caller skips the
    // command and its side effects. Nothing is reverted: the caller's flag is
    // a local read from currentCards(), and the machine was never told.
    bool gateStrictPlug(pom1::CardId card, bool requested);

    void setStatusMessage(const std::string& message, float duration = 3.0f);
    void updateStatus(float deltaTime);
    std::string disassemble(uint16_t pc, int& instrLen);

    // Load dialog state (non-static, reset on open)
    struct LoadDialogState {
        char filePath[512] = "";
        char addressStr[8] = "0280";
        int fileType = 1;
        std::vector<std::string> dirList;
        std::vector<std::string> fileList;
        bool filesScanned = false;
        std::string softAsmRoot;
        std::string currentDir;
        // When true the native picker already chose a binary file and the
        // ImGui dialog only needs to prompt for the destination address (no
        // file list, no type radio). Cleared on close.
        bool addressPromptOnly = false;
        void reset() {
            filePath[0] = '\0';
            snprintf(addressStr, sizeof(addressStr), "0280");
            fileType = 1;
            dirList.clear();
            fileList.clear();
            filesScanned = false;
            softAsmRoot.clear();
            currentDir.clear();
            addressPromptOnly = false;
        }
    };
    LoadDialogState loadDlg;

    /// Where the built-in browser was last used successfully. It survives
    /// loadDlg.reset() on purpose: that browser can now leave POM1's packaged
    /// data directory (it could not, which is why a file of one's own was
    /// unreachable on any box without a usable native picker), and returning to
    /// the read-only /tmp AppImage mount on every open would make the escape
    /// route a chore rather than a fix. Not persisted across sessions -- the
    /// per-preset ini is about window layout, not about someone's last folder.
    std::string lastBrowseDir_;

    // Snapshot save/load dialog state. Populated on each open: the load
    // path scans `snapshots/` for `.snap` files; the save path pre-fills a
    // timestamped filename. See SnapshotIO.h for the file format and
    // Memory::saveSnapshot for the list of state currently captured.
    struct SnapshotDialogState {
        char filename[256] = "";
        std::vector<std::string> snapList;
        bool listScanned = false;
        std::string snapshotsRoot;     // absolute path of snapshots/
        std::string statusMessage;     // last error/info shown inside the dialog
        bool movieMode = false;        // the same dialog, choosing an input movie in movies/
        void reset() {
            movieMode = false;
            filename[0] = '\0';
            snapList.clear();
            listScanned = false;
            snapshotsRoot.clear();
            statusMessage.clear();
        }
    };
    SnapshotDialogState snapshotDlg;
    uint8_t lastMovieState_ = 0;       // to announce a replay's verdict once

    // Loaded program/ROM regions (shown in Memory Map)
    struct LoadedRegion {
        std::string name;
        uint16_t start;
        uint16_t end;
    };
    std::vector<LoadedRegion> loadedPrograms;
    std::vector<LoadedRegion> loadedRoms; // ROMs loaded by presets (BASIC, Krusader, etc.)
    int presetRamKB = 32;                 // Usable RAM for current preset (display only)
    int defaultPresetIndex = -1;          // -1 = last preset (POM1)
    bool terminalCardOverride = false;    // --terminal: enable Terminal Card on top of any preset
    int  telemetryPortOverride = -1;      // --telemetry-port N: open dev telemetry side channel on localhost:N (-1 = off)
    std::string telemetryLogPath;         // --telemetry-log PATH: golden-trace file tap (implies enabling the port)
    std::string initialTapePath;          // --tape: explicit path (+ auto-play when set)
    bool initialTapeAutoPlay = false;     // --tape presses PLAY; default bundled cassette only loads, waiting for the user
    std::string saveTapePath;             // --save-tape: dump the deck's recording on clean shutdown
    pom1::TapeExportProfile saveTapeProfile = pom1::TapeExportProfile::Auto;  // --save-tape-profile
    bool cpuMaxSpeedOnBoot = false;       // --cpu-max: pin executionSpeed to MAX (1e6) on first frame
    std::optional<int> initialExecutionSpeed;              // --speed N (cycles/frame)
    std::vector<pom1::CliCardOverride> cardOverrides;      // --enable / --disable
    std::optional<pom1::SID::ChipModel>       sidChipOverride;    // --sid-chip
    std::optional<JukeBox::Jumper>      jukeBoxJumperOverride;   // --jukebox-jumper
    std::optional<JukeBox::ChipMode>    jukeBoxChipModeOverride; // --jukebox-chip
    std::optional<CodeTank::Jumper>     codeTankJumperOverride;  // --codetank-jumper
    std::string                         codeTankRomPathOverride; // --codetank-rom
    std::optional<bool>                 siliconStrictModeOverride; // --silicon-strict / --no-silicon-strict
    std::optional<bool>                 dramRefreshOverride;       // --dram-refresh / --no-dram-refresh
    std::optional<bool>                 displayFieldSyncOverride;  // --display-field-sync / --no-…
    std::vector<pom1::CliAction>        deferredCliActions; // phase-C queue
    bool deferredCliActionsConsumed = false;
    // applyMachineConfig() normally triggers emulation->hardReset() to wipe
    // RAM + reload default ROMs + reset every peripheral. But at boot the
    // first applyMachineConfig call runs RIGHT AFTER createPom1(), where
    // Memory::Memory()'s own initMemory() has already done all of that —
    // doing it again would load BASIC/WOZ/ACI/SD ROMs twice and start the
    // TerminalCard TCP server three times. Track whether we've already
    // applied a preset once so we can skip the redundant hardReset on
    // boot. Flipped to true by the first applyMachineConfig().
    bool presetAppliedOnce = false;
    // Tracks which preset's ini file is currently loaded. -1 = none loaded
    // yet. On every applyMachineConfig() call we first save this preset's
    // layout (if != -1) before swapping in the new one.
    int  activePresetIndex = -1;

    // One value object stages hardware intent while preset and CLI overrides
    // are composed, then commits it synchronously before control returns to the
    // CPU — no frame or wall-clock timer participates in hardware readiness.
    // Carrying cards and board options together keeps the GUI rail from
    // reconstructing a second, partly inconsistent topology beside
    // EmulationController. Open/commit rules, and why getting them wrong
    // unplugs the machine, live on the type itself.
    pom1::StagedCardConfiguration stagedCardConfiguration;
    bool composingBootConfiguration = false;
    bool stagedCassetteAudioActive = false;
    std::string stagedPresetTapePath;
    bool stagedPresetTapeForceProgramMode = false;
    bool stagedPresetTapeAutoPlay = false;

    struct TapeDialogState {
        char filePath[512] = "cassette.aci";
        pom1::TapeExportProfile exportProfile = pom1::TapeExportProfile::Auto;  // save only (TapeExport.h)
        std::vector<std::string> dirList;
        std::vector<std::string> fileList;
        bool filesScanned = false;
        std::string cassettesRoot;
        std::string currentDir;
        void setDefaultPath(const char* path) {
            strncpy(filePath, path, sizeof(filePath) - 1);
            filePath[sizeof(filePath) - 1] = '\0';
        }
        void rescan() { filesScanned = false; }
    };
    TapeDialogState loadTapeDlg;
    TapeDialogState saveTapeDlg;

    GraphicsCard graphicsCard;
    pom1::Gen2FieldPacer gen2Pacer;   // one emulated field per refresh (Gen2FieldRing.h)
    pom1::CassetteDeck_ImGui cassetteDeck;
    pom1::AsciiArtWindow_ImGui imageToApple1;   // AsciiArt.h front end

    // Keyboard shortcuts. The TABLE is pom1::shortcuts::kBindings (ShortcutTable.h,
    // pure data: label, command and autorepeat policy per row); this forwarder is
    // what puts a row's accelerator next to a menu item.
    static const char* shortcutLabel(int key, int mods = 0);
    /// Carry out one shortcut command. The key dispatcher and the command
    /// palette both go through here, so the effect of a command is written once.
    void runShortcutCommand(pom1::shortcuts::Command c);
};

#endif // MAINWINDOW_IMGUI_H
