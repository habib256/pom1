// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// MainWindow_FileDialogs.cpp — load/save dialogs and the cassette control
// window. Includes the file browser used by Load Memory, the binary/hex
// auto-detect, and the hardware auto-enable heuristics that fire when the
// loaded file's directory hints at a card (Graphic HGR/, Graphic TMS9918/,
// Apple-1_TMS_CC65/, Graphic gt-6144/, NET/, a1io_rtc/, sdcard/).

#include "FileBrowserDecisions.h"
#include "Utf8Path.h"
#include "Logger.h"
#include "HexDumpFile.h"
#include "MainWindow_ImGui.h"
#include "SoftwareDirRules.h"
#include "MainWindow_Internal.h"
#include "ResourceLocator.h"
#include "NativeFileDialog.h"
#include "FileBytes.h"
#include "InputMovie.h"
#include "ProgramCardSniff.h"
#include "POM1Build.h"
#include "PomRenderer.h"

#include "imgui.h"

#include <GLFW/glfw3.h>

#include <cfloat>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <fstream>
#include <optional>
#include <system_error>
#include <vector>

namespace {
using namespace pom1::mainwindow::detail;

// Probe the standard data dirs (cwd-relative, like the rest of Memory.cpp)
// and return the canonical absolute path of the first hit. Empty when no
// candidate exists. Used to seed the native picker's starting directory so
// it lands inside the user's software/ or cassettes/ tree, not their $HOME.
// Resolve one of POM1's data directories ("software", "cassettes", …) through
// the single search order (`ResourceLocator.h`). This used to take a list of
// hand-written probes — "x", "../x", "../../x" — repeated at five call sites,
// which is exactly the drift that class exists to end: the picker would open
// on `software/` from the repo root and on nothing at all from `build/tests/`,
// and none of these lists knew about the packaged layouts.
std::string resolveDataDir(const char* name)
{
    return pom1::utf8(pom1::ResourceLocator::defaultLocator().findDirectory(name));
}

// Say, at the top of POM1's own dialog, why it is showing instead of the
// desktop's picker -- "nothing found, install zenity or kdialog" or "it could
// not start". Silent when the user chose POM1's browser. Logged once per
// session too, so a report from a box that never showed the desktop's dialog
// carries the reason in logs/pom1.log.
void nativePickerHint()
{
    const std::string hint = pom1::NativeFileDialog::unavailableHint();
    if (hint.empty()) return;
    static bool logged = false;
    if (!logged) {
        logged = true;
        pom1::log().warn("DIALOG", hint);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.75f, 0.35f, 1.0f));
    ImGui::TextWrapped("%s", hint.c_str());
    ImGui::PopStyleColor();
    ImGui::Separator();
}

// Append a context sub-directory to a resolved base dir, but only when that
// sub-directory actually exists on disk. `base` is a canonical absolute path
// (from resolveDataDir); `sub` is a plain folder name like "Graphic HGR" (or
// empty). Returns `base` unchanged when `sub` is empty or missing — so the
// picker never opens on a non-existent path.
std::string resolveMemoryDefaultDir(const std::string& base, const std::string& sub)
{
    if (base.empty() || sub.empty()) return base;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path candidate = pom1::fsPath(base) / pom1::fsPath(sub);
    if (fs::is_directory(candidate, ec)) return pom1::utf8(candidate);
    return base;
}

// The user's home directory, or "" when the environment does not say.
//
// The built-in browser needs it for the "Home" shortcut and for `~` expansion,
// and those exist because that browser is the ONLY picker on WASM and on a box
// whose zenity/kdialog POM1 cannot use -- where, before this, no file outside
// POM1's own packaged `software/` tree could be reached at all.
//
// Environment only, deliberately: no getpwuid, no SHGetKnownFolderPath. A
// caller that gets "" degrades to a browser with no Home button and a literal
// `~`, which is exactly what it had before, rather than to a wrong directory.
std::string homeDirectory()
{
#if defined(_WIN32)
    if (std::string p = pom1::envUtf8("USERPROFILE"); !p.empty()) return p;
    const std::string drive = pom1::envUtf8("HOMEDRIVE");
    const std::string path  = pom1::envUtf8("HOMEPATH");
    if (!drive.empty() && !path.empty()) return drive + path;
#else
    if (std::string p = pom1::envUtf8("HOME"); !p.empty()) return p;
#endif
    return std::string();
}

// "name.bin" → "bin" (lowercase). Empty when there's no extension.
std::string lowerExt(const std::string& path) { return pom1::lowerExtension(path); }

// Filter entry covering every Wozmon-hex extension (.txt/.hex/.apl/.mon —
// HexDumpFile.h owns the list). Built at call time so adding an extension there
// is enough; the label is generated so it can never drift from the list.
#if !POM1_IS_WASM
// Only the NATIVE pickers take a filter list; the browser build stays on POM1's
// in-process ImGui browser, which lists extensions from HexDumpFile.h directly.
pom1::FileFilter hexDumpFilter()
{
    pom1::FileFilter f;
    std::string label = "Hex dump / Woz monitor (";
    for (int i = 0; i < pom1::kHexDumpExtensionCount; ++i) {
        if (i) label += ", ";
        label += "*.";
        label += pom1::kHexDumpExtensions[i];
        f.extensions.push_back(pom1::kHexDumpExtensions[i]);
    }
    f.description = label + ")";
    return f;
}
#endif
}

// The software/ sub-directory matching the SINGLE active "content" card, or ""
// when zero or several are plugged (ambiguous → stay at the software/ root).
// This is the REVERSE of the auto-enable-by-source-dir mapping in
// performMemoryLoad(), and it used to be a second copy of that table; both
// directions now read pom1::softwaredir::kRules, which is where the exclusions
// live too (microSD's content is on the SD filesystem, not under software/).
std::string MainWindow_ImGui::memoryContextSubdir() const
{
    const char* dir = pom1::softwaredir::pickerDefaultDirectory(currentCards());
    return dir ? std::string(dir) : std::string();
}

void MainWindow_ImGui::loadMemory()
{
    loadDlg.reset();
#if !POM1_IS_WASM
    // Native picker path. WASM stays on the in-process ImGui browser (the
    // browser's <input type=file> can't fill a server-side filesystem path,
    // so the existing MEMFS browser is the only option there).
    if (pom1::NativeFileDialog::isAvailable()) {
        pom1::FileFilter hexOnly = hexDumpFilter();
        pom1::FileFilter all;
        all.description = "Apple-1 memory dumps (*.bin, *.txt, *.hex, *.apl, *.mon)";
        all.extensions = hexOnly.extensions;
        all.extensions.insert(all.extensions.begin(), "bin");
        std::vector<pom1::FileFilter> filters = {
            all,
            { "Binary (*.bin)", {"bin"} },
            hexOnly,
        };
        std::string defDir = resolveMemoryDefaultDir(
            resolveDataDir("software"),
            memoryContextSubdir());
        std::string picked;
        if (!pom1::NativeFileDialog::openFile(window, "Load Memory",
                                              defDir, filters, picked)) {
            // A Cancel is a Cancel. But a picker that could not RUN marks itself
            // unavailable (NativeFileDialog.cpp), and that must not read as "the
            // user changed their mind" — it used to, and File ▸ Load Memory then
            // did nothing whatsoever. POM1's own browser is always there, and it
            // says why it is showing (nativePickerHint).
            if (!pom1::NativeFileDialog::isAvailable()) showLoadDialog = true;
            return;
        }

        // Stash the chosen path so the same Load-button code path in
        // renderLoadDialog (auto-card-enable, symbol load, status message,
        // Memory Map regions, ...) runs unchanged.
        std::strncpy(loadDlg.filePath, picked.c_str(),
                     sizeof(loadDlg.filePath) - 1);
        loadDlg.filePath[sizeof(loadDlg.filePath) - 1] = '\0';

        const std::string ext = lowerExt(picked);
        if (ext == "bin") {
            // Binary blobs have no embedded address — pop a tiny ImGui
            // follow-up that only asks "where do you want to load it?".
            // renderLoadDialog honours addressPromptOnly by hiding the file
            // list + type radio.
            loadDlg.fileType = 0;
            loadDlg.addressPromptOnly = true;
            showLoadDialog = true;
            return;
        }
        // Hex dump (.txt/.hex/.apl/.mon) carries its own address; load it
        // straight away.
        loadDlg.fileType = 1;
        performMemoryLoad(picked, 1, 0);
        return;
    }
#endif
    // Fallback: existing ImGui browser (WASM, or zenity/kdialog missing).
    showLoadDialog = true;
}

