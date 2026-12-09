// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// DebuggerPanels_ImGui — see the header. Every width is a multiple of the live
// font size, so the panels follow the interface zoom without knowing about it.

#include "DebuggerPanels_ImGui.h"

#include "AccessHeat.h"
#include "AtomicFile.h"
#include "Disassembler6502.h"
#include "DisasmListing.h"
#include "EmulationController.h"
#include "FileBytes.h"
#include "HeatmapView.h"
#include "PomRenderer.h"
#include "Symbols.h"
#include "UiProbe.h"
#include "Utf8Path.h"

#include "Logger.h"
#include "imgui.h"
#include "third_party/stb/stb_image_write.h"   // decl only; impl lives in main_imgui.cpp

#include <algorithm>
#include <sstream>
#include <iomanip>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace pom1 {

namespace {

using debug::Command;
using debug::Verb;

float em(float n) { return ImGui::GetFontSize() * n; }

// For a test that drives the window (UiProbe.h): where the item just drawn
// is, in window points — what --ui-event takes.
void probeItem(const char* key)
{
    if (!uiprobe::enabled()) return;
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    uiprobe::setf(key, "%.1f,%.1f,%.1f,%.1f", a.x, a.y, b.x, b.y);
}

bool hexField(const char* id, char* buf, std::size_t size, float widthEm)
{
    ImGui::SetNextItemWidth(em(widthEm));
    return ImGui::InputText(id, buf, size,
        ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase |
        ImGuiInputTextFlags_EnterReturnsTrue);
}

const char* const kCondNames[] = {"always", "A ==", "X ==", "Y ==", "SP ==", "P =="};

const char* stopName(debug::Stop s)
{
    switch (s) {
        case debug::Stop::Breakpoint: return "BREAKPOINT";
        case debug::Stop::StepOver:   return "STEP OVER done";
        case debug::Stop::StepOut:    return "STEP OUT done";
        case debug::Stop::RunTo:      return "RUN TO reached";
        case debug::Stop::StepBack:   return "STEPPED BACK";
        case debug::Stop::RunBack:    return "RAN BACK TO A BREAKPOINT";
        case debug::Stop::None:       break;
    }
    return "";
}

void send(const DebuggerPanels_ImGui::Host& host, Verb verb, uint16_t address = 0,
          uint8_t value = 0, bool on = false)
{
    Command c;
    c.verb = verb; c.bp.address = address; c.bp.value = value; c.on = on;
    host.emulation->debugCommand(c);
}

} // namespace

// ── Inside the CPU Debug Console ────────────────────────────────────────────

// ── One command row ─────────────────────────────────────────────────────────
// [D] POM2 "A lighter Debugger" @ v1.3.0 (same author): the console spent a
// title, three button rows and a status line above its registers. Here the
// state opens the row, in a slot as wide as its longest word so that nothing
// moves when it changes, and every command follows on that row (wrapping only
// when the window is narrower than the row).

void DebuggerPanels_ImGui::renderCommandRow(const Host& host)
{
    const debug::State st = host.emulation->debugState();
    const EmulationSnapshot& snap = *host.snapshot;
    const ImGuiStyle& ui = ImGui::GetStyle();
    const float rowLeft = ImGui::GetCursorScreenPos().x;
    const float rowRight = rowLeft + ImGui::GetContentRegionAvail().x;

    const bool stepping = st.stepping && snap.cpuRunning;
    const char* word = stepping ? "STEPPING" : snap.cpuRunning ? "RUNNING" : "STOPPED";
    const ImVec4 colour = stepping ? ImVec4(1.0f, 0.85f, 0.40f, 1.0f)
                        : snap.cpuRunning ? ImVec4(0.45f, 0.95f, 0.55f, 1.0f) : ImVec4(1.0f, 0.45f, 0.40f, 1.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(colour, "%s", word);
    uiprobe::set("debugger.state", word);
    ImGui::SameLine(ImGui::CalcTextSize("STEPPING").x + ui.ItemSpacing.x * 2.0f);

    bool firstButton = true;
    const auto button = [&](const char* label, const char* key, const char* tip, float width = 0.0f) {
        const float w = width > 0.0f ? width : ImGui::CalcTextSize(label).x + ui.FramePadding.x * 2.0f;
        if (!firstButton && ImGui::GetItemRectMax().x + ui.ItemSpacing.x + w <= rowRight) ImGui::SameLine();
        firstButton = false;
        const bool pressed = ImGui::Button(label, ImVec2(width, 0.0f));
        probeItem(key);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        return pressed;
    };
    const auto report = [&] {                    // a step backwards may be refused: say why
        const debug::State after = host.emulation->debugState();
        if (after.note && host.status) host.status(after.note);
    };
    // Run and Stop share one button of one width: the row does not shift.
    const float runW = std::max(ImGui::CalcTextSize("Run").x, ImGui::CalcTextSize("Stop").x) + ui.FramePadding.x * 2.0f;
    if (snap.cpuRunning) {
        if (button("Stop", "debugger.btn.RunStop", "Pause the machine", runW) && host.stop) host.stop();
    } else if (button("Run", "debugger.btn.RunStop",
                      "Run on. The instruction under the PC executes once\nbefore a breakpoint on it can fire again.", runW)) {
        host.go(Verb::Continue, 0);
    }
    if (button("Step", "debugger.btn.Step", "One instruction (F7)") && host.step) host.step();
    if (button("Over", "debugger.btn.Over",
               "Step Over: one instruction; a JSR runs its whole subroutine.\n"
               "The return is found by stack frame, so a routine that\nreturns past inline data still ends the step."))
        host.go(Verb::StepOver, 0);
    if (button("Out", "debugger.btn.Out", "Step Out: run until the current subroutine returns to its caller"))
        host.go(Verb::StepOut, 0);
    if (button("Back", "debugger.btn.Back",
               "Step Back: one instruction backwards, by replaying from the rewind timeline.\n"
               "Needs rewind recording on. Refused, with the reason, when the stretch to\n"
               "replay used a card that talks to the host (microSD, Wi-Fi, RTC...).")) {
        host.go(Verb::StepBack, 0);
        report();
    }
    if (button("Run Back", "debugger.btn.RunBack",
               "Backwards to the last instruction a breakpoint would have stopped at:\n"
               "\"how did I get here?\", answered by where the program last was.\n"
               "Same rules as Step Back; it searches up to a minute of the timeline.")) {
        host.go(Verb::RunBack, 0);
        report();
    }
    if (button("Reset", "debugger.btn.Reset", "Hard reset: RAM cleared, ROMs reloaded (Ctrl+F5)") && host.reset) host.reset();

    // Why it stopped — only while the PC still sits on the stop: a manual Step
    // moves on and the line goes with it.
    if (!snap.cpuRunning && st.stop != debug::Stop::None && snap.programCounter == st.stopAddress)
        ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.40f, 1.0f), "%s @ $%04X", stopName(st.stop),
                           static_cast<unsigned>(st.stopAddress));
    if (host.emulation->isCpuWatchpointTripped() && !snap.cpuRunning)      // halts AFTER the access
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.30f, 1.0f), "WATCHPOINT: %s $%04X",
                           host.emulation->getCpuWatchIsWrite() ? "WRITE" : "READ",
                           static_cast<unsigned>(host.emulation->getCpuWatchAddress()));
    if (uiprobe::enabled()) {
        uiprobe::setf("debugger.pc", "%04X", static_cast<unsigned>(snap.programCounter));
        uiprobe::setf("debugger.cycles", "%llu", static_cast<unsigned long long>(snap.emulatedCycles));
        uiprobe::set("debugger.stop", !snap.cpuRunning && st.stop != debug::Stop::None ? stopName(st.stop) : "none");
        uiprobe::setf("debugger.drawn", "%d", ImGui::GetFrameCount());
        uiprobe::setf("debugger.breakpoints", "%d", st.count);
        uiprobe::setf("debugger.sourceLines", "%zu", sourceMap_.at.size());
    }
    ImGui::Separator();
}

