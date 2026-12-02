// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// DebuggerPanels_ImGui — the debugger's windows, drawn.
//
// Draws and wires; decides nothing. What a breakpoint is, when a Step Over
// ends, which rows a listing shows and what a watch prints live in three pure
// headers with their own tests (DebugSession.h, DisasmListing.h, WatchList.h).
// Kept out of MainWindow_ImGui on purpose: that class is fourteen TUs already.

#ifndef POM1_DEBUGGER_PANELS_IMGUI_H
#define POM1_DEBUGGER_PANELS_IMGUI_H

#include "DebugSession.h"
#include "WatchList.h"
#include "SourceMap.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <functional>
#include <string>
#include <vector>

class EmulationController;
struct EmulationSnapshot;

namespace pom1 {

class SymbolTable;
struct Texture;

class DebuggerPanels_ImGui {
public:
    DebuggerPanels_ImGui();
    ~DebuggerPanels_ImGui();
    DebuggerPanels_ImGui(const DebuggerPanels_ImGui&) = delete;
    DebuggerPanels_ImGui& operator=(const DebuggerPanels_ImGui&) = delete;

    struct Host {
        EmulationController*     emulation = nullptr;
        const EmulationSnapshot* snapshot = nullptr;
        const SymbolTable*       symbols = nullptr;
        /// Continue / Step Over / Step Out / Run-to, through the main window so
        /// its own mirrors (step mode, deferred runs) follow.
        std::function<void(debug::Verb, uint16_t)> go;
        std::function<void(const std::string&)> status;
        /// Stop, single-step and hard reset, through the main window (its mirrors follow).
        std::function<void()> stop, step, reset;
        /// Open another window on an address: the listing, or the Memory Viewer.
        std::function<void(bool listing, uint16_t)> reveal;
    };

    /// Inside the CPU Debug Console: the cycle stopwatch, breakpoints and watchpoints.
    /// The CPU Debug Console's single command row: the run state in a slot that
    /// never changes width, then Run / Stop, Step, Over, Out, Back, Run Back,
    /// Reset — and, under it, why the machine stopped, when it did.
    void renderCommandRow(const Host& host);
    void renderBreakpoints(const Host& host);
    void renderRegisters(const Host& host);
    void renderInstructionStackLog(const Host& host);

    void renderWatchWindow(bool* open, const Host& host);
    void renderListingWindow(bool* open, const Host& host);
    void renderProfilerWindow(bool* open, const Host& host);
    /// Windows > Tools > Memory Heatmap. The recording runs only while the
    /// window is DRAWN: call heatmapFrame() at the top of EVERY frame, whatever
    /// that frame goes on to draw — it stops the recording once a frame went by
    /// without the window, so the CPU never pays for a map nobody sees.
    void renderHeatmapWindow(bool* open, const Host& host);
    void heatmapFrame(EmulationController& emulation);
    /// The map is on screen and not frozen: it fades with EMULATED time, so
    /// it needs frames even when nobody touches the mouse.
    bool heatmapLive() const;

    /// The watch list's settings form (ini/ui.settings, key `debug_watch`).
    std::string watchText() const { return watch_.text(); }
    void setWatchText(const std::string& text) { watch_.parse(text); }
    /// True once after the list was edited: the owner saves the settings.
    bool takeWatchDirty() { const bool d = watchDirty_; watchDirty_ = false; return d; }

    /// The listing's source lines: a cc65 debug file (ld65 --dbgfile) or an ACME
    /// report (acme -r), told apart by content (SourceMap.h). Returns the
    /// sentence for the status bar; a file that is neither changes nothing.
    std::string loadSourceMap(const std::string& path);

    /// Scroll the listing to an address (the profiler and the watch use it).
    void showInListing(uint16_t address) { listingFollowPc_ = false; listingAnchor_ = address; }

private:
    WatchList watch_;
    bool      watchDirty_ = false;
    char      watchAddr_[8] = "";
    int       watchFormat_ = 0;

    char bpAddr_[8] = "";
    int  bpCond_ = 0;
    char bpValue_[4] = "";
    int  bpIgnore_ = 0;
    char wpAddr_[8] = "";
    bool wpRead_ = false, wpWrite_ = true, wpUseValue_ = false;
    char wpValue_[4] = "";

    uint64_t cycleMark_ = 0;

    bool     listingFollowPc_ = true;
    uint16_t listingAnchor_ = 0;
    char     listingGoto_[8] = "";
    srcmap::Map sourceMap_;              // which source line an address came from
    std::string sourcePath_, sourceNote_;
    char        sourceField_[512] = "";

    double                 reportAt_ = -1.0;
    std::vector<uint32_t>  visits_;
    std::vector<uint64_t>  cycles_;
    std::vector<debug::Regs> history_;
    struct Heatmap;                               // the window's state, 1.8 MB, built on first use
    std::unique_ptr<Heatmap> heatmap_;
    struct FileCloser { void operator()(std::FILE* f) const { if (f) std::fclose(f); } };
    std::unique_ptr<std::FILE, FileCloser> traceFile_;
    uint64_t               traceLines_ = 0, traceDropped_ = 0;
    void drainTrace(const Host& host);
    std::vector<uint16_t>  hottest_;
};

} // namespace pom1

#endif // POM1_DEBUGGER_PANELS_IMGUI_H