void MainWindow_ImGui::queueDroppedFiles(const char** paths, int count)
{
    for (int i = 0; i < count; ++i)
        if (paths && paths[i] && paths[i][0]) droppedFiles_.emplace_back(paths[i]);
}

void MainWindow_ImGui::processDroppedFiles()
{
    if (droppedFiles_.empty()) return;
    // Take the whole batch and clear the queue FIRST: every branch below can
    // fail, and a path left in the queue would be retried on every frame.
    std::vector<std::string> batch;
    batch.swap(droppedFiles_);
    if (!emulation) return;

    // Only the first file is acted on. A drop carrying several programs has no
    // sensible meaning — each load re-plugs cards, evicts storage and resets the
    // Memory Map regions, so "load them all" would just leave the last one
    // standing on top of four disturbed machine states. Say so instead.
    const std::string path = batch.front();
    const std::string name = pom1::utf8(pom1::fsPath(path).filename());
    const std::string ext = lowerExt(path);

    std::error_code ec;
    if (std::filesystem::is_directory(pom1::fsPath(path), ec)) {
        setStatusMessage("Dropped a folder — drop a program, tape or snapshot file", 3.0f);
        return;
    }

    // The routing table mirrors the File menu one for one: whatever the matching
    // menu entry does with a path, dropping that path does too. Hex dumps go
    // through performMemoryLoad, so a drop from software/Graphic HGR/ still
    // auto-plugs GEN2, evicts the shadowing storage cards, loads the symbols and
    // registers the Memory Map regions — dropping is a shortcut for the picker,
    // never a second, thinner loading path.
    bool handled = true;
    if (pom1::AsciiArtWindow_ImGui::isImagePath(path)) {
        std::string err;
        if (imageToApple1.openImage(path, err)) showImageToApple1 = true;
        else setStatusMessage(err, 3.0f);
    } else if (pom1::isHexDumpPath(path)) {
        performMemoryLoad(path, 1, 0);
    } else if (ext == "bin") {
        // A raw binary carries no address. Same follow-up prompt the native
        // picker pops (renderLoadDialog honours addressPromptOnly).
        loadDlg.reset();
        std::strncpy(loadDlg.filePath, path.c_str(), sizeof(loadDlg.filePath) - 1);
        loadDlg.filePath[sizeof(loadDlg.filePath) - 1] = '\0';
        loadDlg.fileType = 0;
        loadDlg.addressPromptOnly = true;
        showLoadDialog = true;
    } else if (ext == "snap") {
        std::string err;
        if (emulation->loadSnapshot(path, err)) {
            emulation->copySnapshot(uiSnapshot);
            setStatusMessage("Loaded snapshot: " + name, 3.0f);
        } else {
            setStatusMessage(err.empty() ? "Error: cannot load snapshot" : err, 3.0f);
        }
    } else if (ext == "aci" || ext == "wav" || ext == "aiff" || ext == "aif" ||
               ext == "ogg" || ext == "mp3" || ext == "flac") {
        std::strncpy(loadTapeDlg.filePath, path.c_str(), sizeof(loadTapeDlg.filePath) - 1);
        loadTapeDlg.filePath[sizeof(loadTapeDlg.filePath) - 1] = '\0';
        std::string err;
        if (emulation->loadTape(path, err)) {
            emulation->copySnapshot(uiSnapshot);
            std::stringstream ss;
            ss << "Tape loaded: " << name << " ("
               << uiSnapshot.cassetteLoadedTransitionCount << " transitions)";
            setStatusMessage(ss.str(), 3.0f);
            showCassetteDeck = true;
        } else {
            setStatusMessage(err.empty() ? "Error: cannot load tape" : err, 3.0f);
        }
    } else if (ext == "d64") {
        // The 1541 lives on the IEC daughterboard, which rides on microSD's
        // spare VIA pins. Plugging it cascade-plugs microSD and evicts what
        // that displaces (CFFA1, Juke-Box, the CodeTank window) — all of it in
        // CardTopology, none of it repeated here any more. Only the windows,
        // which are the UI's own state, still need a word.
        if (!cardPlugged(pom1::CardId::Iec)) {
            setCardPlugged(pom1::CardId::Iec, true);
            if (!cardPlugged(pom1::CardId::CodeTank)) {
                showCodeTankLibrary = false;
                codeTankPendingWozRunAt = 0.0;
            }
        }
        if (emulation->mountIECDisk(path)) {
            showIECCard = true;
            setStatusMessage("1541 disk mounted: " + name, 3.0f);
        } else {
            setStatusMessage("Error: cannot mount " + name +
                             " (a .d64 must be 174 848 bytes)", 4.0f);
        }
    } else {
        handled = false;
        // Name what IS accepted rather than just refusing: the set is not
        // guessable (.apl and .mon are hex dumps, .po is NOT droppable because
        // the CFFA1 image is opened once at construction).
        setStatusMessage("Cannot drop " + name +
                         " — accepted: .txt .hex .apl .mon .tur .bin .snap "
                         ".aci .aiff .wav .mp3 .ogg .flac .d64", 5.0f);
    }

    if (handled && batch.size() > 1) {
        // Deliberately replaces the per-type message: one status line, and
        // "some of what you dropped was silently skipped" is the more urgent
        // half. "taken" rather than "loaded" because the .bin branch has only
        // opened its address prompt at this point.
        std::stringstream ss;
        ss << name << " taken — the other " << (batch.size() - 1)
           << " dropped file(s) were ignored (drop one at a time)";
        setStatusMessage(ss.str(), 4.0f);
    }
}

std::vector<std::string> MainWindow_ImGui::evictStorageCards()
{
    std::vector<std::string> evicted;
    if (!emulation) return evicted;
    // Unplug every enabled ROM/IO storage card. Each decodes a window somewhere
    // in $2000-$BFFF (see CLAUDE.md Memory map) that would shadow a graphic-card
    // program loaded there. Caller invokes this BEFORE the load so the program
    // executes once, in clean RAM — evicting AFTER a shadowed first load and
    // reloading corrupts programs that relocate their own code at runtime
    // (Buzzard Bait copies its engine to $8000 and installs a $9900 shim).
    if (cardPlugged(pom1::CardId::MicroSD)) {
        // Unplugging microSD cascade-drops the IEC daughterboard that rides on
        // its VIA — the machine does that, and setCardPlugged re-reads it, so
        // only the IEC window (UI state) is closed here.
        setCardPlugged(pom1::CardId::MicroSD, false);
        showIECCard = false;
        evicted.push_back("microSD");
    }
    if (cardPlugged(pom1::CardId::Cffa1)) {
        setCardPlugged(pom1::CardId::Cffa1, false);
        evicted.push_back("CFFA1");
    }
    if (cardPlugged(pom1::CardId::CodeTank)) {
        showCodeTankLibrary = false;
        // Disarm any pending cold-boot WOZ autorun, else it fires a 4000R
        // against a bus where CodeTank ROM is no longer mapped, disturbing the
        // just-loaded program. Every other CodeTank-disable site clears this.
        codeTankPendingWozRunAt = 0.0;
        setCardPlugged(pom1::CardId::CodeTank, false);
        evicted.push_back("CodeTank");
    }
    if (cardPlugged(pom1::CardId::JukeBox)) {
        showJukeBox = false;
        setCardPlugged(pom1::CardId::JukeBox, false);
        evicted.push_back("Juke-Box");
    }
    if (cardPlugged(pom1::CardId::A1IoRtc)) {
        showA1IO_RTC = false;
        emulation->setCardEnabled(pom1::CardId::A1IoRtc, false);
        evicted.push_back("A1-IO/RTC");
    }
    return evicted;
}