void DebuggerPanels_ImGui::renderBreakpoints(const Host& host)
{
    const EmulationSnapshot& snap = *host.snapshot;

    // Stopwatch: cycles since the mark. Measure a routine by marking at its
    // entry and reading at a breakpoint on its exit.
    ImGui::Spacing();
    ImGui::Text("Cycles: %llu", static_cast<unsigned long long>(snap.emulatedCycles));
    ImGui::SameLine();
    const uint64_t since = snap.emulatedCycles >= cycleMark_ ? snap.emulatedCycles - cycleMark_ : 0;
    ImGui::Text("  since mark: %llu", static_cast<unsigned long long>(since));
    ImGui::SameLine();
    if (ImGui::SmallButton("Mark")) cycleMark_ = snap.emulatedCycles;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Zero the stopwatch here. 1 cycle = 0.978 us on an Apple-1.");

    const debug::State st = host.emulation->debugState();

    ImGui::Spacing();
    ImGui::Text("Breakpoint:");
    ImGui::SameLine();
    const bool enter = hexField("##bpAddr", bpAddr_, sizeof bpAddr_, 3.5f);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em(5.0f));
    ImGui::Combo("##bpCond", &bpCond_, kCondNames, IM_ARRAYSIZE(kCondNames));
    if (bpCond_ != 0) {
        ImGui::SameLine();
        hexField("##bpVal", bpValue_, sizeof bpValue_, 2.0f);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em(5.5f));
    ImGui::InputInt("skip##bpIgnore", &bpIgnore_, 1, 10);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Matching passes to let through before stopping");
    bpIgnore_ = std::max(0, bpIgnore_);
    ImGui::SameLine();
    if (ImGui::Button("Add##bp") || enter) {
        uint16_t address = 0;
        if (WatchList::parseAddress(bpAddr_, address)) {
            Command c;
            c.verb = Verb::SetBreakpoint;
            c.bp.address = address;
            c.bp.cond = static_cast<debug::Cond>(bpCond_);
            c.bp.value = static_cast<uint8_t>(std::strtoul(bpValue_, nullptr, 16));
            c.bp.ignore = static_cast<uint32_t>(bpIgnore_);
            host.emulation->debugCommand(c);
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Halt just before the instruction at this address executes.\n"
                          "Up to %d breakpoints; each may ask for a register value.",
                          debug::kMaxBreakpoints);

    for (int i = 0; i < st.count; ++i) {
        const debug::Breakpoint& b = st.breakpoints[static_cast<std::size_t>(i)];
        ImGui::PushID(i);
        if (ImGui::SmallButton("x")) {
            Command c; c.verb = Verb::ClearBreakpoint; c.bp = b;
            host.emulation->debugCommand(c);
        }
        ImGui::SameLine();
        bool enabled = b.enabled;
        if (ImGui::Checkbox("##on", &enabled)) {
            Command c; c.verb = Verb::SetBreakpoint; c.bp = b; c.bp.enabled = enabled;
            host.emulation->debugCommand(c);
        }
        ImGui::SameLine();
        const std::string* name = host.symbols ? host.symbols->find(b.address) : nullptr;
        char cond[24] = "";
        if (b.cond != debug::Cond::Always)
            std::snprintf(cond, sizeof cond, "  %s $%02X", kCondNames[static_cast<int>(b.cond)],
                          static_cast<unsigned>(b.value));
        ImGui::Text("$%04X%s%s%s  passes %u%s%s", static_cast<unsigned>(b.address),
                    name ? " " : "", name ? name->c_str() : "", cond, b.passes,
                    b.ignore ? "  (skipping)" : "",
                    b.owner == debug::Owner::Bench ? "  [DevBench line]" : "");
        if (b.ignore && ImGui::IsItemHovered())
            ImGui::SetTooltip("Stops from pass %u on", b.ignore + 1);
        ImGui::PopID();
    }
    if (st.count == 0) ImGui::TextDisabled("  (no breakpoint)");

    // Memory watchpoints — halt after a read/write, optionally only when the
    // byte there equals a value.
    ImGui::Spacing();
    ImGui::Text("Watchpoint:");
    ImGui::SameLine();
    const bool wpEnter = hexField("##wpAddr", wpAddr_, sizeof wpAddr_, 3.5f);
    ImGui::SameLine(); ImGui::Checkbox("R", &wpRead_);
    ImGui::SameLine(); ImGui::Checkbox("W", &wpWrite_);
    ImGui::SameLine(); ImGui::Checkbox("==", &wpUseValue_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Stop only when the byte at the address equals this value\n"
                          "after the access");
    if (wpUseValue_) { ImGui::SameLine(); hexField("##wpVal", wpValue_, sizeof wpValue_, 2.0f); }
    ImGui::SameLine();
    if (ImGui::Button("Add##wp") || wpEnter) {
        uint16_t address = 0;
        if (WatchList::parseAddress(wpAddr_, address) && (wpRead_ || wpWrite_)) {
            host.emulation->setCpuWatchpoint(address, wpRead_, wpWrite_);
            if (wpUseValue_)
                send(host, Verb::SetWatchValue, address,
                     static_cast<uint8_t>(std::strtoul(wpValue_, nullptr, 16)));
            else
                send(host, Verb::ClearWatchValue, address);
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Halt after the CPU reads (R) and/or writes (W) this address.\n"
                          "A read-watch also fires if the address is executed as code.");
    const int wpCount = host.emulation->cpuWatchpointCount();
    ImGui::SameLine();
    ImGui::BeginDisabled(wpCount == 0);
    if (ImGui::Button("Clear all##wp")) {
        host.emulation->clearAllCpuWatchpoints();
        for (int i = 0; i < st.watchValueCount; ++i)
            send(host, Verb::ClearWatchValue, st.watchValues[static_cast<std::size_t>(i)].address);
    }
    ImGui::EndDisabled();
    if (wpCount > 0) {
        constexpr int kMaxShown = 16;
        const auto armed = host.emulation->listCpuWatchpoints(kMaxShown);
        for (const auto& [addr, flags] : armed) {
            ImGui::PushID(0x10000 + addr);
            if (ImGui::SmallButton("x")) {
                host.emulation->clearCpuWatchpoint(addr);
                send(host, Verb::ClearWatchValue, addr);
            }
            ImGui::PopID();
            ImGui::SameLine();
            char value[16] = "";
            for (int i = 0; i < st.watchValueCount; ++i)
                if (st.watchValues[static_cast<std::size_t>(i)].address == addr)
                    std::snprintf(value, sizeof value, "  == $%02X",
                                  static_cast<unsigned>(st.watchValues[static_cast<std::size_t>(i)].value));
            ImGui::Text("$%04X  %s%s%s", static_cast<unsigned>(addr),
                        (flags & 0x01) ? "R" : "-", (flags & 0x02) ? "W" : "-", value);
        }
        if (wpCount > static_cast<int>(armed.size()))
            ImGui::TextDisabled("  ... (%d more)", wpCount - static_cast<int>(armed.size()));
    }
}

// ── The console's read-only sections (moved from MainWindow_DebugWindows) ──────

void DebuggerPanels_ImGui::renderRegisters(const Host& host)
{
    // Two rows, no header: the registers, then the instruction under the PC.
    // (They were a seven-line table under a collapsing header; the listing and
    // the logs below are what needs the height.)
    const EmulationSnapshot& snap = *host.snapshot;
    const uint8_t p = snap.statusRegister;
    ImGui::Text("PC $%04X   A $%02X   X $%02X   Y $%02X   SP $%02X   P $%02X ", static_cast<unsigned>(snap.programCounter),
                static_cast<unsigned>(snap.accumulator), static_cast<unsigned>(snap.xRegister),
                static_cast<unsigned>(snap.yRegister), static_cast<unsigned>(snap.stackPointer), static_cast<unsigned>(p));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("A = %u   X = %u   Y = %u   stack at $01%02X", static_cast<unsigned>(snap.accumulator),
                          static_cast<unsigned>(snap.xRegister), static_cast<unsigned>(snap.yRegister),
                          static_cast<unsigned>(snap.stackPointer));
    // The flags: a set one bright and upper-case, a clear one dim and lower-case.
    static constexpr char kFlags[8] = {'N', 'V', '-', 'B', 'D', 'I', 'Z', 'C'};
    for (int bit = 7; bit >= 0; --bit) {
        const bool set = (p >> bit) & 1;
        const char letter = kFlags[7 - bit];
        ImGui::SameLine(0.0f, bit == 7 ? ImGui::GetStyle().ItemInnerSpacing.x : 0.0f);
        ImGui::TextColored(set ? ImVec4(1.0f, 0.90f, 0.35f, 1.0f) : ImVec4(0.45f, 0.47f, 0.52f, 1.0f), "%c",
                           set || letter == '-' ? letter : static_cast<char>(letter - 'A' + 'a'));
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemHovered(ImGuiHoveredFlags_RectOnly))
        ImGui::SetTooltip("N negative  V overflow  B break  D decimal  I interrupts off  Z zero  C carry");
    uiprobe::setf("debugger.registers", "PC=%04X A=%02X X=%02X Y=%02X SP=%02X P=%02X", static_cast<unsigned>(snap.programCounter),
                  static_cast<unsigned>(snap.accumulator), static_cast<unsigned>(snap.xRegister),
                  static_cast<unsigned>(snap.yRegister), static_cast<unsigned>(snap.stackPointer), static_cast<unsigned>(p));
    // The instruction under the PC, on one row: its bytes, its text, and what
    // its operand touches RIGHT NOW (the effective address and value with the
    // live X / Y; for a branch, whether it will be taken).
    {
        const uint16_t pc = snap.programCounter;
        int length = 1;
        const std::string text = disassemble6502(snap.memory.data(), pc, length, host.symbols);
        char bytes[12] = "";
        for (int i = 0; i < length && i < 3; ++i)
            std::snprintf(bytes + i * 3, sizeof bytes - static_cast<std::size_t>(i * 3), "%02X ",
                          static_cast<unsigned>(snap.memory[static_cast<uint16_t>(pc + i)]));
        ImGui::Text("> %-9s %s", bytes, text.c_str());
        const std::string touches = pom1::annotateOperand6502(snap.memory.data(), pc, snap.xRegister, snap.yRegister,
                                                             snap.statusRegister, /*evalBranch=*/true);
        if (!touches.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "  -> %s", touches.c_str());
        }
    }
    // The stack, on one row: the eight bytes above the pointer, the next to be pulled first.
    {
        const unsigned sp = snap.stackPointer;
        char row[64] = "";
        for (unsigned i = 0; i < 8; ++i)
            std::snprintf(row + i * 3, sizeof row - i * 3, "%02X ", static_cast<unsigned>(snap.memory[0x0100 + ((sp + i + 1) & 0xFF)]));
        ImGui::Text("Stack $01%02X: %s", (sp + 1) & 0xFF, row);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The eight bytes above the stack pointer; the leftmost is pulled next");
    }
    ImGui::Separator();
}

void DebuggerPanels_ImGui::renderInstructionStackLog(const Host& host)
{
    // System log: snapshot the process-wide RingBufferLogger captured by
    // pom1::initDefaultTeeLogger(). One pass of filtering by level.
    if (ImGui::CollapsingHeader("System Log")) {
        static int filterLevelIdx = static_cast<int>(pom1::LogLevel::Info);
        const char* kLevelLabels[] = { "DEBUG", "INFO", "WARN", "ERROR" };
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("Min level", &filterLevelIdx, kLevelLabels, IM_ARRAYSIZE(kLevelLabels));
        ImGui::SameLine();
        if (ImGui::Button("Clear Log")) {
            pom1::uiRingBuffer().clear();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Empty the in-app log ring buffer");
        ImGui::SameLine();
        bool brkTrace = host.emulation->isCpuBrkTraceEnabled();
        if (ImGui::Checkbox("BRK trace", &brkTrace)) {
            host.emulation->setCpuBrkTraceEnabled(brkTrace);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "When on, every BRK opcode logs CPU state, stack, recent\n"
                "control-flow transfers, and bus state at WARN level.\n"
                "Helpful to diagnose unexpected resets (BRK → Woz Monitor).");
        }
        ImGui::SameLine();
        if (ImGui::Button("Dump PC trace")) {
            host.emulation->dumpCpuPcTrace("manual PC trace");
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Dump the CPU's ring buffer of recent non-sequential PC\n"
                "transitions (JMP/JSR/RTS/branch/IRQ) to the log right now.");
        }

        ImGui::BeginChild("SystemLog", ImVec2(0, 220), true,
                          ImGuiWindowFlags_HorizontalScrollbar);
        const auto entries = pom1::uiRingBuffer().snapshot(
            static_cast<pom1::LogLevel>(filterLevelIdx));
        for (const auto& e : entries) {
            ImVec4 col;
            switch (e.level) {
                case pom1::LogLevel::Error: col = ImVec4(1.0f, 0.45f, 0.45f, 1.0f); break;
                case pom1::LogLevel::Warn:  col = ImVec4(1.0f, 0.85f, 0.40f, 1.0f); break;
                case pom1::LogLevel::Info:  col = ImVec4(0.85f, 0.95f, 1.00f, 1.0f); break;
                case pom1::LogLevel::Debug: col = ImVec4(0.65f, 0.65f, 0.65f, 1.0f); break;
            }
            ImGui::TextColored(col, "[%s] [%-5s] %s",
                               e.tag.c_str(),
                               pom1::levelName(e.level),
                               e.message.c_str());
        }
        // Auto-scroll to bottom when the user is already there.
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f) {
            ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndChild();
        ImGui::TextDisabled("Capacity: %zu entries", pom1::uiRingBuffer().capacity());
    }
}

// ── Watch ───────────────────────────────────────────────────────────────────

void DebuggerPanels_ImGui::renderWatchWindow(bool* open, const Host& host)
{
    if (!ImGui::Begin("Watch", open)) { ImGui::End(); return; }
    const uint8_t* memory = host.snapshot->memory.data();
    watch_.refresh(memory);

    const bool enter = hexField("##watchAddr", watchAddr_, sizeof watchAddr_, 3.5f);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em(5.5f));
    ImGui::Combo("##watchFmt", &watchFormat_, "byte\0word\0binary\0");
    ImGui::SameLine();
    if (ImGui::Button("Add") || enter) {
        uint16_t address = 0;
        if (WatchList::parseAddress(watchAddr_, address) &&
            watch_.add(address, static_cast<WatchEntry::Format>(watchFormat_)))
            watchDirty_ = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Show this address at all times. The machine keeps running:\n"
                          "to STOP on an access, use a watchpoint in the debugger.");
    ImGui::Separator();

    if (watch_.entries().empty()) ImGui::TextDisabled("No address watched.");
    std::size_t removeAt = watch_.entries().size();
    for (std::size_t i = 0; i < watch_.entries().size(); ++i) {
        const WatchEntry& e = watch_.entries()[i];
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::SmallButton("x")) removeAt = i;
        ImGui::SameLine();
        const std::string* name = host.symbols ? host.symbols->find(e.address) : nullptr;
        const std::string value = WatchList::valueText(e.format, WatchList::read(e, memory));
        const ImVec4 colour = WatchList::highlighted(e) ? ImVec4(1.0f, 0.75f, 0.25f, 1.0f)
                                                        : ImGui::GetStyleColorVec4(ImGuiCol_Text);
        ImGui::TextColored(colour, "$%04X  %-10s %s", static_cast<unsigned>(e.address),
                           value.c_str(), name ? name->c_str() : "");
        if (ImGui::BeginPopupContextItem("##watchMenu")) {
            if (ImGui::MenuItem("Byte"))   { watch_.setFormat(i, WatchEntry::Format::Byte);   watchDirty_ = true; }
            if (ImGui::MenuItem("Word"))   { watch_.setFormat(i, WatchEntry::Format::Word);   watchDirty_ = true; }
            if (ImGui::MenuItem("Binary")) { watch_.setFormat(i, WatchEntry::Format::Binary); watchDirty_ = true; }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (removeAt < watch_.entries().size()) { watch_.remove(removeAt); watchDirty_ = true; }
    ImGui::End();
}

// ── Disassembly listing ─────────────────────────────────────────────────────

std::string DebuggerPanels_ImGui::loadSourceMap(const std::string& path)
{
    std::vector<uint8_t> bytes;
    std::string error;
    // [F] 16 MB: a megademo's debug file is a few hundred KB.
    if (!pom1::readFileBounded(path, 16u * 1024u * 1024u, "source map", bytes, error)) return sourceNote_ = error;
    srcmap::Map map;
    if (!srcmap::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), map))
        return sourceNote_ = path + ": " + map.error;      // the map in use is left alone
    // A cc65 file names its sources; their text is read from disk — beside
    // the debug file first (where a Makefile leaves it), then as written.
    std::size_t withText = 0;
    const std::filesystem::path beside = pom1::fsPath(path).parent_path();
    for (std::size_t f = 0; f < map.files.size(); ++f) {
        if (f < map.text.size() && !map.text[f].empty()) { ++withText; continue; }
        for (const std::string& candidate : {pom1::utf8(beside / pom1::fsPath(map.files[f])), map.files[f]}) {
            std::string ignored;
            if (!pom1::readFileBounded(candidate, 4u * 1024u * 1024u, "source file", bytes, ignored)) continue;
            srcmap::setText(map, static_cast<int>(f),
                            std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            ++withText;
            break;
        }
    }
    sourceNote_ = std::to_string(map.at.size()) + " source lines from " + std::to_string(map.files.size()) +
                  " file(s), " + std::to_string(withText) + " with their text";
    sourceMap_ = std::move(map);
    sourcePath_ = path;
    return sourceNote_;
}