bool MainWindow_ImGui::performMemoryLoad(const std::string& path,
                                         int fileType, uint16_t address)
{
    // Commit any card-configuration transaction still open before touching
    // memory: the program about to load must not start running against a
    // half-composed machine (early writes to e.g. $CC00/$CC01 would vanish
    // into RAM). A no-op when nothing is staged, which is the usual case —
    // applyMachineConfig() commits its own transaction.
    applyPendingCardConfiguration();

    // Auto-enable hardware cards from the source directory. WHICH card, which
    // window, whether storage has to come off the bus first and what the status
    // line says are all one table now — pom1::softwaredir::kRules, which the
    // file picker also reads backwards (memoryContextSubdir). What stays here is
    // the two cards whose plug is not the generic one, and the one cascade the
    // UI has to notice.
    //
    // Storage cards unplugged to make room for a graphic-card program; reported
    // in the final status line.
    std::vector<std::string> evicted;
    // A folder POM1 does not know -- a developer's own, a drag and drop -- says
    // nothing, so ask the code: a program that reads the GEN2's soft switches
    // needs the GEN2, from wherever it was loaded (ProgramCardSniff.h).
    const pom1::softwaredir::Rule* rule = pom1::softwaredir::matchPath(path);
    std::optional<pom1::CardId> sniffed;
    if (!rule && (sniffed = pom1::cardsniff::cardAddressedByFile(path, fileType == 0)))
        rule = pom1::softwaredir::ruleForCard(*sniffed);
    if (rule) {
        const bool alreadyPlugged = cardPlugged(rule->card);
        if (!alreadyPlugged) {
            if (rule->card == pom1::CardId::Gen2) {
                // GEN2 attaches through its framebuffer rather than the generic
                // card path.
                emulation->setHgrFramebufferAttached(true);
            } else {
                setCardPlugged(rule->card, true);
            }
            if (rule->pluggedMessage)
                setStatusMessage(rule->pluggedMessage, rule->messageSeconds);
            // microSD evicts CodeTank ($6000-$7FFF Applesoft Lite overlap) on the
            // bus; the TMS9918 host stays. Only the panel is the UI's business.
            if (rule->card == pom1::CardId::MicroSD
                && !cardPlugged(pom1::CardId::CodeTank)) {
                showCodeTankLibrary = false;
                codeTankPendingWozRunAt = 0.0;
            }
        } else if (rule->resetWhenAlreadyPlugged) {
            // WHETHER a reload wants a reset is the table's call; WHAT a reset
            // is remains per-card, so a future rule setting the flag cannot
            // silently drop someone's BBS session.
            if (rule->card == pom1::CardId::WifiModem)
                emulation->wifiModemReset();
            if (rule->resetMessage)
                setStatusMessage(rule->resetMessage, rule->messageSeconds);
        }
        if (rule->raiseCardWindow) {
            for (const WindowDescriptor& w : windowRegistry()) {
                if (w.gate != rule->card) continue;
                this->*(w.show) = true;
                break;
            }
        }
        if (rule->evictStorageCards)
            evicted = evictStorageCards();
    }

    uint16_t addr = address;
    std::string error;
    int bytesLoaded = 0;
    std::vector<std::pair<uint16_t,uint16_t>> hexZones;
    bool ok = false;
    if (fileType == 0) {
        ok = emulation->loadBinary(path, addr, error, &bytesLoaded);
    } else {
        ok = emulation->loadHexDump(path, addr, error, &bytesLoaded, &hexZones);
        snprintf(loadDlg.addressStr, sizeof(loadDlg.addressStr), "%04X", addr);
    }
    if (!ok) {
        setStatusMessage(error.empty() ? "Error: unable to load file" : error, 3.0f);
        return false;
    }

    emulation->copySnapshot(uiSnapshot);
    cpuRunning = true;
    stepMode = false;
    std::string filename = pom1::utf8(pom1::fsPath(path).filename());
    // Track loaded program regions for the Memory Map. Multi-zone hex dumps
    // (e.g. games_chess Chess.txt = $0280 lo + $E000 hi) emit one entry per
    // zone so the high block doesn't get drawn as a bogus contiguous range
    // that runs through ROM space. Binary loads always yield a single
    // contiguous region.
    if (!hexZones.empty()) {
        auto overlapsAny = [&hexZones](const LoadedRegion& p) {
            for (const auto& z : hexZones)
                if (!(p.end < z.first || p.start > z.second)) return true;
            return false;
        };
        loadedPrograms.erase(
            std::remove_if(loadedPrograms.begin(), loadedPrograms.end(), overlapsAny),
            loadedPrograms.end());
        for (const auto& z : hexZones)
            loadedPrograms.push_back({filename, z.first, z.second});
    } else if (bytesLoaded > 0) {
        uint16_t progEnd = static_cast<uint16_t>(addr + bytesLoaded - 1);
        loadedPrograms.erase(
            std::remove_if(loadedPrograms.begin(), loadedPrograms.end(),
                [addr, progEnd](const LoadedRegion& p) {
                    return !(p.end < addr || p.start > progEnd);
                }),
            loadedPrograms.end());
        loadedPrograms.push_back({filename, addr, progEnd});
    }
    // Auto-load a sibling cc65/ld65 label file so the disassembly shows
    // symbolic names for this program. Reset to the built-in Apple-1
    // defaults first (one program at a time → no stale labels), then merge
    // "<stem>.lbl", falling back to ".sym".
    int symbolsLoaded = 0;
    if (memoryViewer) {
        memoryViewer->resetSymbolsToDefaults();
        std::filesystem::path base(pom1::fsPath(path));
        for (const char* ext : {".lbl", ".sym"}) {
            std::filesystem::path lbl = base;
            lbl.replace_extension(pom1::fsPath(ext));
            if (std::filesystem::exists(lbl)) {
                std::string symErr;
                symbolsLoaded = memoryViewer->loadSymbolsFile(pom1::utf8(lbl), symErr);
                break;
            }
        }
    }
    std::stringstream ss;
    ss << "Loaded " << filename << " at $" << std::hex << std::uppercase << addr;
    if (symbolsLoaded > 0)
        ss << std::dec << "  (+" << symbolsLoaded << " symbols)";
    if (!evicted.empty()) {
        ss << "  [unplugged ";
        for (size_t i = 0; i < evicted.size(); ++i) {
            if (i) ss << ", ";
            ss << evicted[i];
        }
        ss << ": was shadowing the program]";
    }
    if (sniffed) ss << "  [" << pom1::cardsniff::sniffedReason(*sniffed) << "]";
    setStatusMessage(ss.str(), evicted.empty() ? 3.0f : 5.0f);
    showLoadDialog = false;
    loadDlg.reset();
    return true;
}

void MainWindow_ImGui::renderLoadDialog()
{
    // addressPromptOnly: native picker already chose the binary file; this
    // dialog collapses to "show path + ask for address". Otherwise it stays
    // the full FileList browser used as the WASM fallback and when the
    // native picker is unavailable on a Linux box without zenity/kdialog.
    const bool addressOnly = loadDlg.addressPromptOnly;
    const ImVec2 fullSize  = ImVec2(640.0f, 720.0f);
    const ImVec2 smallSize = ImVec2(480.0f, 220.0f);
    const ImVec2 minFull   = ImVec2(520.0f, 580.0f);
    const ImVec2 minSmall  = ImVec2(420.0f, 180.0f);
    ImGui::SetNextWindowSizeConstraints(addressOnly ? minSmall : minFull,
                                        ImVec2(FLT_MAX, FLT_MAX));
    ImGui::SetNextWindowSize(addressOnly ? smallSize : fullSize,
                             ImGuiCond_FirstUseEver);
    const char* title = addressOnly ? "Load Binary — Address"
                                    : "Load Program";
    if (ImGui::Begin(title, &showLoadDialog)) {
        nativePickerHint();

        if (!addressOnly) {
            if (!loadDlg.filesScanned) {
                if (loadDlg.softAsmRoot.empty()) {
                    loadDlg.softAsmRoot = resolveDataDir("software");
                    // Where to START. `softAsmRoot` is now only the anchor the
                    // header shortens against and the "Programs" button returns
                    // to -- it no longer BOUNDS anything (see the `..` row).
                    // A directory the user browsed to in an earlier open wins,
                    // because the alternative is walking out of the data
                    // directory again on every single load; otherwise it is the
                    // active card's sub-folder, as before.
                    if (!lastBrowseDir_.empty()
                        && std::filesystem::is_directory(pom1::fsPath(lastBrowseDir_)))
                        loadDlg.currentDir = lastBrowseDir_;
                    else if (!loadDlg.softAsmRoot.empty())
                        loadDlg.currentDir = resolveMemoryDefaultDir(
                            loadDlg.softAsmRoot, memoryContextSubdir());
                }
                loadDlg.dirList.clear();
                loadDlg.fileList.clear();
                if (!loadDlg.currentDir.empty() && std::filesystem::is_directory(pom1::fsPath(loadDlg.currentDir))) {
                    for (const auto& entry : std::filesystem::directory_iterator(pom1::fsPath(loadDlg.currentDir))) {
                        if (entry.is_directory()) {
                            std::string name = pom1::utf8(entry.path().filename());
                            if (name[0] != '.')
                                loadDlg.dirList.push_back(name);
                        } else if (entry.is_regular_file()) {
                            // Same extension set as the native picker's filters
                            // (HexDumpFile.h) + .bin. Keeping these in sync
                            // matters: this browser is the ONLY picker on WASM
                            // and on Linux without zenity/kdialog, so anything
                            // missing here is invisible rather than merely
                            // unfiltered.
                            const std::string ext = pom1::utf8(entry.path().extension());
                            if (pom1::isHexDumpExtension(ext) || ext == ".bin")
                                loadDlg.fileList.push_back(pom1::utf8(entry.path().filename()));
                        }
                    }
                    std::sort(loadDlg.dirList.begin(), loadDlg.dirList.end());
                    std::sort(loadDlg.fileList.begin(), loadDlg.fileList.end());
                }
                loadDlg.filesScanned = true;
            }

            // Where we are. Relative + short inside the data root, ABSOLUTE
            // once we have left it -- the old form printed "software/" plus a
            // substring offset taken from the root's length, which outside the
            // root read as "software/" over a listing of /home/somebody.
            ImGui::TextWrapped("%s", pom1::filebrowser::displayDirectory(
                                         loadDlg.currentDir, loadDlg.softAsmRoot,
                                         "software/").c_str());

            // Two shortcuts, because a browser that can go anywhere still has to
            // make the two places anyone wants cheap to reach.
            if (ImGui::SmallButton("Programs")) {
                loadDlg.currentDir = resolveMemoryDefaultDir(loadDlg.softAsmRoot,
                                                             memoryContextSubdir());
                loadDlg.filesScanned = false;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The programs shipped with POM1 (software/)");
            const std::string home = homeDirectory();
            if (!home.empty()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Home")) {
                    loadDlg.currentDir = home;
                    loadDlg.filesScanned = false;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", home.c_str());
            }

            ImGui::BeginChild("FileList", ImVec2(-1, 360), true);

            // `..` all the way to the filesystem root. It used to stop at
            // softAsmRoot, on purpose -- which made every file the user owns
            // unreachable, since that root is wherever ResourceLocator found
            // `software/`: inside an AppImage, the read-only /tmp self-mount.
            if (auto up = pom1::filebrowser::parentDirectory(loadDlg.currentDir)) {
                if (ImGui::Selectable(".. /", false)) {
                    loadDlg.currentDir = *up;
                    loadDlg.filesScanned = false;
                }
            }

            for (const auto& d : loadDlg.dirList) {
                std::string label = d + "/";
                if (ImGui::Selectable(label.c_str(), false)) {
                    loadDlg.currentDir = pom1::utf8((pom1::fsPath(loadDlg.currentDir) / pom1::fsPath(d)));
                    loadDlg.filesScanned = false;
                }
            }

            for (const auto& f : loadDlg.fileList) {
                if (ImGui::Selectable(f.c_str())) {
                    std::string fullPath = pom1::utf8((pom1::fsPath(loadDlg.currentDir) / pom1::fsPath(f)));
                    strncpy(loadDlg.filePath, fullPath.c_str(), sizeof(loadDlg.filePath) - 1);
                    loadDlg.filePath[sizeof(loadDlg.filePath) - 1] = '\0';
                    loadDlg.fileType = (pom1::lowerExtension(f) == "bin") ? 0 : 1;
                }
            }
            ImGui::EndChild();
        }

        ImGui::Separator();
        if (addressOnly) {
            // Show just the chosen filename (read-only) so the user knows what
            // they're loading. Path field stays editable in case they want to
            // tweak it; full browser is gone — they can Cancel and re-pick.
            // The comment here used to say "Path field stays editable in case
            // they want to tweak it" over a TextWrapped, which is read-only.
            // It is an InputText now, so the claim is true: this window is the
            // one a .bin lands in, and being unable to correct the path in it
            // is half of "I tried to enter a full path ... it does not work".
            ImGui::TextDisabled("File:");
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("##filepathro", loadDlg.filePath, sizeof(loadDlg.filePath))) {
                if (auto t = pom1::filebrowser::impliedType(loadDlg.filePath))
                    loadDlg.fileType = static_cast<int>(*t);
            }
        } else {
            ImGui::Text("Selected file (or type a full path, ~ accepted):");
            ImGui::SetNextItemWidth(-1);
            // A TYPED path now decides the loader exactly as a CLICKED one
            // does. It did not, and the field defaults to hex dump, so typing
            // the full path of a raw .bin handed a binary image to the WOZMON
            // text parser -- which refused it, correctly, on a good file.
            // Only an extension that IMPLIES something moves the radio, so an
            // unknown one leaves the user's explicit choice alone.
            if (ImGui::InputText("##filepath", loadDlg.filePath, sizeof(loadDlg.filePath))) {
                if (auto t = pom1::filebrowser::impliedType(loadDlg.filePath))
                    loadDlg.fileType = static_cast<int>(*t);
            }
            // Enter on a directory navigates there instead of failing the load.
            {
                const std::string typed = pom1::filebrowser::expandHome(
                    loadDlg.filePath, homeDirectory());
                std::error_code ec;
                if (!typed.empty() && std::filesystem::is_directory(pom1::fsPath(typed), ec)) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Go")) {
                        loadDlg.currentDir = typed;
                        loadDlg.filesScanned = false;
                        loadDlg.filePath[0] = '\0';
                    }
                }
            }

            ImGui::RadioButton("Binary (.bin)", &loadDlg.fileType, 0);
            ImGui::SameLine();
            ImGui::RadioButton("Hex dump (.txt/.apl)", &loadDlg.fileType, 1);
        }

        if (loadDlg.fileType == 0) {
            ImGui::Text("Address (hex):");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(uiPx(80.0f));
            ImGui::InputText("##address", loadDlg.addressStr, sizeof(loadDlg.addressStr),
                             ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase);
        }

        ImGui::Spacing();
        if (ImGui::Button("Load", uiPx(ImVec2(120, 0)))) {
            uint16_t addr = 0;
            if (loadDlg.fileType == 0)
                addr = (uint16_t)strtol(loadDlg.addressStr, nullptr, 16);
            // `~/demo.bin` is how a typed escape route is written; without this
            // it resolves to a literal "~" directory and fails as "no such file".
            const std::string chosen = pom1::filebrowser::expandHome(
                loadDlg.filePath, homeDirectory());
            if (performMemoryLoad(chosen, loadDlg.fileType, addr)) {
                // Come back here next time rather than to the packaged data
                // directory: one walk out of it per session is enough.
                std::error_code ec;
                std::filesystem::path parent =
                    pom1::fsPath(chosen).parent_path();
                if (!parent.empty() && std::filesystem::is_directory(parent, ec))
                    lastBrowseDir_ = pom1::utf8(parent);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", uiPx(ImVec2(120, 0)))) {
            showLoadDialog = false;
            loadDlg.reset();
        }
    }
    ImGui::End();
}

void MainWindow_ImGui::loadTape()
{
#if !POM1_IS_WASM
    if (pom1::NativeFileDialog::isAvailable()) {
        std::vector<pom1::FileFilter> filters = {
            { "Cassette tapes (*.aci, *.wav, *.aiff, *.ogg, *.mp3, *.flac)",
              {"aci", "wav", "aiff", "aif", "ogg", "mp3", "flac"} },
            { "ACI pulse dump (*.aci)", {"aci"} },
            { "ACIace program tape (*.aiff)", {"aiff", "aif"} },
            { "Audio (*.wav, *.ogg, *.mp3, *.flac)",
              {"wav", "ogg", "mp3", "flac"} },
        };
        std::string defDir = resolveDataDir("cassettes");
        std::string picked;
        if (!pom1::NativeFileDialog::openFile(window, "Load Cassette Tape",
                                              defDir, filters, picked)) {
            if (!pom1::NativeFileDialog::isAvailable()) showLoadTapeDialog = true;   // could not run
            return;
        }
        // Mirror the ImGui dialog's text-field for callers that re-open the
        // legacy dialog later (Refresh / Save preview reads from filePath).
        std::strncpy(loadTapeDlg.filePath, picked.c_str(),
                     sizeof(loadTapeDlg.filePath) - 1);
        loadTapeDlg.filePath[sizeof(loadTapeDlg.filePath) - 1] = '\0';
        std::string error;
        if (emulation->loadTape(picked, error)) {
            emulation->copySnapshot(uiSnapshot);
            std::stringstream ss;
            ss << "Tape loaded: "
               << uiSnapshot.cassetteLoadedTransitionCount << " transitions";
            setStatusMessage(ss.str(), 3.0f);
        } else {
            setStatusMessage(error, 3.0f);
        }
        return;
    }
#endif
    showLoadTapeDialog = true;
}