void DebuggerPanels_ImGui::renderListingWindow(bool* open, const Host& host)
{
    if (!ImGui::Begin("Disassembly", open)) { ImGui::End(); return; }
    if (uiprobe::enabled()) {
        const ImVec2 at = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
        uiprobe::setf("listing.window", "%.1f,%.1f,%.1f,%.1f", at.x, at.y, at.x + size.x, at.y + size.y);
        uiprobe::setf("listing.drawn", "%d", ImGui::GetFrameCount());
    }
    const EmulationSnapshot& snap = *host.snapshot;
    const uint8_t* memory = snap.memory.data();
    const debug::State st = host.emulation->debugState();

    ImGui::Checkbox("Follow PC", &listingFollowPc_);
    ImGui::SameLine();
    if (hexField("##goto", listingGoto_, sizeof listingGoto_, 3.5f)) {
        uint16_t address = 0;
        if (WatchList::parseAddress(listingGoto_, address)) showInListing(address);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("go to address");
    ImGui::SameLine();
    if (ImGui::Button(sourceMap_.empty() ? "Source..." : "Source *")) ImGui::OpenPopup("##source");
    probeItem("listing.btn.Source");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Show the SOURCE line above each instruction: load a cc65 debug file\n"
                          "(ld65 --dbgfile, objects built -g) or an ACME report (acme -r).\n%s",
                          sourceMap_.empty() ? "None loaded." : sourceNote_.c_str());
    if (ImGui::BeginPopup("##source")) {
        ImGui::TextDisabled("cc65 .dbg or ACME report");
        ImGui::SetNextItemWidth(em(28.0f));
        const bool entered = ImGui::InputTextWithHint("##sourcepath", "path of the file", sourceField_, sizeof sourceField_,
                                                      ImGuiInputTextFlags_EnterReturnsTrue);
        probeItem("listing.source.path");
        ImGui::SameLine();
        if ((ImGui::Button("Load") || entered) && sourceField_[0]) {
            const std::string said = loadSourceMap(sourceField_);
            if (host.status) host.status(said);
        }
        probeItem("listing.source.Load");
        ImGui::SameLine();
        if (ImGui::Button("Clear")) { sourceMap_ = srcmap::Map{}; sourceNote_.clear(); sourcePath_.clear(); }
        probeItem("listing.source.Clear");
        if (!sourceNote_.empty()) ImGui::TextWrapped("%s", sourceNote_.c_str());
        for (std::size_t f = 0; f < sourceMap_.files.size() && f < 24; ++f)
            ImGui::TextDisabled("%s%s", sourceMap_.files[f].c_str(),
                                f < sourceMap_.text.size() && !sourceMap_.text[f].empty() ? "" : "   (text not found)");
        ImGui::EndPopup();
    }
    ImGui::Separator();

    const uint16_t anchor = listingFollowPc_ ? snap.programCounter : listingAnchor_;
    const auto lengthOf = [memory](uint16_t pc) {
        int len = 1;
        disassemble6502(memory, pc, len);
        return len;
    };
    const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
    const int rows = std::max(8, static_cast<int>(ImGui::GetContentRegionAvail().y / rowHeight));
    const int before = listingFollowPc_ ? rows / 3 : 0;
    const std::vector<uint16_t> addresses =
        listingRows(listingStart(anchor, before, lengthOf), rows, lengthOf);

    ImGui::BeginChild("##listing", ImVec2(0, 0), false, ImGuiWindowFlags_NoScrollbar);
    if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0.0f && !addresses.empty()) {
        // Scrolling leaves the PC: up by guessing a start three rows above,
        // down by taking the fourth row as the new top.
        listingFollowPc_ = false;
        listingAnchor_ = ImGui::GetIO().MouseWheel > 0.0f
            ? listingStart(addresses.front(), 3, lengthOf)
            : addresses[std::min<std::size_t>(3, addresses.size() - 1)];
    }
    const srcmap::Line* shownLine = nullptr;      // the source line the previous row came from
    for (const uint16_t pc : addresses) {
        ImGui::PushID(pc);
        const debug::Breakpoint* bp = st.at(pc);
        const bool atPc = pc == snap.programCounter;
        // The source line, once, above the first instruction it produced.
        if (const srcmap::Line* from = sourceMap_.find(pc);
            from && (!shownLine || shownLine->file != from->file || shownLine->line != from->line)) {
            shownLine = from;
            const std::string* text = sourceMap_.textOf(*from);
            const std::string& file = sourceMap_.files[static_cast<std::size_t>(from->file)];
            const std::size_t slash = file.find_last_of("/\\");
            ImGui::TextColored(ImVec4(0.55f, 0.80f, 0.60f, 1.0f), "   %s:%d  %s",
                               file.c_str() + (slash == std::string::npos ? 0 : slash + 1), from->line,
                               text ? srcmap::shown(*text, 96).c_str() : "");
        }
        // Gutter: a click arms or drops a breakpoint on the row.
        if (ImGui::Selectable(bp ? (bp->enabled ? "@" : "o") : " ", false, 0, ImVec2(em(1.0f), 0))) {
            Command c;
            c.verb = bp ? Verb::ClearBreakpoint : Verb::SetBreakpoint;
            c.bp.address = pc;
            if (bp) c.bp.owner = bp->owner;
            host.emulation->debugCommand(c);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(bp ? "Remove the breakpoint" : "Break here");
        ImGui::SameLine();
        int len = 1;
        const std::string text = disassemble6502(memory, pc, len, host.symbols);
        char bytes[12] = "";
        for (int i = 0; i < len && i < 3; ++i)
            std::snprintf(bytes + i * 3, sizeof bytes - static_cast<std::size_t>(i * 3), "%02X ",
                          static_cast<unsigned>(memory[static_cast<uint16_t>(pc + i)]));
        const std::string* label = host.symbols ? host.symbols->find(pc) : nullptr;
        char line[160];
        std::snprintf(line, sizeof line, "%s $%04X  %-9s %s%s%s", atPc ? ">" : " ",
                      static_cast<unsigned>(pc), bytes, text.c_str(),
                      label ? "    ; " : "", label ? label->c_str() : "");
        if (atPc) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.90f, 0.35f, 1.0f));
        ImGui::Selectable(line, atPc);
        if (atPc) ImGui::PopStyleColor();
        if (ImGui::BeginPopupContextItem("##rowMenu")) {
            if (ImGui::MenuItem("Run to here")) host.go(Verb::RunTo, pc);
            if (ImGui::MenuItem("Set the PC here", nullptr, false, !snap.cpuRunning)) {
                send(host, Verb::SetPc, pc);
                if (host.status) host.status("PC moved by hand - the stack was not touched");
            }
            if (ImGui::MenuItem(bp ? "Remove the breakpoint" : "Break here")) {
                Command c;
                c.verb = bp ? Verb::ClearBreakpoint : Verb::SetBreakpoint;
                c.bp.address = pc;
                if (bp) c.bp.owner = bp->owner;
                host.emulation->debugCommand(c);
            }
            if (ImGui::MenuItem("Watch this address")) {
                if (watch_.add(pc, WatchEntry::Format::Byte)) watchDirty_ = true;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::End();
}

// The trace queue is drained here, on the UI thread, and written with no lock
// held: the emulation thread only ever pushes into a vector under its own lock.
void DebuggerPanels_ImGui::drainTrace(const Host& host)
{
    if (!traceFile_) return;
    debug::Report report;
    report.wantTrace = true;
    host.emulation->debugReport(report);
    traceDropped_ = report.traceDropped;
    char line[64];
    for (const debug::Regs& r : report.trace) {
        int len = 1;
        const std::string op = disassemble6502(host.snapshot->memory.data(), r.pc, len, host.symbols);
        debug::traceLine(r, line, sizeof line);
        std::fprintf(traceFile_.get(), "%s  %s\n", line, op.c_str());
    }
    traceLines_ += report.trace.size();
}

// ── Profiler and history ────────────────────────────────────────────────────

void DebuggerPanels_ImGui::renderProfilerWindow(bool* open, const Host& host)
{
    if (!ImGui::Begin("Profiler", open)) { ImGui::End(); return; }
    const debug::State st = host.emulation->debugState();

    if (st.tracing) drainTrace(host);

    bool profiling = st.profiling;
    if (ImGui::Checkbox("Profile", &profiling)) send(host, Verb::Profile, 0, 0, profiling);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Count visits and cycles per address. Costs one call per\n"
                          "instruction while on; nothing while off.");
    ImGui::SameLine();
    if (ImGui::Button("Reset")) { send(host, Verb::ResetProfile); reportAt_ = -1.0; }
    ImGui::SameLine();
    bool history = st.history;
    if (ImGui::Checkbox("History", &history)) send(host, Verb::History, 0, 0, history);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Keep the last %d instructions with their registers",
                          static_cast<int>(debug::kHistorySize));

    // The report is ~770 KB copied under the machine's lock: four times a
    // second is plenty for a table a human reads.
    const double now = ImGui::GetTime();
    if ((st.profiling || st.history) && (reportAt_ < 0.0 || now - reportAt_ > 0.25)) {
        reportAt_ = now;
        debug::Report report;
        report.wantProfile = st.profiling;
        report.wantHistory = st.history;
        host.emulation->debugReport(report);
        if (st.profiling) { visits_.swap(report.visits); cycles_.swap(report.cycles); }
        if (st.history) history_.swap(report.history);
        hottest_.clear();
        for (std::size_t pc = 0; pc < visits_.size(); ++pc)
            if (visits_[pc]) hottest_.push_back(static_cast<uint16_t>(pc));
        const std::size_t top = std::min<std::size_t>(hottest_.size(), 64);
        std::partial_sort(hottest_.begin(), hottest_.begin() + static_cast<std::ptrdiff_t>(top),
                          hottest_.end(),
                          [this](uint16_t a, uint16_t b) { return cycles_[a] > cycles_[b]; });
        hottest_.resize(top);
    }

    const auto writeText = [&host](const char* path, const std::string& text) {
        std::string error;
        std::error_code ec;
        std::filesystem::create_directories("logs", ec);   // a first run has no logs/ yet
        const bool ok = writeFileAtomic(std::string(path), text.data(), text.size(), error);
        if (host.status) host.status(ok ? std::string("Wrote ") + path : error);
    };

    if (ImGui::BeginTabBar("##profilerTabs")) {
        if (ImGui::BeginTabItem("Hot spots")) {
            if (ImGui::Button("Export callgrind") && !visits_.empty()) {
                const SymbolTable* symbols = host.symbols;
                // A symbol names the function from its address to the next
                // symbol or the end of its page; unnamed code is its page.
                std::string current;
                std::vector<std::string> names(0x10000);
                for (unsigned pc = 0; pc < 0x10000; ++pc) {
                    const std::string* s = symbols ? symbols->find(static_cast<uint16_t>(pc)) : nullptr;
                    if (s) current = *s;
                    else if ((pc & 0xFF) == 0) current = debug::pageName(static_cast<uint16_t>(pc));
                    names[pc] = current;
                }
                writeText("logs/pom1-profile.callgrind",
                          debug::callgrindText(visits_, cycles_,
                                               [&names](uint16_t pc) { return names[pc]; }));
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("logs/pom1-profile.callgrind - open it with KCachegrind / QCachegrind");
            uint64_t total = 0;
            for (const uint64_t c : cycles_) total += c;
            ImGui::SameLine();
            ImGui::Text("%llu cycles profiled", static_cast<unsigned long long>(total));
            if (ImGui::BeginTable("##hot", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                               ImGuiTableFlags_SizingFixedFit)) {
                ImGui::TableSetupColumn("address");
                ImGui::TableSetupColumn("cycles");
                ImGui::TableSetupColumn("%");
                ImGui::TableSetupColumn("visits");
                ImGui::TableHeadersRow();
                for (const uint16_t pc : hottest_) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    char label[64];
                    const std::string* name = host.symbols ? host.symbols->find(pc) : nullptr;
                    std::snprintf(label, sizeof label, "$%04X %s", static_cast<unsigned>(pc),
                                  name ? name->c_str() : "");
                    if (ImGui::Selectable(label, false, ImGuiSelectableFlags_SpanAllColumns))
                        showInListing(pc);
                    ImGui::TableNextColumn();
                    ImGui::Text("%llu", static_cast<unsigned long long>(cycles_[pc]));
                    ImGui::TableNextColumn();
                    ImGui::Text("%.1f", total ? 100.0 * static_cast<double>(cycles_[pc]) /
                                                static_cast<double>(total) : 0.0);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", visits_[pc]);
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Trace")) {
            if (!st.tracing) {
                if (ImGui::Button("Start trace")) {
                    std::error_code ec;
                    std::filesystem::create_directories("logs", ec);
                    traceFile_.reset(fopenUtf8("logs/pom1-trace.txt", "wb"));
                    traceLines_ = 0; traceDropped_ = 0;
                    if (traceFile_) send(host, Verb::Trace, 0, 0, true);
                    else if (host.status) host.status("Cannot create logs/pom1-trace.txt");
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Every instruction the CPU executes, with its registers,\n"
                                      "to logs/pom1-trace.txt (about 12 MB per second at 1 MHz).");
            } else if (ImGui::Button("Stop trace")) {
                send(host, Verb::Trace, 0, 0, false);
                drainTrace(host);
                traceFile_.reset();
                if (host.status) host.status("Wrote logs/pom1-trace.txt");
            }
            ImGui::Text("%llu instructions written", static_cast<unsigned long long>(traceLines_));
            if (traceDropped_)
                ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f),
                                   "%llu dropped: the window was not drawn often enough to keep up",
                                   static_cast<unsigned long long>(traceDropped_));
            ImGui::TextWrapped("The mnemonics are read from memory when the line is written: "
                               "self-modifying code shows its form at that instant, give or take a frame.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("History")) {
            if (ImGui::Button("Save to file") && !history_.empty()) {
                std::string text;
                char line[96];
                for (const debug::Regs& r : history_) {
                    int len = 1;
                    const std::string op = disassemble6502(host.snapshot->memory.data(), r.pc, len,
                                                           host.symbols);
                    std::snprintf(line, sizeof line, "%04X  A=%02X X=%02X Y=%02X SP=%02X P=%02X  ",
                                  static_cast<unsigned>(r.pc), static_cast<unsigned>(r.a),
                                  static_cast<unsigned>(r.x), static_cast<unsigned>(r.y),
                                  static_cast<unsigned>(r.sp), static_cast<unsigned>(r.p));
                    text += line; text += op; text += '\n';
                }
                writeText("logs/pom1-history.txt", text);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("logs/pom1-history.txt. The mnemonics are read from memory\n"
                                  "as it is NOW: self-modified code shows its latest form.");
            ImGui::BeginChild("##history");
            for (std::size_t i = history_.size(); i-- > 0;) {
                const debug::Regs& r = history_[i];
                int len = 1;
                const std::string op = disassemble6502(host.snapshot->memory.data(), r.pc, len,
                                                       host.symbols);
                ImGui::Text("$%04X  %-18s A=%02X X=%02X Y=%02X SP=%02X", static_cast<unsigned>(r.pc),
                            op.c_str(), static_cast<unsigned>(r.a), static_cast<unsigned>(r.x),
                            static_cast<unsigned>(r.y), static_cast<unsigned>(r.sp));
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

// ── Windows > Tools > Memory Heatmap ────────────────────────────────────────
//
// The 64 KB, one pixel a byte, live while
// the machine runs: what is being read (blue), written (red) and executed
// (green), fading with age, over a background lit by each byte's bits.
//
// The tool is fenarinarsa's (Cyril Lambin), written into French Touch's
// AppleWin fork (github.com/Fr3nchT0uch/AppleWin, branch `extended_debugger`);
// POM2 rewrote it as Tools > Memory Heatmap, and this is POM2's window cut
// down to the Apple-1's single flat 64 KB:
//
//   * a toolbar: the mode (how recent / how many), the three kinds as coloured
//     chips — they are the legend — the fade, Clear, Freeze, Fit, PNG, a View
//     popup, the hottest bytes since Clear, and Go to;
//   * zoom (wheel) down to the byte, its hex value in its cell and the
//     symbols where they fall; drag to pan; Home to fit; a minimap while
//     zoomed in (click it to move); below a pixel a byte the map is
//     MAX-POOLED (the hottest byte of each pixel wins);
//   * the zero page, the stack and the I/O page again, sixteen bytes a row,
//     beside the map or under it: the same bytes, hovered, clicked and asked
//     like the map's;
//   * a status line, always: the byte under the pointer (or the selected one),
//     its label, region, value, and its last read, write and execution — how
//     long ago, how many times, and by which instruction; or the range;
//   * click: select; shift-drag or shift-click: a range, in address order;
//     double-click: the listing; right click: breakpoint, run to, stop on
//     read / write, watch, the Memory Viewer, the last writer — on a range:
//     watchpoints on every byte, zoom, the Monitor's `lo.hi`;
//   * what the user chose is kept between sessions (ini/heatmap.settings).
//
// Draws and wires; the recording is AccessHeat.h and every decision about the
// picture is HeatmapView.h, both pure and tested. The recording runs only
// while this window is DRAWN — closed, collapsed, a hidden dock tab or a frame
// that draws no window at all, the CPU is handed nothing (heatmapFrame()) —
// and is cleared when the window shows again: what it held
// stopped at the hide, and a map with a hole in it must not pass for a live one.
// Every size is a multiple of the live font size (the interface zoom).

namespace {

ImU32 kindU32(int kind, float alpha = 1.0f)
{
    const heatview::Rgb c = heatview::kindColour(kind);
    return IM_COL32(c.r, c.g, c.b, static_cast<int>(255.0f * alpha));
}

// The order the chips and the status line show the kinds in.
constexpr int kOrder[AccessHeat::kKinds] = {AccessHeat::Write, AccessHeat::Read, AccessHeat::Exec};
constexpr const char* kChip[AccessHeat::kKinds] = {"Read", "Write", "Exec"};   // by Kind

// A value is read on its cell: light ink, dark on a cell that flashes.
ImU32 inkOn(uint32_t cell)
{
    return heatview::luma(cell) > 150 ? IM_COL32(12, 12, 16, 235) : IM_COL32(235, 235, 235, 220);
}

void ageText(double seconds, char* out, std::size_t size)
{
    if (seconds < 1.0) std::snprintf(out, size, "%.0f ms ago", seconds * 1000.0);
    else if (seconds < 120.0) std::snprintf(out, size, "%.1f s ago", seconds);
    else std::snprintf(out, size, "%.0f min ago", seconds / 60.0);
}

} // namespace

struct DebuggerPanels_ImGui::Heatmap {
    static constexpr bool kBottomUp = true;   // FT / Apple: $0000 at the bottom
    static constexpr const char* kSettings = "ini/heatmap.settings";

    AccessHeat data;                     // the copy that is drawn
    bool recording = false;              // this window asked the CPU for heat
    int  drawnFrame = -1;                // the last frame the window was drawn on
    bool frozen = false;
    bool atFit = true;                   // the view follows the window's size
    heatview::Options opt;
    bool optDirty = false;
    heatview::Transform xf;
    double refreshedAt = -1.0;
    bool repaint = true;
    int pooledTo = 0, miniSide = 0;
    std::vector<heatview::Cell> cells, work;   // every byte; then pooled for a texture
    std::vector<uint32_t> pixels;
    Texture* texture = nullptr;
    Texture* miniTexture = nullptr;

    bool selected = false, ranged = false;
    uint16_t selAddr = 0, anchor = 0, menuAddr = 0;
    heatview::Range range;
    bool menuRange = false;
    enum class Press { None, Map, Range, Mini } press = Press::None;
    bool dragged = false;
    char gotoText[8] = "";
    int hotKind = AccessHeat::Write;
    std::vector<heatview::Hot> hot;
    double hotAt = -1.0;                 // when the list was last taken
    std::string note;                    // "Saved …", for a few seconds
    double noteUntil = 0.0;

    // This frame: where things are, and the byte under the pointer.
    ImVec2 area, origin, end, windowPos, windowSize;
    float w = 0, ht = 0;
    heatview::MagMetrics metrics;
    heatview::MagLayout mag;
    heatview::MiniMap mini;
    bool hovered = false;
    uint16_t hoverAddr = 0;

    Heatmap();
    void saveOptions();
    void changed() { optDirty = true; repaint = true; }
    void select(uint16_t address) { selAddr = address; selected = true; ranged = false; }
    void click(uint16_t address);
    bool toolbar(const Host& host);                 // true: centre the view on the selection
    void pointer(const Host& host);
    void paint(const Host& host);
    void drawMap(const Host& host);
    void drawPages(const Host& host);
    void menu(DebuggerPanels_ImGui& panels, const Host& host);
    void status(const Host& host);
    void exportPng(const Host& host);
    void probe(const DebuggerPanels_ImGui& panels, const Host& host) const;
    float sx(float cx) const { return origin.x + xf.toScreenX(cx); }
    float sy(float cy) const { return origin.y + xf.toScreenY(cy); }
};

DebuggerPanels_ImGui::Heatmap::Heatmap()
{
    std::vector<uint8_t> bytes;
    std::string error;                   // no file yet: the defaults
    if (pom1::readFileBounded(kSettings, 4096, "heat map settings", bytes, error))
        opt = heatview::parseOptions(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

void DebuggerPanels_ImGui::Heatmap::saveOptions()
{
    optDirty = false;
    const std::string text = heatview::optionsText(opt) + "\n";
    std::error_code ec;
    std::filesystem::create_directories(pom1::fsPath("ini"), ec);
    std::string error;
    if (!pom1::writeFileAtomic(std::string(kSettings), text.data(), text.size(), error))
        pom1::log().warn("Heatmap", error);
}

DebuggerPanels_ImGui::DebuggerPanels_ImGui() = default;

DebuggerPanels_ImGui::~DebuggerPanels_ImGui()
{
    // The renderer may already be gone at exit; then the textures went with it.
    PomRenderer* r = heatmap_ ? pom1::renderer() : nullptr;
    if (r && heatmap_->texture) r->destroyTexture(heatmap_->texture);
    if (r && heatmap_->miniTexture) r->destroyTexture(heatmap_->miniTexture);
}

void DebuggerPanels_ImGui::heatmapFrame(EmulationController& emulation)
{
    // Called at the top of every frame: the window was not drawn on the last
    // one — closed, collapsed, a hidden tab, or nothing drawn at all (the
    // profile chooser) — so the CPU stops paying for a map nobody sees.
    const bool drawn = heatmap_ && heatmap_->drawnFrame >= ImGui::GetFrameCount() - 1;
    uiprobe::set("heatmap.recording", heatmap_ && heatmap_->recording && drawn ? "1" : "0");
    if (!heatmap_ || !heatmap_->recording || drawn) return;
    Command off;
    off.verb = Verb::Heat;
    emulation.debugCommand(off);
    heatmap_->recording = false;
}

bool DebuggerPanels_ImGui::heatmapLive() const
{
    return heatmap_ && heatmap_->recording && !heatmap_->frozen &&
           heatmap_->drawnFrame >= ImGui::GetFrameCount() - 1;
}

// ── Toolbar: wraps when the window is narrow ────────────────────────────────

bool DebuggerPanels_ImGui::Heatmap::toolbar(const Host& host)
{
    const ImGuiStyle& ui = ImGui::GetStyle();
    heatview::Style& style = opt.style;
    const float rowRight = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const auto next = [&](float width) {            // stay on the row if `width` still fits
        if (ImGui::GetItemRectMax().x + ui.ItemSpacing.x + width <= rowRight) ImGui::SameLine();
    };
    const auto buttonW = [&](const char* label) {
        return ImGui::CalcTextSize(label).x + ui.FramePadding.x * 2.0f;
    };
    if (ImGui::RadioButton("Recent", !style.cumulative)) { style.cumulative = false; changed(); }
    probeItem("heatmap.btn.Recent");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How recently each byte was touched: it fades with age");
    next(buttonW("Count") + em(1.5f));
    if (ImGui::RadioButton("Count", style.cumulative)) { style.cumulative = true; changed(); }
    probeItem("heatmap.btn.Count");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How many times each byte was touched since Clear");
    for (int kind : kOrder) {                       // the chips are the legend
        const auto k = static_cast<std::size_t>(kind);
        next(buttonW(kChip[kind]));
        const bool on = style.show[k];
        ImGui::PushStyleColor(ImGuiCol_Button, kindU32(kind, on ? 0.80f : 0.18f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kindU32(kind, on ? 1.0f : 0.35f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, kindU32(kind, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, on ? IM_COL32(0, 0, 0, 255) : IM_COL32(200, 200, 200, 255));
        if (ImGui::Button(kChip[kind])) { style.show[k] = !on; changed(); }
        probeItem(kind == AccessHeat::Write ? "heatmap.btn.Write" : kind == AccessHeat::Read ? "heatmap.btn.Read" : "heatmap.btn.Exec");
        ImGui::PopStyleColor(4);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Show the bytes %s", heatview::kindName(kind));
    }
    next(em(8.0f));
    ImGui::BeginDisabled(style.cumulative);
    ImGui::SetNextItemWidth(em(8.0f));
    if (ImGui::SliderFloat("##fade", &style.fadeSeconds, heatview::kFadeMin, heatview::kFadeMax, "fade %.2f s",
                           ImGuiSliderFlags_Logarithmic))
        changed();
    probeItem("heatmap.btn.fade");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("An access is at full colour when it happens and gone after this\n"
                          "much EMULATED time; what was touched since Clear keeps a dim tint");
    next(buttonW("Clear"));
    if (ImGui::Button("Clear")) { send(host, Verb::ClearHeat); refreshedAt = -1.0; }
    probeItem("heatmap.btn.Clear");
    next(buttonW("Freeze") + em(1.5f));
    ImGui::Checkbox("Freeze", &frozen);
    probeItem("heatmap.btn.Freeze");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep this picture; the recording carries on underneath");
    next(buttonW("Fit"));
    if (ImGui::Button("Fit")) atFit = true;
    probeItem("heatmap.btn.Fit");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The whole map (Home)");
    next(buttonW("PNG"));
    if (ImGui::Button("PNG")) exportPng(host);
    probeItem("heatmap.btn.PNG");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Save the map and the three pages to screenshots/");
    next(buttonW("View"));
    if (ImGui::Button("View")) ImGui::OpenPopup("##heatview");
    probeItem("heatmap.btn.View");
    next(buttonW("Hottest"));
    if (ImGui::Button("Hottest")) { ImGui::OpenPopup("##heathot"); hot.clear(); }
    probeItem("heatmap.btn.Hottest");
    next(em(4.0f) + buttonW("Go to"));
    ImGui::SetNextItemWidth(em(4.0f));
    bool go = ImGui::InputTextWithHint("##goto", "addr", gotoText, sizeof gotoText,
                                       ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase |
                                       ImGuiInputTextFlags_EnterReturnsTrue);
    probeItem("heatmap.btn.addr");
    ImGui::SameLine(0.0f, ui.ItemInnerSpacing.x);
    go |= ImGui::Button("Go to");
    probeItem("heatmap.btn.GoTo");
    bool centre = false;
    if (go && gotoText[0]) {
        select(static_cast<uint16_t>(std::strtoul(gotoText, nullptr, 16)));
        centre = true;
    }

    if (ImGui::BeginPopup("##heatview")) {
        if (ImGui::MenuItem("Minimap", nullptr, &opt.minimap)) changed();
        probeItem("heatmap.view.Minimap");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoomed in: the whole map in a corner, click it to move");
        if (ImGui::MenuItem("Labels", nullptr, &opt.labels)) changed();
        probeItem("heatmap.view.Labels");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoomed in: the symbols, where they fall");
        if (ImGui::MenuItem("Zero page, stack and I/O", nullptr, &opt.pages)) changed();
        probeItem("heatmap.view.Pages");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The three pages again, sixteen bytes a row");
        if (ImGui::MenuItem("Trail", nullptr, &style.trail)) changed();
        probeItem("heatmap.view.Trail");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("A byte touched since Clear keeps a dim tint");
        ImGui::EndPopup();
    }
    // A closed popup has no row to click: a test must not aim at where one WAS.
    if (!ImGui::IsPopupOpen("##heathot")) uiprobe::forget("heatmap.hot.");
    if (!ImGui::IsPopupOpen("##heatview")) uiprobe::forget("heatmap.view.");
    if (ImGui::BeginPopup("##heathot")) {
        ImGui::SetNextItemWidth(em(7.0f));
        const bool kindChanged = ImGui::Combo("##hotkind", &hotKind, "read\0written\0executed\0");
        ImGui::SameLine();
        ImGui::TextDisabled("most, since Clear");
        // The list is taken twice a second and NEVER while a button is down,
        // nor in the frame it comes up: two bytes with near-equal counts swap
        // rows at every refresh, and a row that moves between the press and
        // the release is a click lost. The release frame counts too — it is
        // the one where Selectable() answers, and a list taken just before it
        // puts another address under the pointer (ui_heatmap on the slow
        // macOS runners: the click on the hottest row did nothing, twice).
        const double clock = ImGui::GetTime();
        bool buttonUp = false;
        for (const bool released : ImGui::GetIO().MouseReleased) buttonUp |= released;
        const bool held = ImGui::IsAnyMouseDown() || buttonUp;
        if (kindChanged || hot.empty() || (!held && clock - hotAt > 0.5)) {
            hot = heatview::hottest(data, hotKind, 16);
            hotAt = clock;
        }
        if (hot.empty()) ImGui::TextDisabled("nothing yet");
        uiprobe::setf("heatmap.hot.count", "%zu", hot.size());
        for (const heatview::Hot& one : hot) {
            const std::string* name = host.symbols ? host.symbols->find(one.address) : nullptr;
            char label[96];
            std::snprintf(label, sizeof label, "$%04X  %-16s %u", one.address, name ? name->c_str() : "", one.count);
            // The row is the ADDRESS: its count changes at every refresh, and an
            // id made of the label would change between the press and the release.
            ImGui::PushID(static_cast<int>(one.address));
            const bool chosen = ImGui::Selectable(label);
            ImGui::PopID();
            if (chosen) { select(one.address); centre = true; }
            if (&one == &hot.front()) probeItem("heatmap.hot.first");
        }
        ImGui::EndPopup();
    }
    return centre;
}

// ── The pointer: the map, its minimap, the three pages ──────────────────────

void DebuggerPanels_ImGui::Heatmap::click(uint16_t address)
{
    if (ImGui::GetIO().KeyShift && selected) {          // shift-click: from the selected byte to this one
        range = heatview::rangeOf(selAddr, address);
        ranged = true;
        return;
    }
    const bool letGo = selected && !ranged && selAddr == address;   // a second click lets go
    select(address);
    selected = !letGo;
}

void DebuggerPanels_ImGui::Heatmap::pointer(const Host& host)
{
    const ImGuiIO& io = ImGui::GetIO();
    hovered = false;
    const auto more = [&](uint16_t address) {            // what every byte answers, wherever it is drawn
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            select(address);
            dragged = true;                              // the release that follows is not a click
            if (host.reveal) host.reveal(true, address);
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            menuAddr = address;
            menuRange = ranged && range.holds(address);
            ImGui::OpenPopup("##heatmenu");
        }
    };

    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##heatmap", ImVec2(w, ht),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool over = ImGui::IsItemHovered();
    const ImVec2 mouse(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
    const bool onMini = mini.holds(mouse.x, mouse.y);
    uint16_t under = 0;                                  // the byte under the pointer, held inside the map
    heatview::hit(std::clamp(xf.toCanvasX(mouse.x), 0.0f, 255.9f), std::clamp(xf.toCanvasY(mouse.y), 0.0f, 255.9f),
                  kBottomUp, under);
    if (over && !onMini) {
        if (io.MouseWheel != 0.0f) {
            heatview::zoomAt(xf, w, ht, mouse.x, mouse.y, std::pow(1.25f, io.MouseWheel), em(4.0f));
            atFit = xf.scale <= heatview::fit(w, ht).scale * 1.001f;
        }
        hovered = heatview::hit(xf.toCanvasX(mouse.x), xf.toCanvasY(mouse.y), kBottomUp, hoverAddr);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        dragged = false;
        press = onMini ? Press::Mini : io.KeyShift && !selected ? Press::Range : Press::Map;
        anchor = under;
    }
    const bool held = io.MouseDown[ImGuiMouseButton_Left];
    const bool moving = held && ImGui::IsMouseDragging(ImGuiMouseButton_Left);
    if (press == Press::Mini && held) {                  // click or drag in the minimap: go there
        heatview::miniPan(mini, xf, w, ht, mouse.x, mouse.y);
        atFit = false;
    } else if (press == Press::Map && io.KeyShift && moving && !dragged) {
        press = Press::Range;                            // shift-drag from a selected byte is a range too
    }
    if (press == Press::Range && moving) {
        dragged = true;
        range = heatview::rangeOf(anchor, under);
        ranged = true;
        selected = false;
    } else if (press == Press::Map && moving) {
        dragged = true;
        xf.panX -= io.MouseDelta.x / xf.scaleX;
        xf.panY -= io.MouseDelta.y / xf.scaleY;
        heatview::clampPan(xf, w, ht);
    }
    if (press != Press::None && !held) {                 // released
        if (press != Press::Mini && !dragged && hovered) click(hoverAddr);
        press = Press::None;
    }
    if (hovered) more(hoverAddr);

    // The pages: a byte there is the same byte, selected and asked the same way.
    if (mag.shown) {
        const float side = 16.0f * mag.cell;
        for (std::size_t i = 0; i < 3; ++i) {
            ImGui::SetCursorScreenPos(ImVec2(area.x + mag.x[i], area.y + mag.y[i]));
            ImGui::PushID(static_cast<int>(i));
            ImGui::InvisibleButton("##heatpage", ImVec2(side, side),
                                   ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            ImGui::PopID();
            int grid = 0;
            uint16_t address = 0;
            if (!ImGui::IsItemHovered() ||
                !heatview::magHit(mag, io.MousePos.x - area.x, io.MousePos.y - area.y, grid, address))
                continue;
            hovered = true;
            hoverAddr = address;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                click(address);
            more(address);
        }
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Home, false))
        atFit = true;
}

// ── The textures: pooled when a byte is smaller than a pixel ────────────────

void DebuggerPanels_ImGui::Heatmap::paint(const Host& host)
{
    const auto pool = [](float s) { return s >= 1.0f ? 256 : std::max(1, static_cast<int>(256.0f * s)); };
    const int pooledW = pool(xf.scaleX), pooledH = pool(xf.scaleY), pooled = pooledW * 1000 + pooledH;
    const int side = mini.shown ? std::min(256, static_cast<int>(mini.x1 - mini.x0)) : 0;
    PomRenderer* renderer = pom1::renderer();
    if (!renderer || !(repaint || pooled != pooledTo || side != miniSide || !texture)) return;
    repaint = false;
    pooledTo = pooled;
    miniSide = side;
    heatview::cells(data, host.snapshot ? host.snapshot->memory.data() : nullptr, opt.style, cells);
    work = cells;
    heatview::maxPool(work, pooledW, pooledH);
    heatview::paint(work, opt.style.cumulative, kBottomUp, pixels);
    if (!texture) texture = renderer->createTexture(256, 256, PomRenderer::Filter::Nearest);
    renderer->updateTexture(texture, pixels.data());
    if (!side) return;
    work = cells;
    heatview::maxPool(work, side, side);
    heatview::paint(work, opt.style.cumulative, kBottomUp, pixels);
    if (!miniTexture) miniTexture = renderer->createTexture(256, 256, PomRenderer::Filter::Nearest);
    renderer->updateTexture(miniTexture, pixels.data());
}

// ── The map ─────────────────────────────────────────────────────────────────

void DebuggerPanels_ImGui::Heatmap::drawMap(const Host& host)
{
    PomRenderer* renderer = pom1::renderer();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, end, IM_COL32(6, 7, 9, 255));
    dl->PushClipRect(origin, end, true);
    if (renderer && texture)
        dl->AddImage(renderer->asImTextureID(texture), ImVec2(sx(0.0f), sy(0.0f)),
                     ImVec2(sx(heatview::kCanvas), sy(heatview::kCanvas)));
    else
        dl->AddText(ImVec2(origin.x + em(0.5f), origin.y + em(0.5f)), IM_COL32(160, 160, 160, 255),
                    "No renderer: the heat map needs a window.");

    // The bytes in view.
    const float cellW = xf.scaleX, cellH = xf.scaleY;
    const int x0 = std::max(0, static_cast<int>(xf.toCanvasX(0.0f)));
    const int x1 = std::min(255, static_cast<int>(xf.toCanvasX(w)));
    const int r0 = std::max(0, static_cast<int>(xf.toCanvasY(0.0f)));
    const int r1 = std::min(255, static_cast<int>(xf.toCanvasY(ht)));
    const auto pageOf = [](int row) { return kBottomUp ? 255 - row : row; };
    const auto fx = [](int v) { return static_cast<float>(v); };

    // Zoomed in to the byte: its value in its cell, and a grid.
    const ImVec2 hexSize = ImGui::CalcTextSize("FF");
    if (host.snapshot && cells.size() >= AccessHeat::kBytes && cellW >= hexSize.x + 4.0f && cellH >= hexSize.y) {
        for (int row = r0; row <= r1; ++row) {
            for (int x = x0; x <= x1; ++x) {
                const auto address = static_cast<std::size_t>((pageOf(row) << 8) | x);
                char hex[4];
                std::snprintf(hex, sizeof hex, "%02X", host.snapshot->memory[address]);
                const ImVec2 at(sx(fx(x) + 0.5f) - hexSize.x * 0.5f, sy(fx(row) + 0.5f) - hexSize.y * 0.5f);
                // A value cut by the edge reads as another value: whole, or not at all.
                if (at.x < origin.x || at.x + hexSize.x > end.x) continue;
                dl->AddText(at, inkOn(heatview::compose(cells[address], opt.style.cumulative)), hex);
            }
        }
        for (int x = x0; x <= x1 + 1; ++x)
            dl->AddLine(ImVec2(sx(fx(x)), origin.y), ImVec2(sx(fx(x)), end.y),
                        (x & 0x0F) ? IM_COL32(0, 0, 0, 90) : IM_COL32(255, 255, 255, 60));
        for (int row = r0; row <= r1 + 1; ++row)
            dl->AddLine(ImVec2(origin.x, sy(fx(row))), ImVec2(end.x, sy(fx(row))), IM_COL32(0, 0, 0, 90));
    }

    // The range: its bytes in address order, a row at a time.
    if (ranged) {
        for (int row = r0; row <= r1; ++row) {
            int c0 = 0, c1 = 0;
            if (!heatview::rangeRow(range, pageOf(row), c0, c1)) continue;
            const ImVec2 a(sx(fx(c0)), sy(fx(row))), b(sx(fx(c1 + 1)), std::max(sy(fx(row + 1)), sy(fx(row)) + 1.0f));
            dl->AddRectFilled(a, b, IM_COL32(80, 230, 255, 56));
            if (cellH >= 4.0f) dl->AddRect(a, b, IM_COL32(80, 230, 255, 200));
        }
        if (cellH < 4.0f) {                              // rows too thin to outline one by one
            const int top = pageOf(range.hi >> 8), bottom = pageOf(range.lo >> 8);
            dl->AddRect(ImVec2(sx(0.0f) - 1.0f, sy(fx(std::min(top, bottom))) - 1.0f),
                        ImVec2(sx(heatview::kCanvas) + 1.0f, sy(fx(std::max(top, bottom) + 1)) + 1.0f),
                        IM_COL32(80, 230, 255, 200));
        }
    }

    // The symbols: a marker in the corner, the name above the value when there
    // is room, the whole name on a flag for the byte in hand.
    const heatview::LabelDraw labels =
        opt.labels && host.symbols ? heatview::labelDraw(cellW, cellH, ImGui::GetFontSize()) : heatview::LabelDraw::None;
    if (labels != heatview::LabelDraw::None) {
        const float font = ImGui::GetFontSize(), small = font * 0.7f, margin = (cellH - font) * 0.5f;
        const float tri = std::min(em(0.5f), std::min(cellW, cellH) * 0.35f);
        for (int row = r0; row <= r1; ++row) {
            for (int x = x0; x <= x1; ++x) {
                const auto address = static_cast<uint16_t>((pageOf(row) << 8) | x);
                const std::string* name = host.symbols->find(address);
                if (!name) continue;
                const ImVec2 a(sx(fx(x)), sy(fx(row))), b(sx(fx(x + 1)), sy(fx(row + 1)));
                dl->AddTriangleFilled(ImVec2(a.x + 1.0f, a.y + 1.0f), ImVec2(a.x + 1.0f + tri, a.y + 1.0f),
                                      ImVec2(a.x + 1.0f, a.y + 1.0f + tri), IM_COL32(120, 190, 255, 235));
                const bool inHand = (hovered && hoverAddr == address) || (selected && selAddr == address);
                if (inHand) {
                    const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(small, FLT_MAX, 0.0f, name->c_str());
                    const float y = a.y - size.y - 4.0f >= origin.y ? a.y - size.y - 4.0f : b.y + 1.0f;   // above, else below
                    const float left = std::max(origin.x, std::min(a.x, end.x - size.x - 8.0f));
                    dl->AddRectFilled(ImVec2(left, y), ImVec2(left + size.x + 8.0f, y + size.y + 3.0f),
                                      IM_COL32(16, 22, 36, 240), 3.0f);
                    dl->AddRect(ImVec2(left, y), ImVec2(left + size.x + 8.0f, y + size.y + 3.0f),
                                IM_COL32(120, 190, 255, 160), 3.0f);
                    dl->AddText(ImGui::GetFont(), small, ImVec2(left + 4.0f, y + 1.5f), IM_COL32(170, 215, 255, 255),
                                name->c_str());
                } else if (labels == heatview::LabelDraw::Name) {
                    dl->PushClipRect(ImVec2(a.x + tri + 2.0f, a.y), ImVec2(b.x - 1.0f, a.y + margin), true);
                    dl->AddText(ImGui::GetFont(), small, ImVec2(a.x + tri + 3.0f, a.y + (margin - small) * 0.5f),
                                IM_COL32(150, 205, 255, 230), name->c_str());
                    dl->PopClipRect();
                }
            }
        }
    }

    // Markers: the program counter, the stack pointer, the selection, the pointer.
    const auto outline = [&](uint16_t address, ImU32 colour) {
        float cx = 0, cy = 0;
        heatview::cellOrigin(address, kBottomUp, cx, cy);
        const float padX = std::max(0.0f, (em(0.35f) - cellW) * 0.5f);    // never smaller than a dot
        const float padY = std::max(0.0f, (em(0.35f) - cellH) * 0.5f);
        dl->AddRect(ImVec2(sx(cx) - padX - 1.0f, sy(cy) - padY - 1.0f),
                    ImVec2(sx(cx + 1.0f) + padX + 1.0f, sy(cy + 1.0f) + padY + 1.0f), colour);
    };
    if (host.snapshot) {
        outline(host.snapshot->programCounter, IM_COL32(255, 255, 255, 255));
        outline(static_cast<uint16_t>(0x0100 | host.snapshot->stackPointer), IM_COL32(255, 220, 60, 255));
    }
    if (selected) outline(selAddr, IM_COL32(80, 230, 255, 255));
    if (hovered) outline(hoverAddr, IM_COL32(255, 255, 255, 140));

    // The minimap: the whole map, and a rectangle on what the view holds.
    if (mini.shown) {
        const ImVec2 a(origin.x + mini.x0, origin.y + mini.y0), b(origin.x + mini.x1, origin.y + mini.y1);
        const float pad = std::floor(em(0.3f));
        const ImVec2 pa(a.x - pad, a.y - pad), pb(b.x + pad, b.y + pad);
        dl->AddRectFilled(pa, pb, IM_COL32(30, 33, 42, 222), em(0.35f));
        if (renderer && miniTexture)
            dl->AddImage(renderer->asImTextureID(miniTexture), a, b, ImVec2(0, 0), ImVec2(1, 1),
                         IM_COL32(255, 255, 255, 238));
        dl->AddRect(pa, pb, IM_COL32(255, 255, 255, 110), em(0.35f), 0, 1.2f);
        float vx0 = 0, vy0 = 0, vx1 = 0, vy1 = 0;
        heatview::miniView(mini, xf, w, ht, vx0, vy0, vx1, vy1);
        vx1 = std::max(vx1, vx0 + 3.0f); vy1 = std::max(vy1, vy0 + 3.0f);       // never thinner than it can be seen
        const ImVec2 va(origin.x + vx0, origin.y + vy0), vb(origin.x + vx1, origin.y + vy1);
        dl->AddRectFilled(va, vb, IM_COL32(255, 214, 90, 46));
        dl->AddRect(ImVec2(va.x - 2, va.y - 2), ImVec2(vb.x + 2, vb.y + 2), IM_COL32(0, 0, 0, 200), 2.0f, 0, 1.5f);
        dl->AddRect(ImVec2(va.x - 1, va.y - 1), ImVec2(vb.x + 1, vb.y + 1), IM_COL32(255, 222, 100, 255), 2.0f, 0, 2.0f);
        if (selected) {
            float cx = 0, cy = 0;
            heatview::cellOrigin(selAddr, kBottomUp, cx, cy);
            const float k = (mini.x1 - mini.x0) / heatview::kCanvas;
            dl->AddCircleFilled(ImVec2(a.x + (cx + 0.5f) * k, a.y + (cy + 0.5f) * k), em(0.18f),
                                IM_COL32(80, 230, 255, 255));
        }
    }
    dl->PopClipRect();

    // The gutter: the page of each row, as often as the lines fit.
    const float line = ImGui::GetTextLineHeight();
    const float left = origin.x - ImGui::CalcTextSize("$FF ").x;
    int step = 1;
    while (step < 256 && fx(step) * cellH < line * 1.3f) step *= 2;
    dl->PushClipRect(ImVec2(left, origin.y), ImVec2(origin.x, end.y), true);
    for (int page = 0; page < 256; page += step) {
        float y = sy(fx(pageOf(page)) + 0.5f) - line * 0.5f;
        if (y < origin.y - line || y > end.y) continue;
        if (page == 0 || page == 255) y = std::clamp(y, origin.y, end.y - line);   // the map's two ends stay readable
        char label[8];
        std::snprintf(label, sizeof label, "$%02X", page);
        dl->AddText(ImVec2(left, y), IM_COL32(150, 155, 165, 255), label);
    }
    dl->PopClipRect();
}

// ── Zero page, stack, I/O: sixteen bytes a row ──────────────────────────────

void DebuggerPanels_ImGui::Heatmap::drawPages(const Host& host)
{
    if (!mag.shown || cells.size() < AccessHeat::kBytes) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cell = mag.cell, line = ImGui::GetTextLineHeight();
    const float seam = cell >= 6.0f ? 1.0f : 0.0f;
    const ImVec2 hexSize = ImGui::CalcTextSize("FF");
    const bool values = host.snapshot && cell >= hexSize.x + 2.0f && cell >= hexSize.y;
    const bool marks = opt.labels && host.symbols && cell >= em(0.7f);
    const int tickEvery = cell >= line ? 1 : cell * 4.0f >= line ? 4 : 16;
    for (std::size_t i = 0; i < 3; ++i) {
        const heatview::MagPage& page = heatview::magPages()[i];
        const ImVec2 at(area.x + mag.x[i], area.y + mag.y[i]);
        dl->AddText(ImVec2(at.x, at.y - metrics.caption), IM_COL32(170, 176, 190, 255), page.title);
        for (int row = 0; row < 16; row += tickEvery) {
            char tick[8];
            std::snprintf(tick, sizeof tick, "$%X0", row);
            dl->AddText(ImVec2(at.x - metrics.gutter, at.y + static_cast<float>(row) * cell + (cell - line) * 0.5f +
                                                          (tickEvery > 1 ? (line - cell) * 0.5f : 0.0f)),
                        IM_COL32(150, 155, 165, 255), tick);
        }
        for (int b = 0; b < 256; ++b) {
            const auto address = static_cast<uint16_t>(page.base + b);
            const ImVec2 a(at.x + static_cast<float>(b & 15) * cell, at.y + static_cast<float>(b >> 4) * cell);
            const ImVec2 c(a.x + cell - seam, a.y + cell - seam);
            dl->AddRectFilled(a, c, heatview::compose(cells[address], opt.style.cumulative));
            if (values) {
                char hex[4];
                std::snprintf(hex, sizeof hex, "%02X", host.snapshot->memory[address]);
                dl->AddText(ImVec2(a.x + (cell - seam - hexSize.x) * 0.5f, a.y + (cell - seam - hexSize.y) * 0.5f),
                            inkOn(heatview::compose(cells[address], opt.style.cumulative)), hex);
            }
            if (marks && host.symbols->find(address)) {
                const float tri = cell * 0.35f;
                dl->AddTriangleFilled(a, ImVec2(a.x + tri, a.y), ImVec2(a.x, a.y + tri), IM_COL32(120, 190, 255, 235));
            }
        }
        const auto outline = [&](uint16_t address, ImU32 colour) {
            if ((address & 0xFF00) != page.base) return;
            const ImVec2 a(at.x + static_cast<float>(address & 15) * cell, at.y + static_cast<float>((address >> 4) & 15) * cell);
            dl->AddRect(ImVec2(a.x - 1.0f, a.y - 1.0f), ImVec2(a.x + cell - seam + 1.0f, a.y + cell - seam + 1.0f), colour);
        };
        if (host.snapshot) {
            outline(host.snapshot->programCounter, IM_COL32(255, 255, 255, 255));
            outline(static_cast<uint16_t>(0x0100 | host.snapshot->stackPointer), IM_COL32(255, 220, 60, 255));
        }
        if (selected) outline(selAddr, IM_COL32(80, 230, 255, 255));
        if (hovered) outline(hoverAddr, IM_COL32(255, 255, 255, 170));
    }
}

// ── Right click: a byte, or the range it lies in ────────────────────────────

void DebuggerPanels_ImGui::Heatmap::menu(DebuggerPanels_ImGui& panels, const Host& host)
{
    if (!ImGui::BeginPopup("##heatmenu")) {
        uiprobe::forget("heatmap.menu");          // a closed menu has no item to click
        uiprobe::set("heatmap.menu", "none");
        return;
    }
    uiprobe::set("heatmap.menu", menuRange ? "range" : "byte");
    // Every entry says where it is (UiProbe.h), under a key that does not
    // depend on the address in its label.
    const auto item = [](const char* label, const char* key, bool enabled = true) {
        const bool chosen = ImGui::MenuItem(label, nullptr, false, enabled);
        probeItem(key);
        return chosen;
    };
    EmulationController& emulation = *host.emulation;
    const float closeUp = std::max(xf.scale, em(1.4f));
    if (menuRange) {
        const heatview::Range r = range;
        const bool few = r.size() <= 256;                // a watchpoint a byte, each under the machine's lock
        ImGui::TextDisabled("$%04X-$%04X  %zu bytes", r.lo, r.hi, r.size());
        ImGui::Separator();
        const auto each = [&](bool onRead, bool onWrite) {
            for (std::size_t a = r.lo; a <= r.hi; ++a) {
                if (onRead || onWrite) emulation.setCpuWatchpoint(static_cast<uint16_t>(a), onRead, onWrite);
                else emulation.clearCpuWatchpoint(static_cast<uint16_t>(a));
            }
        };
        if (item("Stop when written", "heatmap.menu.StopWritten", few)) each(false, true);
        if (item("Stop when read", "heatmap.menu.StopRead", few)) each(true, false);
        if (item("Clear its watchpoints", "heatmap.menu.ClearWatch", few)) each(false, false);
        if (!few) ImGui::TextDisabled("watchpoints: 256 bytes at most");
        ImGui::Separator();
        if (item("Zoom on the range", "heatmap.menu.Zoom")) {
            heatview::frameRange(xf, w, ht, r, kBottomUp, em(4.0f));
            atFit = false;
        }
        char dump[32];
        std::snprintf(dump, sizeof dump, "%04X.%04X", r.lo, r.hi);
        char copy[48];
        std::snprintf(copy, sizeof copy, "Copy %s", dump);       // what the Monitor takes to dump it
        if (item(copy, "heatmap.menu.Copy")) ImGui::SetClipboardText(dump);
        if (item("Show in Memory Viewer", "heatmap.menu.MemoryViewer") && host.reveal) host.reveal(false, r.lo);
        if (item("Forget the range", "heatmap.menu.Forget")) ranged = false;
        ImGui::EndPopup();
        return;
    }
    const uint16_t a = menuAddr;
    const std::string* name = host.symbols ? host.symbols->find(a) : nullptr;
    ImGui::TextDisabled("$%04X %s", a, name ? name->c_str() : "");
    ImGui::Separator();
    if (item("Breakpoint here", "heatmap.menu.Breakpoint")) emulation.debugCommand(debug::breakAt(a));
    if (item("Run to here", "heatmap.menu.RunTo") && host.go) host.go(Verb::RunTo, a);
    if (item("Stop when written", "heatmap.menu.StopWritten")) emulation.setCpuWatchpoint(a, false, true);
    if (item("Stop when read", "heatmap.menu.StopRead")) emulation.setCpuWatchpoint(a, true, false);
    if (item("Add to Watch", "heatmap.menu.Watch") && panels.watch_.add(a, WatchEntry::Format::Byte)) panels.watchDirty_ = true;
    ImGui::Separator();
    if (item("Show in Disassembly", "heatmap.menu.Disassembly") && host.reveal) host.reveal(true, a);
    if (item("Show in Memory Viewer", "heatmap.menu.MemoryViewer") && host.reveal) host.reveal(false, a);
    if (item("Show on the map", "heatmap.menu.ShowOnMap")) {
        select(a);
        heatview::centreOn(xf, w, ht, a, kBottomUp, closeUp);
        atFit = false;
    }
    for (int rw = 0; rw < 2; ++rw) {                     // who touched it last
        const auto k = static_cast<std::size_t>(rw);
        if (!data.stamp[k][a]) continue;
        char label[48];
        std::snprintf(label, sizeof label, "Go to its last %s: $%04X", rw ? "writer" : "reader", data.who[k][a]);
        if (item(label, rw ? "heatmap.menu.LastWriter" : "heatmap.menu.LastReader")) {
            select(data.who[k][a]);
            heatview::centreOn(xf, w, ht, selAddr, kBottomUp, closeUp);
            atFit = false;
        }
    }
    ImGui::EndPopup();
}

// ── Status: the byte under the pointer, else the range, else the selection ──

void DebuggerPanels_ImGui::Heatmap::status(const Host& host)
{
    const auto colourOf = [](int kind) {
        const heatview::Rgb c = heatview::kindColour(kind);
        return ImVec4(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, 1.0f);
    };
    const bool noted = !note.empty() && ImGui::GetTime() < noteUntil;
    if (!hovered && ranged) {
        const heatview::RangeTotals t = heatview::totals(data, range);
        ImGui::Text("$%04X-$%04X", range.lo, range.hi);
        ImGui::SameLine();
        ImGui::TextDisabled("%zu bytes", range.size());
        if (frozen) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "FROZEN"); }
        if (noted) { ImGui::SameLine(); ImGui::TextDisabled("%s", note.c_str()); }
        bool first = true;
        for (int kind : kOrder) {
            const auto k = static_cast<std::size_t>(kind);
            if (!first) ImGui::SameLine(0.0f, em(1.2f));
            first = false;
            if (!t.bytes[k]) { ImGui::TextDisabled("never %s", heatview::kindName(kind)); continue; }
            ImGui::TextColored(colourOf(kind), "%s: %u bytes, %llux", heatview::kindName(kind), t.bytes[k],
                               static_cast<unsigned long long>(t.count[k]));
        }
        return;
    }
    if (hovered || selected) {
        const uint16_t a = hovered ? hoverAddr : selAddr;
        const std::string* name = host.symbols ? host.symbols->find(a) : nullptr;
        const heatview::Region* region = heatview::regionAt(a);
        ImGui::Text("$%04X", a);
        if (name) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.55f, 0.90f, 1.0f, 1.0f), "%s", name->c_str()); }
        if (region) { ImGui::SameLine(); ImGui::TextDisabled("%s", region->name); }
        if (host.snapshot) {
            const unsigned v = host.snapshot->memory[a];
            ImGui::SameLine();
            ImGui::Text("= $%02X (%u)", v, v);
        }
        if (frozen) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "FROZEN"); }
        if (noted) { ImGui::SameLine(); ImGui::TextDisabled("%s", note.c_str()); }
        const uint32_t now = data.now();
        bool first = true;
        for (int kind : kOrder) {
            const auto k = static_cast<std::size_t>(kind);
            if (!first) ImGui::SameLine(0.0f, em(1.2f));
            first = false;
            const uint32_t stamp = data.stamp[k][a];
            if (!stamp) { ImGui::TextDisabled("never %s", heatview::kindName(kind)); continue; }
            char age[24];
            ageText(heatview::secondsBetween(stamp, now), age, sizeof age);
            if (kind == AccessHeat::Exec)
                ImGui::TextColored(colourOf(kind), "%s %s, %ux", heatview::kindName(kind), age, data.count[k][a]);
            else
                ImGui::TextColored(colourOf(kind), "%s %s by $%04X, %ux", heatview::kindName(kind), age,
                                   data.who[k][a], data.count[k][a]);
        }
        return;
    }
    ImGui::TextDisabled("Wheel: zoom   Drag: pan   Shift-drag: range   Click: select   Double-click: listing   Right click: more");
    if (noted) ImGui::TextDisabled("%s", note.c_str());
    else ImGui::TextDisabled(frozen ? "FROZEN - the recording carries on underneath"
                                    : "$0000 at the bottom, one row a page. White: PC. Yellow: SP.");
}

// ── PNG: the map and the three pages, to screenshots/ ───────────────────────

void DebuggerPanels_ImGui::Heatmap::exportPng(const Host& host)
{
    const auto say = [&](const std::string& text) {
        note = text;
        noteUntil = ImGui::GetTime() + 6.0;
        if (host.status) host.status(text);
    };
    if (cells.size() < AccessHeat::kBytes) { say("PNG: nothing drawn yet"); return; }
    const heatview::Picture picture = heatview::exportPicture(cells, opt.style.cumulative, kBottomUp);
    // Encoded in memory, then written like every file the user owns: whole or
    // not at all, and through a UTF-8 path (stb's own fopen is narrow).
    std::vector<unsigned char> png;
    const auto sink = [](void* context, void* bytes, int size) {
        auto& out = *static_cast<std::vector<unsigned char>*>(context);
        const auto* from = static_cast<const unsigned char*>(bytes);
        out.insert(out.end(), from, from + size);
    };
    if (!stbi_write_png_to_func(sink, &png, picture.width, picture.height, 4, picture.rgba.data(),
                                picture.width * 4) || png.empty()) {
        say("PNG: could not encode the picture");
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(pom1::fsPath("screenshots"), ec);
    char path[64] = "";
    for (int n = 1; n < 10000; ++n) {
        std::snprintf(path, sizeof path, "screenshots/heatmap_%03d.png", n);
        if (!std::filesystem::exists(pom1::fsPath(path), ec)) break;
    }
    std::string error;
    if (pom1::writeFileAtomic(std::string(path), png.data(), png.size(), error)) say(std::string("Saved ") + path);
    else say("PNG: " + error);
}

// ── What the window says about itself, for a test (UiProbe.h) ───────────────

void DebuggerPanels_ImGui::Heatmap::probe(const DebuggerPanels_ImGui& panels, const Host& host) const
{
    using uiprobe::set;
    using uiprobe::setf;
    const auto address = [](bool have, uint16_t a) {
        char text[8] = "none";
        if (have) std::snprintf(text, sizeof text, "%04X", a);
        return std::string(text);
    };
    setf("heatmap.drawn", "%d", ImGui::GetFrameCount());
    setf("heatmap.window", "%.1f,%.1f", windowPos.x, windowPos.y);
    setf("heatmap.windowSize", "%.1f,%.1f", windowSize.x, windowSize.y);
    setf("heatmap.map", "%.3f,%.3f,%.3f,%.3f", origin.x, origin.y, end.x, end.y);
    setf("heatmap.view", "%.6f,%.6f,%.6f,%.4f,%.4f", xf.scale, xf.scaleX, xf.scaleY, xf.panX, xf.panY);
    set("heatmap.atFit", atFit ? "1" : "0");
    set("heatmap.frozen", frozen ? "1" : "0");
    set("heatmap.selected", address(selected, selAddr));
    set("heatmap.hover", address(hovered, hoverAddr));
    if (ranged) setf("heatmap.range", "%04X-%04X", range.lo, range.hi);
    else set("heatmap.range", "none");
    set("heatmap.options", heatview::optionsText(opt));
    set("heatmap.note", ImGui::GetTime() < noteUntil ? note : std::string());
    if (mini.shown)
        setf("heatmap.mini", "%.1f,%.1f,%.1f,%.1f", origin.x + mini.x0, origin.y + mini.y0, origin.x + mini.x1,
             origin.y + mini.y1);
    else set("heatmap.mini", "none");
    if (mag.shown) setf("heatmap.pages", "%s,%s,%.0f", mag.beside ? "beside" : "under", mag.across ? "across" : "stacked", mag.cell);
    else set("heatmap.pages", "none");
    for (std::size_t i = 0; i < 3; ++i) {
        const std::string key = "heatmap.page." + std::to_string(i);
        if (mag.shown) setf(key, "%.1f,%.1f,%.1f,%.1f", area.x + mag.x[i], area.y + mag.y[i],
                            area.x + mag.x[i] + 16.0f * mag.cell, area.y + mag.y[i] + 16.0f * mag.cell);
        else set(key, "none");
    }
    // The recording: how many bytes carry each kind, and the selected byte's counts.
    std::size_t touched[AccessHeat::kKinds] = {};
    for (std::size_t k = 0; k < AccessHeat::kKinds; ++k)
        for (uint32_t stamp : data.stamp[k]) touched[k] += stamp != 0;
    setf("heatmap.touched", "write:%zu read:%zu exec:%zu", touched[AccessHeat::Write], touched[AccessHeat::Read],
         touched[AccessHeat::Exec]);
    if (selected) setf("heatmap.selected.counts", "write:%u read:%u exec:%u", data.count[AccessHeat::Write][selAddr],
                       data.count[AccessHeat::Read][selAddr], data.count[AccessHeat::Exec][selAddr]);
    else set("heatmap.selected.counts", "none");
    // What its menus did elsewhere.
    setf("debug.watchpoints", "%d", host.emulation->cpuWatchpointCount());
    setf("debug.breakpoints", "%d", host.emulation->debugState().count);
    setf("watch.count", "%zu", panels.watch_.entries().size());
    setf("listing.anchor", "%04X", panels.listingAnchor_);
    setf("listing.sourceLines", "%zu", panels.sourceMap_.at.size());
    set("listing.sourceNote", panels.sourceNote_);
    set("listing.followPc", panels.listingFollowPc_ ? "1" : "0");
}

// ── The window ──────────────────────────────────────────────────────────────

void DebuggerPanels_ImGui::renderHeatmapWindow(bool* open, const Host& host)
{
    const bool drawn = ImGui::Begin("Memory Heatmap", open,
                                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (!drawn || (open && !*open)) {    // not drawn: heatmapFrame() stops the recording
        ImGui::End();
        return;
    }
    if (!heatmap_) heatmap_ = std::make_unique<Heatmap>();      // 1.8 MB, on first use
    Heatmap& h = *heatmap_;
    h.drawnFrame = ImGui::GetFrameCount();
    h.windowPos = ImGui::GetWindowPos();
    h.windowSize = ImGui::GetWindowSize();
    if (!h.recording) {
        send(host, Verb::Heat, 0, 0, true);
        send(host, Verb::ClearHeat);
        h.recording = true;
        h.refreshedAt = -1.0;
    }
    const ImGuiStyle& ui = ImGui::GetStyle();
    const bool centre = h.toolbar(host);

    // Refresh: a 1.8 MB copy under the machine's lock, thirty times a second.
    const double nowTime = ImGui::GetTime();
    if (!h.frozen && (h.refreshedAt < 0.0 || nowTime - h.refreshedAt > 1.0 / 30.0)) {
        h.refreshedAt = nowTime;
        debug::Report report;
        report.heat = &h.data;
        host.emulation->debugReport(report);
        h.repaint = true;
    }

    // Where things go: the pages beside or under the map, the status under all.
    const float statusH = ImGui::GetTextLineHeightWithSpacing() * 2.0f + ui.ItemSpacing.y;
    const float gutter = ImGui::CalcTextSize("$FF ").x;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float areaW = std::max(avail.x, em(6.0f)), areaH = std::max(avail.y - statusH, em(4.0f));
    h.area = ImGui::GetCursorScreenPos();
    h.metrics.caption = ImGui::GetTextLineHeightWithSpacing();
    h.metrics.gutter = gutter;
    h.metrics.gap = em(0.8f);
    h.metrics.minCell = std::floor(em(0.42f));
    h.metrics.maxCell = std::floor(em(1.9f));
    h.mag = heatview::MagLayout{};
    h.mag.mapW = areaW; h.mag.mapH = areaH;
    if (h.opt.pages) h.mag = heatview::layoutMag(areaW, areaH, h.metrics);
    h.w = std::max(h.mag.mapW - gutter, em(4.0f));
    h.ht = std::max(h.mag.mapH, em(4.0f));
    h.origin = ImVec2(h.area.x + gutter, h.area.y);
    h.end = ImVec2(h.origin.x + h.w, h.origin.y + h.ht);
    if (h.atFit) h.xf = heatview::fit(h.w, h.ht);
    else {
        h.xf.scale = std::max(h.xf.scale, heatview::fit(h.w, h.ht).scale);
        heatview::clampPan(h.xf, h.w, h.ht);
    }
    if (centre) {
        heatview::centreOn(h.xf, h.w, h.ht, h.selAddr, Heatmap::kBottomUp, std::max(h.xf.scale, em(1.4f)));
        h.atFit = false;
    }
    // The minimap keeps out of the selected byte's way — but not while it is
    // being dragged in: it would jump from under the pointer.
    float avoidX = -1.0f, avoidY = -1.0f;
    if (h.selected && h.press != Heatmap::Press::Mini) {
        float cx = 0, cy = 0;
        heatview::cellOrigin(h.selAddr, Heatmap::kBottomUp, cx, cy);
        avoidX = h.xf.toScreenX(cx + 0.5f); avoidY = h.xf.toScreenY(cy + 0.5f);
    }
    h.mini = h.opt.minimap ? heatview::miniMap(h.xf, h.w, h.ht, ImGui::GetFontSize(), avoidX, avoidY)
                           : heatview::MiniMap{};

    h.pointer(host);
    h.paint(host);
    h.drawMap(host);
    h.drawPages(host);
    h.menu(*this, host);
    ImGui::SetCursorScreenPos(ImVec2(h.area.x, h.area.y + areaH + ui.ItemSpacing.y));
    h.status(host);
    if (h.optDirty && !ImGui::IsAnyMouseDown()) h.saveOptions();   // once the slider is let go
    if (uiprobe::enabled()) h.probe(*this, host);
    ImGui::End();
}

} // namespace pom1