void MainWindow_ImGui::renderLoadTapeDialog()
{
    ImGui::SetNextWindowSize(ImVec2(560, 440), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Load Tape", &showLoadTapeDialog)) {
        nativePickerHint();
        ImGui::TextWrapped("Load an Apple-1 cassette image or audio tape. Supported formats: "
                           ".aci (exact pulse dump), .aiff (Uncle Bernie's ACIace), .wav, .ogg, "
                           ".mp3, .flac.");

        if (!loadTapeDlg.filesScanned) {
            if (loadTapeDlg.cassettesRoot.empty()) {
                loadTapeDlg.cassettesRoot = resolveDataDir("cassettes");
                loadTapeDlg.currentDir = loadTapeDlg.cassettesRoot;
            }
            loadTapeDlg.dirList.clear();
            loadTapeDlg.fileList.clear();
            if (!loadTapeDlg.currentDir.empty() && std::filesystem::is_directory(pom1::fsPath(loadTapeDlg.currentDir))) {
                for (const auto& entry : std::filesystem::directory_iterator(pom1::fsPath(loadTapeDlg.currentDir))) {
                    if (entry.is_directory()) {
                        std::string name = pom1::utf8(entry.path().filename());
                        if (!name.empty() && name[0] != '.')
                            loadTapeDlg.dirList.push_back(name);
                    } else if (entry.is_regular_file()) {
                        std::string ext = pom1::utf8(entry.path().extension());
                        std::transform(ext.begin(), ext.end(), ext.begin(),
                                       [](unsigned char c) { return std::tolower(c); });
                        if (ext == ".aci" || ext == ".wav" || ext == ".aiff" || ext == ".aif" ||
                            ext == ".ogg" || ext == ".mp3" || ext == ".flac")
                            loadTapeDlg.fileList.push_back(pom1::utf8(entry.path().filename()));
                    }
                }
                std::sort(loadTapeDlg.dirList.begin(), loadTapeDlg.dirList.end());
                std::sort(loadTapeDlg.fileList.begin(), loadTapeDlg.fileList.end());
            }
            loadTapeDlg.filesScanned = true;
        }

        ImGui::Spacing();
        if (loadTapeDlg.cassettesRoot.empty()) {
            ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f),
                               "cassettes/ directory not found next to the executable.");
        } else {
            // Same two fixes as the memory browser above, for the same reason:
            // this dialog was confined to `cassettes/` and printed a fixed
            // prefix plus a substring offset taken from the root's LENGTH. A
            // tape of one's own -- an ACIace .aiff, a recording made elsewhere
            // -- was unreachable on any box without a usable native picker.
            ImGui::TextWrapped("%s", pom1::filebrowser::displayDirectory(
                                         loadTapeDlg.currentDir,
                                         loadTapeDlg.cassettesRoot,
                                         "cassettes/").c_str());
            if (ImGui::SmallButton("Cassettes")) {
                loadTapeDlg.currentDir = loadTapeDlg.cassettesRoot;
                loadTapeDlg.rescan();
            }
            const std::string tapeHome = homeDirectory();
            if (!tapeHome.empty()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Home")) {
                    loadTapeDlg.currentDir = tapeHome;
                    loadTapeDlg.rescan();
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tapeHome.c_str());
            }
        }

        ImGui::BeginChild("TapeFileList", ImVec2(-1, 200), true);

        if (auto tapeUp = pom1::filebrowser::parentDirectory(loadTapeDlg.currentDir)) {
            if (ImGui::Selectable(".. /", false)) {
                loadTapeDlg.currentDir = *tapeUp;
                loadTapeDlg.rescan();
            }
        }

        for (const auto& d : loadTapeDlg.dirList) {
            std::string label = d + "/";
            if (ImGui::Selectable(label.c_str(), false)) {
                loadTapeDlg.currentDir =
                    pom1::utf8((pom1::fsPath(loadTapeDlg.currentDir) / pom1::fsPath(d)));
                loadTapeDlg.rescan();
            }
        }

        for (const auto& f : loadTapeDlg.fileList) {
            bool selected = (pom1::utf8(pom1::fsPath(loadTapeDlg.filePath).filename()) == f);
            if (ImGui::Selectable(f.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick)) {
                std::string fullPath =
                    pom1::utf8((pom1::fsPath(loadTapeDlg.currentDir) / pom1::fsPath(f)));
                strncpy(loadTapeDlg.filePath, fullPath.c_str(), sizeof(loadTapeDlg.filePath) - 1);
                loadTapeDlg.filePath[sizeof(loadTapeDlg.filePath) - 1] = '\0';
                if (ImGui::IsMouseDoubleClicked(0)) {
                    std::string error;
                    if (emulation->loadTape(loadTapeDlg.filePath, error)) {
                        emulation->copySnapshot(uiSnapshot);
                        std::stringstream ss;
                        ss << "Tape loaded: "
                           << uiSnapshot.cassetteLoadedTransitionCount << " transitions";
                        setStatusMessage(ss.str(), 3.0f);
                        showLoadTapeDialog = false;
                    } else {
                        setStatusMessage(error, 3.0f);
                    }
                }
            }
        }
        ImGui::EndChild();

        ImGui::Separator();
        ImGui::Text("Selected file:");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##loadtapefile", loadTapeDlg.filePath, sizeof(loadTapeDlg.filePath));

        if (uiSnapshot.cassetteLoadedTape) {
            ImGui::Spacing();
            ImGui::Text("Inserted tape: %s", uiSnapshot.cassetteLoadedTapePath.c_str());
            if (uiSnapshot.cassetteAudioStreamMode) {
                ImGui::Text("Mode:");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.95f, 1.0f),
                                   "AUDIO STREAM (direct playback)");
                const double total = uiSnapshot.cassettePlaybackTotalSeconds;
                if (total > 0.0) {
                    ImGui::Text("Duration: %d:%02d",
                                static_cast<int>(total) / 60,
                                static_cast<int>(total) % 60);
                } else {
                    ImGui::Text("Duration: unknown (streaming decoder)");
                }
            } else {
                ImGui::Text("Mode:");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.0f),
                                   "PROGRAM TAPE (ACI pulse decode)");
                ImGui::Text("Transitions: %zu", uiSnapshot.cassetteLoadedTransitionCount);
            }
        }

        ImGui::Spacing();
        // Preflight: derive which mode the next Load will produce from the
        // selected file extension + the live ACI plug state. Makes the
        // two-mode split discoverable before the user commits.
        {
            std::string sel = loadTapeDlg.filePath;
            std::string selExt = pom1::utf8(pom1::fsPath(sel).extension());
            std::transform(selExt.begin(), selExt.end(), selExt.begin(),
                           [](unsigned char c) { return std::tolower(c); });
            // .aiff joins .aci on the "always a program tape" side — see
            // CassetteDevice::loadTape.
            const bool isAci   = (selExt == ".aci" || selExt == ".aiff" ||
                                  selExt == ".aif");
            const bool isAudio = (selExt == ".wav" || selExt == ".ogg" ||
                                  selExt == ".mp3" || selExt == ".flac");
            if (isAci) {
                ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.0f),
                    "Next load: PROGRAM TAPE (pulse). Needs ACI plugged to play.");
            } else if (isAudio && cardPlugged(pom1::CardId::Aci)) {
                ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.0f),
                    "Next load: PROGRAM TAPE — ACI decodes pulses from audio (30-min cap).");
            } else if (isAudio && !cardPlugged(pom1::CardId::Aci)) {
                ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.95f, 1.0f),
                    "Next load: AUDIO STREAM — raw playback through the deck speaker.");
            } else if (!sel.empty()) {
                ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f),
                    "Unsupported extension. Expected .aci/.wav/.aiff/.ogg/.mp3/.flac.");
            }
        }

        ImGui::Spacing();
        if (ImGui::Button("Load Tape", uiPx(ImVec2(120, 0)))) {
            std::string error;
            if (emulation->loadTape(loadTapeDlg.filePath, error)) {
                emulation->copySnapshot(uiSnapshot);
                std::stringstream ss;
                ss << "Tape loaded: " << uiSnapshot.cassetteLoadedTransitionCount << " transitions";
                setStatusMessage(ss.str(), 3.0f);
                showLoadTapeDialog = false;
            } else {
                setStatusMessage(error, 3.0f);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Rewind", uiPx(ImVec2(120, 0)))) {
            emulation->rewindTape();
            emulation->copySnapshot(uiSnapshot);
            setStatusMessage("Tape rewound", 2.0f);
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh", uiPx(ImVec2(120, 0)))) {
            loadTapeDlg.rescan();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", uiPx(ImVec2(100, 0)))) {
            showLoadTapeDialog = false;
        }
    }
    ImGui::End();
}

void MainWindow_ImGui::renderCassetteDeckWindow()
{
    ensureApple50LogoTexture();
    auto* r = pom1::renderer();
    cassetteDeck.setLabelLogo(
        r ? r->asImTextureID(apple50LogoTexture) : (ImTextureID)0,
        apple50LogoWidth, apple50LogoHeight);

    applyPendingLayout("Apple-1 Cassette Deck");
    const float dt = ImGui::GetIO().DeltaTime;
    auto result = cassetteDeck.render("Apple-1 Cassette Deck",
                                      showCassetteDeck,
                                      emulation.get(),
                                      uiSnapshot,
                                      dt);
    if (!result.statusMessage.empty()) {
        setStatusMessage(result.statusMessage, 2.5f);
        // Refresh the snapshot after transport actions so the deck reflects
        // the device's new state immediately (e.g. cassettePlaybackActive).
        emulation->copySnapshot(uiSnapshot);
    }
    // Route the cassette deck's Load/Save panel buttons through the same
    // action methods as the File menu so they pick up the native picker on
    // Windows/macOS/Linux (and stay on the ImGui dialog under WASM).
    if (result.requestLoadDialog) loadTape();
    if (result.requestSaveDialog) saveTape();
}

void MainWindow_ImGui::saveMemory()
{
    showSaveDialog = true;
}

void MainWindow_ImGui::renderSaveDialog()
{
    ImGui::SetNextWindowSize(ImVec2(500, 320), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Save Memory", &showSaveDialog)) {
        nativePickerHint();
        static char filename[256] = "dump.txt";
        static char startStr[8] = "0000";
        static char endStr[8] = "0FFF";
        static int saveFormat = 1; // 0=binary, 1=hex dump

        ImGui::Text("Format:");
        ImGui::RadioButton("Binary (.bin)", &saveFormat, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Hex dump (.txt)", &saveFormat, 1);

        ImGui::Spacing();
        ImGui::Text("Filename:");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##savefile", filename, sizeof(filename));

        ImGui::Spacing();
        ImGui::Text("Address range (hex):");
        ImGui::SetNextItemWidth(uiPx(80.0f));
        ImGui::InputText("##startaddr", startStr, sizeof(startStr),
                         ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase);
        ImGui::SameLine();
        ImGui::Text("-");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(uiPx(80.0f));
        ImGui::InputText("##endaddr", endStr, sizeof(endStr),
                         ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase);

        uint16_t startAddr = (uint16_t)strtol(startStr, nullptr, 16);
        uint16_t endAddr = (uint16_t)strtol(endStr, nullptr, 16);
        int size = (endAddr >= startAddr) ? (endAddr - startAddr + 1) : 0;
        ImGui::Text("Size: %d bytes (%d pages)", size, (size + 255) / 256);

        ImGui::Spacing();
        if (ImGui::Button("Save", uiPx(ImVec2(120, 0))) && size > 0) {
            // Resolve the target file path. On non-WASM with a native picker
            // available we pop GetSaveFileNameW / NSSavePanel / zenity so the
            // user picks the destination directory + filename in their OS's
            // localised dialog. Otherwise we fall back to "treat the filename
            // field as a relative path" (legacy behaviour, also the only
            // option on WASM where browser security blocks server-side paths).
            std::string path = filename;
#if !POM1_IS_WASM
            if (pom1::NativeFileDialog::isAvailable()) {
                std::vector<pom1::FileFilter> filters;
                if (saveFormat == 0)
                    filters.push_back({"Binary (*.bin)", {"bin"}});
                else
                    // "txt" stays first so it remains the extension appended to
                    // a bare filename (NativeFileDialog uses filters.front()),
                    // matching the bundled corpus; .apl/.mon are offered for
                    // users writing to Uncle Bernie's convention directly.
                    filters.push_back(hexDumpFilter());
                std::string defDir = resolveMemoryDefaultDir(
                    resolveDataDir("software"),
                    memoryContextSubdir());
                std::string picked;
                if (pom1::NativeFileDialog::saveFile(window, "Save Memory",
                                                     defDir, path,
                                                     filters, picked)) {
                    path = picked;
                    // Mirror the chosen basename back into the filename field so
                    // a re-open shows the last choice.
                    std::strncpy(filename,
                                 pom1::utf8(pom1::fsPath(path).filename()).c_str(),
                                 sizeof(filename) - 1);
                    filename[sizeof(filename) - 1] = '\0';
                } else if (pom1::NativeFileDialog::isAvailable()) {
                    // User cancelled — leave the dialog open so they can
                    // tweak the range and re-try.
                    ImGui::End();
                    return;
                }
                // else: the picker could not run — this dialog's own filename
                // field decides, exactly as on a box that never had one.
            }
#endif
            std::string error;
            if (emulation->saveMemoryRange(path, startAddr, endAddr, saveFormat == 0, error)) {
                std::stringstream ss;
                ss << "Saved $" << std::hex << std::uppercase << startAddr
                   << "-$" << endAddr << " to " << path;
                setStatusMessage(ss.str(), 3.0f);
                showSaveDialog = false;
            } else {
                setStatusMessage(error.empty() ? "Error: unable to write file" : error, 3.0f);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", uiPx(ImVec2(120, 0)))) {
            showSaveDialog = false;
        }
    }
    ImGui::End();
}

// ─────────────────────────────────────────────────────────────────────────
// Snapshot save / load — File menu entries.
//
// Snapshots capture RAM + card-enabled flags + each peripheral's
// `Peripheral::serialize()` payload (default no-op until each card migrates
// its internal state — see Peripheral.h). File format: SnapshotIO.h. The
// dialogs root themselves on a `snapshots/` directory next to the
// executable; the directory is auto-created on first save. Filenames are
// timestamped by default so a save-mid-session never silently clobbers a
// previous snapshot.
// ─────────────────────────────────────────────────────────────────────────

namespace {

// Resolve `snapshots/` through the single search order, then create it beside
// the cwd on the first miss. Unlike the other data dirs this one is WRITTEN to,
// so the create-on-miss branch stays.
std::string resolveSnapshotsDir(const char* name = "snapshots")
{
    namespace fs = std::filesystem;
    const std::string found = resolveDataDir(name);
    if (!found.empty()) return found;
    // None found — create alongside the cwd.
    std::error_code ec;
    fs::create_directories(pom1::fsPath(name), ec);
    if (!ec) {
        auto canon = fs::canonical(pom1::fsPath(name), ec);
        if (!ec) return pom1::utf8(canon);
    }
    return std::string();
}

// "pom1_2026-04-28_16-37-12.snap" — local time, safe filesystem chars.
std::string defaultSnapshotFilename(const char* extension = "snap")
{
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), "pom1_%Y-%m-%d_%H-%M-%S.", &tm);
    return std::string(buf) + extension;
}

} // namespace

void MainWindow_ImGui::loadSnapshot()
{
    snapshotDlg.reset();
#if !POM1_IS_WASM
    if (pom1::NativeFileDialog::isAvailable()) {
        std::vector<pom1::FileFilter> filters = {
            { "POM1 snapshots (*.snap)", {"snap"} },
        };
        std::string defDir = resolveSnapshotsDir();
        std::string picked;
        if (!pom1::NativeFileDialog::openFile(window, "Load Snapshot",
                                              defDir, filters, picked)) {
            if (!pom1::NativeFileDialog::isAvailable()) showLoadSnapshotDialog = true;
            return;
        }
        std::string err;
        if (emulation->loadSnapshot(picked, err)) {
            emulation->copySnapshot(uiSnapshot);
            std::string fname = pom1::utf8(pom1::fsPath(picked).filename());
            setStatusMessage("Loaded snapshot: " + fname, 3.0f);
        } else {
            setStatusMessage(err.empty() ? "Error: cannot load snapshot" : err, 3.0f);
        }
        return;
    }
#endif
    showLoadSnapshotDialog = true;
}

void MainWindow_ImGui::saveSnapshot()
{
    snapshotDlg.reset();
    std::strncpy(snapshotDlg.filename,
                 defaultSnapshotFilename().c_str(),
                 sizeof(snapshotDlg.filename) - 1);
    snapshotDlg.filename[sizeof(snapshotDlg.filename) - 1] = '\0';
#if !POM1_IS_WASM
    if (pom1::NativeFileDialog::isAvailable()) {
        std::vector<pom1::FileFilter> filters = {
            { "POM1 snapshots (*.snap)", {"snap"} },
        };
        std::string defDir = resolveSnapshotsDir();
        std::string picked;
        if (!pom1::NativeFileDialog::saveFile(window, "Save Snapshot",
                                              defDir, snapshotDlg.filename,
                                              filters, picked)) {
            if (!pom1::NativeFileDialog::isAvailable()) showSaveSnapshotDialog = true;
            return;
        }
        // The portable wrapper auto-appends .snap on Linux/macOS when the
        // user typed a bare name; Win32 does the same via lpstrDefExt.
        std::string err;
        if (emulation->saveSnapshot(picked, err)) {
            std::string fname = pom1::utf8(pom1::fsPath(picked).filename());
            setStatusMessage("Saved snapshot: " + fname, 3.0f);
        } else {
            setStatusMessage(err.empty() ? "Error: cannot save snapshot" : err, 3.0f);
        }
        return;
    }
#endif
    showSaveSnapshotDialog = true;
}

void MainWindow_ImGui::toggleInputMovieRecording()
{
    namespace fs = std::filesystem;
    if (uiSnapshot.movieState != 1) {
        std::string err;
        if (emulation->startInputMovieRecording(err))
            setStatusMessage("Recording input movie — File > Stop Recording to save it", 4.0f);
        else
            setStatusMessage(err, 4.0f);
        return;
    }
    std::vector<uint8_t> bytes;
    if (!emulation->stopInputMovie(&bytes)) return;
    const std::string dir = resolveSnapshotsDir("movies");
    const std::string path = pom1::utf8((pom1::fsPath(dir.empty() ? "." : dir) /
                              pom1::fsPath(defaultSnapshotFilename(pom1::movie::kExtension))));
    std::ofstream out(pom1::fsPath(path), std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    setStatusMessage(out ? "Input movie saved: " + path : "Error: cannot write " + path, 5.0f);
}

bool MainWindow_ImGui::startInputMoviePlayback(const std::string& path, std::string& error)
{
    std::vector<uint8_t> bytes;
    if (!pom1::readFileBounded(path, pom1::movie::kMaxMovieBytes, "input movie", bytes, error))
        return false;
    if (!emulation->playInputMovie(bytes, error)) return false;
    emulation->copySnapshot(uiSnapshot);
    setStatusMessage("Playing input movie: " + pom1::utf8(pom1::fsPath(path).filename()), 3.0f);
    return true;
}

void MainWindow_ImGui::playInputMovie()
{
    if (uiSnapshot.movieState == 2) {               // the same entry stops a replay
        emulation->stopInputMovie(nullptr);
        return;
    }
#if !POM1_IS_WASM
    if (pom1::NativeFileDialog::isAvailable()) {
        std::string picked, err;
        if (pom1::NativeFileDialog::openFile(window, "Play Input Movie", resolveSnapshotsDir("movies"),
                {{"POM1 input movies (*.p1m)", {pom1::movie::kExtension}}}, picked)) {
            if (!startInputMoviePlayback(picked, err)) setStatusMessage(err, 5.0f);
            return;
        }
        if (pom1::NativeFileDialog::isAvailable()) return;   // a Cancel
    }
#endif
    snapshotDlg.reset();
    snapshotDlg.movieMode = true;
    showLoadSnapshotDialog = true;
}

void MainWindow_ImGui::renderLoadSnapshotDialog()
{
    namespace fs = std::filesystem;
    ImGui::SetNextWindowSize(ImVec2(520, 380), ImGuiCond_FirstUseEver);
    // The same dialog picks an input movie from movies/ (movieMode).
    const bool movie = snapshotDlg.movieMode;
    const std::string ext = movie ? std::string(".") + pom1::movie::kExtension : ".snap";
    if (ImGui::Begin(movie ? "Play Input Movie###LoadSnapshot" : "Load Snapshot###LoadSnapshot",
                     &showLoadSnapshotDialog)) {
        nativePickerHint();

        if (!snapshotDlg.listScanned) {
            if (snapshotDlg.snapshotsRoot.empty())
                snapshotDlg.snapshotsRoot = resolveSnapshotsDir(movie ? "movies" : "snapshots");
            snapshotDlg.snapList.clear();
            if (!snapshotDlg.snapshotsRoot.empty() &&
                fs::is_directory(pom1::fsPath(snapshotDlg.snapshotsRoot))) {
                for (const auto& entry : fs::directory_iterator(pom1::fsPath(snapshotDlg.snapshotsRoot))) {
                    if (entry.is_regular_file() &&
                        entry.path().extension() == pom1::fsPath(ext))
                        snapshotDlg.snapList.push_back(pom1::utf8(entry.path().filename()));
                }
                std::sort(snapshotDlg.snapList.begin(), snapshotDlg.snapList.end());
            }
            snapshotDlg.listScanned = true;
        }

        ImGui::TextWrapped("%s", movie
            ? "Replay an input movie from movies/: the machine returns to where "
              "the recording started and receives the same keys on the same "
              "cycles, then checks it ended in the recorded state."
            : "Restore a previously saved POM1 state from the snapshots/ "
              "directory. Captures: RAM + card-enabled flags + each "
              "peripheral's serialised payload. CPU register state is NOT yet "
              "captured — the loaded snapshot resumes from the reset vector.");
        ImGui::Spacing();

        if (snapshotDlg.snapshotsRoot.empty()) {
            ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f),
                               movie ? "No movies/ directory found." : "No snapshots/ directory found.");
        } else {
            ImGui::Text(movie ? "Movies in: %s" : "Snapshots in: %s", snapshotDlg.snapshotsRoot.c_str());
        }

        ImGui::BeginChild("SnapList", ImVec2(-1, 200), true);
        if (snapshotDlg.snapList.empty()) {
            ImGui::TextDisabled("%s", movie ? "(no .p1m files yet — use File → Record Input Movie first)"
                                            : "(no .snap files yet — use File → Save Snapshot first)");
        } else {
            for (const auto& f : snapshotDlg.snapList) {
                if (ImGui::Selectable(f.c_str())) {
                    auto fullPath = pom1::utf8((pom1::fsPath(snapshotDlg.snapshotsRoot) / pom1::fsPath(f)));
                    std::strncpy(snapshotDlg.filename, fullPath.c_str(),
                                 sizeof(snapshotDlg.filename) - 1);
                    snapshotDlg.filename[sizeof(snapshotDlg.filename) - 1] = '\0';
                }
            }
        }
        ImGui::EndChild();

        ImGui::Separator();
        ImGui::Text("Selected file:");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##snappath", snapshotDlg.filename, sizeof(snapshotDlg.filename));

        if (!snapshotDlg.statusMessage.empty()) {
            ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f),
                               "%s", snapshotDlg.statusMessage.c_str());
        }

        ImGui::Spacing();
        const bool hasFile = snapshotDlg.filename[0] != '\0';
        ImGui::BeginDisabled(!hasFile);
        if (ImGui::Button(movie ? "Play" : "Load", uiPx(ImVec2(120, 0)))) {
            std::string err;
            if (movie ? startInputMoviePlayback(snapshotDlg.filename, err)
                      : emulation->loadSnapshot(snapshotDlg.filename, err)) {
                emulation->copySnapshot(uiSnapshot);
                std::string filename = pom1::utf8(pom1::fsPath(snapshotDlg.filename).filename());
                if (!movie) setStatusMessage("Loaded snapshot: " + filename, 3.0f);
                showLoadSnapshotDialog = false;
                snapshotDlg.reset();
            } else {
                snapshotDlg.statusMessage =
                    err.empty() ? "Error: cannot load snapshot" : err;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", uiPx(ImVec2(120, 0)))) {
            showLoadSnapshotDialog = false;
            snapshotDlg.reset();
        }
    }
    ImGui::End();
}

void MainWindow_ImGui::renderSaveSnapshotDialog()
{
    namespace fs = std::filesystem;
    ImGui::SetNextWindowSize(ImVec2(520, 240), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Save Snapshot", &showSaveSnapshotDialog)) {
        nativePickerHint();

        if (snapshotDlg.snapshotsRoot.empty())
            snapshotDlg.snapshotsRoot = resolveSnapshotsDir();

        ImGui::TextWrapped(
            "Save the current POM1 state (RAM + card-enabled flags + each "
            "peripheral's serialised payload). Files land in the snapshots/ "
            "directory next to POM1.");
        ImGui::Spacing();

        if (!snapshotDlg.snapshotsRoot.empty())
            ImGui::Text("Save into: %s", snapshotDlg.snapshotsRoot.c_str());

        ImGui::Spacing();
        ImGui::Text("Filename:");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##snapsavefile", snapshotDlg.filename,
                         sizeof(snapshotDlg.filename));

        if (!snapshotDlg.statusMessage.empty()) {
            ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f),
                               "%s", snapshotDlg.statusMessage.c_str());
        }

        ImGui::Spacing();
        const bool hasFilename = snapshotDlg.filename[0] != '\0';
        ImGui::BeginDisabled(!hasFilename || snapshotDlg.snapshotsRoot.empty());
        if (ImGui::Button("Save", uiPx(ImVec2(120, 0)))) {
            // Compose absolute path. If the user left a bare filename (the
            // common case via the timestamped default), stick it inside
            // snapshots/. Auto-suffix .snap when missing so accidental
            // typos still produce something the loader recognises.
            fs::path target(pom1::fsPath(snapshotDlg.filename));
            if (!target.is_absolute())
                target = pom1::fsPath(snapshotDlg.snapshotsRoot) / target;
            if (target.extension() != ".snap")
                target += ".snap";

            std::string err;
            if (emulation->saveSnapshot(pom1::utf8(target), err)) {
                setStatusMessage("Saved snapshot: " +
                                 pom1::utf8(target.filename()), 3.0f);
                showSaveSnapshotDialog = false;
                snapshotDlg.reset();
            } else {
                snapshotDlg.statusMessage =
                    err.empty() ? "Error: cannot save snapshot" : err;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", uiPx(ImVec2(120, 0)))) {
            showSaveSnapshotDialog = false;
            snapshotDlg.reset();
        }
    }
    ImGui::End();
}

void MainWindow_ImGui::saveTape()
{
#if !POM1_IS_WASM
    if (pom1::NativeFileDialog::isAvailable()) {
        std::vector<pom1::FileFilter> filters = {
            { "ACI pulse dump (*.aci)", {"aci"} },
            { "WAV audio - computer / tape deck, 44.1 kHz mono (*.wav)", {"wav"} },
            { "AIFF audio - smartphone, 48 kHz stereo (*.aiff)", {"aiff", "aif"} },
        };
        std::string defDir = resolveDataDir("cassettes");
        // Honour the legacy default basename so users keep the same target
        // when they alternate native and ImGui save paths.
        std::string defName = saveTapeDlg.filePath[0]
                                ? pom1::utf8(pom1::fsPath(saveTapeDlg.filePath).filename())
                                : std::string("cassette.aci");
        std::string picked;
        if (!pom1::NativeFileDialog::saveFile(window, "Save Cassette Tape",
                                              defDir, defName,
                                              filters, picked)) {
            if (!pom1::NativeFileDialog::isAvailable()) showSaveTapeDialog = true;
            return;
        }
        // Keep the dialog's text field in sync for the next ImGui-fallback
        // session.
        std::strncpy(saveTapeDlg.filePath, picked.c_str(),
                     sizeof(saveTapeDlg.filePath) - 1);
        saveTapeDlg.filePath[sizeof(saveTapeDlg.filePath) - 1] = '\0';
        std::string error;
        if (emulation->saveTape(picked, error, saveTapeDlg.exportProfile)) {
            emulation->copySnapshot(uiSnapshot);
            setStatusMessage("Tape saved to " + picked, 3.0f);
        } else {
            setStatusMessage(error, 3.0f);
        }
        return;
    }
#endif
    showSaveTapeDialog = true;
}

void MainWindow_ImGui::renderImageToApple1Window()
{
    pom1::AsciiArtWindow_ImGui::Actions a;
    a.parent = window;
    a.defaultDir = resolveDataDir("software");
    a.runProgram = [this](const std::vector<std::pair<uint16_t, uint8_t>>& bytes, uint16_t entry) {
        emulation->writeMemoryBatch(bytes);
        emulation->jumpTo(entry);
    };
    a.typeText = [this](const std::string& text) { pasteText(text.c_str()); };
    a.status = [this](const std::string& msg) { setStatusMessage(msg, 4.0f); };
    imageToApple1.render(&showImageToApple1, a);
}

void MainWindow_ImGui::renderSaveTapeDialog()
{
    ImGui::SetNextWindowSize(ImVec2(520, 300), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Save Tape", &showSaveTapeDialog)) {
        nativePickerHint();
        ImGui::TextWrapped("Save the cassette signal captured from accesses to the ACI output flip-flop.");
        ImGui::Spacing();
        ImGui::Text("Output file:");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##savetapefile", saveTapeDlg.filePath, sizeof(saveTapeDlg.filePath));

        ImGui::Text("Audio profile (.wav / .aiff only):");  // TapeExport.h
        ImGui::SetNextItemWidth(-1);
        int profile = static_cast<int>(saveTapeDlg.exportProfile);
        if (ImGui::Combo("##savetapeprofile", &profile, pom1::kTapeExportProfileLabels, pom1::kTapeExportProfileCount))
            saveTapeDlg.exportProfile = static_cast<pom1::TapeExportProfile>(profile);

        ImGui::Spacing();
        ImGui::Text("Captured transitions: %zu", uiSnapshot.cassetteRecordedTransitionCount);
        ImGui::Text("Audio backend: %s", uiSnapshot.cassetteAudioAvailable ? "active" : "unavailable");

        ImGui::Spacing();
        if (ImGui::Button("Save Tape", uiPx(ImVec2(120, 0)))) {
            std::string error;
            if (emulation->saveTape(saveTapeDlg.filePath, error, saveTapeDlg.exportProfile)) {
                emulation->copySnapshot(uiSnapshot);
                std::stringstream ss;
                ss << "Tape saved to " << saveTapeDlg.filePath;
                setStatusMessage(ss.str(), 3.0f);
                showSaveTapeDialog = false;
            } else {
                setStatusMessage(error, 3.0f);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear Capture", uiPx(ImVec2(120, 0)))) {
            emulation->clearTapeCapture();
            emulation->copySnapshot(uiSnapshot);
            setStatusMessage("Cassette capture cleared", 2.0f);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", uiPx(ImVec2(120, 0)))) {
            showSaveTapeDialog = false;
        }
    }
    ImGui::End();
}

// Feed text through the Apple-1 keyboard FIFO: CR-normalise, drop non-printables,
// cap at 4096 chars. Shared by desktop Ctrl+V (reads the GLFW clipboard) and the
// WASM browser-paste hook (pom1_paste_text in main_imgui.cpp), which is the only
// way to reach the browser clipboard on Emscripten.
void MainWindow_ImGui::pasteText(const char* text)
{
    if (!text || !*text) {
        setStatusMessage("Clipboard is empty", 2.0f);
        return;
    }
    const char* p = text;
    int charCount = 0;
    const int MAX_PASTE_CHARS = 4096;
    while (*p && charCount < MAX_PASTE_CHARS) {
        char c = *p;
        if (c == '\n') c = '\r';
        if (c == '\r' || (c >= 32 && c <= 126)) {
            emulation->queueKey(c);
            charCount++;
        }
        ++p;
    }
    std::stringstream ss;
    ss << "Pasted " << charCount << " characters";
    if (*p) ss << " (truncated at " << MAX_PASTE_CHARS << ")";
    setStatusMessage(ss.str(), 2.0f);
}

void MainWindow_ImGui::pasteCode()
{
#if defined(__EMSCRIPTEN__)
    // glfwGetClipboardString returns only GLFW's *internal* clipboard on
    // Emscripten, never the browser's — so Ctrl+V is serviced by the shell.html
    // 'paste' DOM listener (→ pom1_paste_text → pasteText). Nothing to do here.
#else
    pasteText(glfwGetClipboardString(window));
#endif
}
