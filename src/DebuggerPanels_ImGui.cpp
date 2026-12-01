// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// DebuggerPanels_ImGui — see the header. Every width is a multiple of the live
// font size, so the panels follow the interface zoom without knowing about it.

#include "DebuggerPanels_ImGui.h"

#include "AtomicFile.h"
#include "Disassembler6502.h"
#include "DisasmListing.h"
#include "EmulationController.h"
#include "PomRenderer.h"
#include "Symbols.h"
#include "Utf8Path.h"

#include "Logger.h"
#include "imgui.h"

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

DebuggerPanels_ImGui::DebuggerPanels_ImGui() = default;

DebuggerPanels_ImGui::~DebuggerPanels_ImGui()
{
    // The renderer may already be gone at exit; then the texture went with it.
    if (heatTexture_)
        if (PomRenderer* r = pom1::renderer()) r->destroyTexture(heatTexture_);
}

// ── Inside the CPU Debug Console ────────────────────────────────────────────

void DebuggerPanels_ImGui::renderStopBanner(const Host& host)
{
    const debug::State st = host.emulation->debugState();
    const EmulationSnapshot& snap = *host.snapshot;
    // The stop is announced only while the PC still sits on it: a manual Step
    // moves on and the banner goes with it.
    if (!snap.cpuRunning && st.stop != debug::Stop::None && snap.programCounter == st.stopAddress) {
        ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.40f, 1.0f), ">> %s @ $%04X",
                           stopName(st.stop), static_cast<unsigned>(st.stopAddress));
        ImGui::SameLine();
        if (ImGui::SmallButton("Continue")) host.go(Verb::Continue, 0);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Run on. The instruction under the PC executes once\n"
                              "before any breakpoint on it can fire again.");
        ImGui::Separator();
    } else if (st.stepping && snap.cpuRunning) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.40f, 1.0f), ">> stepping... (Stop to give up)");
        ImGui::Separator();
    }

    // Watchpoint: halts AFTER the access, so resuming is a plain run.
    if (host.emulation->isCpuWatchpointTripped() && !snap.cpuRunning) {
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.30f, 1.0f), ">> WATCHPOINT: %s $%04X",
                           host.emulation->getCpuWatchIsWrite() ? "WRITE" : "READ",
                           static_cast<unsigned>(host.emulation->getCpuWatchAddress()));
        ImGui::SameLine();
        if (ImGui::SmallButton("Resume##wp")) host.go(Verb::Continue, 0);
        ImGui::Separator();
    }
}

void DebuggerPanels_ImGui::renderStepButtons(const Host& host)
{
    if (ImGui::Button("Step Over")) host.go(Verb::StepOver, 0);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("One instruction; a JSR runs its whole subroutine.\n"
                          "The return is found by stack frame, so a routine that\n"
                          "returns past inline data still ends the step.");
    ImGui::SameLine();
    if (ImGui::Button("Step Back")) {
        host.go(Verb::StepBack, 0);
        const debug::State after = host.emulation->debugState();
        if (after.note && host.status) host.status(after.note);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("One instruction backwards, by replaying from the rewind timeline.\n"
                          "Needs rewind recording on. Refused, with the reason, when the stretch to\n"
                          "replay used a card that talks to the host (microSD, Wi-Fi, RTC...).");
    ImGui::SameLine();
    if (ImGui::Button("Step Out")) host.go(Verb::StepOut, 0);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Run until the current subroutine returns to its caller");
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
    const EmulationSnapshot& snap = *host.snapshot;
    // Informations sur les registres
    if (ImGui::CollapsingHeader("Registers", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Columns(2, "RegisterColumns");
        
        ImGui::Text("Program Counter (PC):");
        ImGui::NextColumn();
        ImGui::Text("0x%04X", snap.programCounter);
        ImGui::NextColumn();
        
        ImGui::Text("Accumulator (A):");
        ImGui::NextColumn();
        ImGui::Text("0x%02X (%d)", snap.accumulator, snap.accumulator);
        ImGui::NextColumn();
        
        ImGui::Text("X Register:");
        ImGui::NextColumn();
        ImGui::Text("0x%02X (%d)", snap.xRegister, snap.xRegister);
        ImGui::NextColumn();
        
        ImGui::Text("Y Register:");
        ImGui::NextColumn();
        ImGui::Text("0x%02X (%d)", snap.yRegister, snap.yRegister);
        ImGui::NextColumn();
        
        ImGui::Text("Stack Pointer (SP):");
        ImGui::NextColumn();
        ImGui::Text("0x%02X", snap.stackPointer);
        ImGui::NextColumn();
        
        ImGui::Text("Status Register:");
        ImGui::NextColumn();
        uint8_t status = snap.statusRegister;
        ImGui::Text("0x%02X [%c%c%c%c%c%c%c%c]", status,
                   (status & 0x80) ? 'N' : 'n',  // Negative
                   (status & 0x40) ? 'V' : 'v',  // Overflow
                   (status & 0x20) ? '1' : '0',  // Unused
                   (status & 0x10) ? 'B' : 'b',  // Break
                   (status & 0x08) ? 'D' : 'd',  // Decimal
                   (status & 0x04) ? 'I' : 'i',  // Interrupt disable
                   (status & 0x02) ? 'Z' : 'z',  // Zero
                   (status & 0x01) ? 'C' : 'c'); // Carry
        
        ImGui::Columns(1);
    }
}

void DebuggerPanels_ImGui::renderInstructionStackLog(const Host& host)
{
    const EmulationSnapshot& snap = *host.snapshot;
    // Désassemblage de l'instruction courante
    if (ImGui::CollapsingHeader("Current Instruction", ImGuiTreeNodeFlags_DefaultOpen)) {
        uint16_t pc = snap.programCounter;
        int instrLen = 1;
        std::string disasm = disassemble6502(snap.memory.data(), pc, instrLen, host.symbols);

        ImGui::Text("PC: $%04X", pc);
        // Show raw bytes
        std::stringstream rawBytes;
        for (int i = 0; i < instrLen; i++) {
            if (i > 0) rawBytes << " ";
            rawBytes << std::hex << std::uppercase << std::setw(2) << std::setfill('0')
                     << (int)snap.memory[(pc + i) & 0xFFFF];
        }
        ImGui::Text("Bytes: %s", rawBytes.str().c_str());
        ImGui::Text("  %s", disasm.c_str());

        // Operand annotation: resolve the effective address + value (using
        // the live X/Y) and, for the branch under the PC, whether it will
        // be taken — the AppleWin-style "what does this touch right now?".
        std::string annot = pom1::annotateOperand6502(
            snap.memory.data(), pc,
            snap.xRegister, snap.yRegister,
            snap.statusRegister, /*evalBranch=*/true);
        if (!annot.empty())
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f),
                               "  -> %s", annot.c_str());
    }
    
    // Pile
    if (ImGui::CollapsingHeader("Stack", ImGuiTreeNodeFlags_DefaultOpen)) {
        uint8_t sp = snap.stackPointer;
        ImGui::Text("Stack Pointer: 0x01%02X", sp);
        
        ImGui::Text("Top 8 stack bytes:");
        ImGui::Columns(2, "StackColumns");
        for (int i = 0; i < 8; i++) {
            uint16_t addr = 0x0100 + ((sp + i + 1) & 0xFF);
            uint8_t value = snap.memory[addr];
            ImGui::Text("0x01%02X:", (sp + i + 1) & 0xFF);
            ImGui::NextColumn();
            ImGui::Text("0x%02X", value);
            ImGui::NextColumn();
        }
        ImGui::Columns(1);
    }
    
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

void DebuggerPanels_ImGui::renderListingWindow(bool* open, const Host& host)
{
    if (!ImGui::Begin("Disassembly", open)) { ImGui::End(); return; }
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
    for (const uint16_t pc : addresses) {
        ImGui::PushID(pc);
        const debug::Breakpoint* bp = st.at(pc);
        const bool atPc = pc == snap.programCounter;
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
    if ((st.profiling || st.history || st.heat) && (reportAt_ < 0.0 || now - reportAt_ > 0.25)) {
        reportAt_ = now;
        debug::Report report;
        report.wantProfile = st.profiling;
        report.wantHistory = st.history;
        report.wantHeat = st.heat;
        host.emulation->debugReport(report);
        if (st.profiling) { visits_.swap(report.visits); cycles_.swap(report.cycles); }
        if (st.history) history_.swap(report.history);
        if (st.heat) heat_.swap(report.heat);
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
        if (ImGui::BeginTabItem("Heat")) {
            // The whole 64 KB, one dot per byte: 256 x 256, the page down the
            // side ($00xx at the top) and the low byte across. Execute comes
            // from the profile; reads and writes are counted on the CPU's bus
            // accesses (the NMOS dummy cycles excluded).
            bool heatOn = st.heat;
            if (ImGui::Checkbox("Count reads and writes", &heatOn)) send(host, Verb::Heat, 0, 0, heatOn);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(em(7.0f));
            if (ImGui::Combo("##layer", &heatLayer_, "execute\0read\0write\0")) heatPixelsAt_ = -3.0;
            const auto count = [this](std::size_t address) -> uint64_t {
                if (heatLayer_ == 0) return address < cycles_.size() ? cycles_[address] : 0;
                const std::size_t at = (heatLayer_ == 1 ? 0u : 0x10000u) + address;
                return at < heat_.size() ? heat_[at] : 0;
            };
            PomRenderer* renderer = pom1::renderer();
            if (renderer && heatPixelsAt_ != reportAt_) {          // repaint when the report moved
                heatPixelsAt_ = reportAt_;
                uint64_t hottest = 1;
                for (std::size_t a = 0; a < 0x10000; ++a) hottest = std::max(hottest, count(a));
                const float scale = 1.0f / std::log1p(static_cast<float>(hottest));
                heatPixels_.resize(0x10000);
                for (std::size_t a = 0; a < 0x10000; ++a) {
                    const uint64_t c = count(a);
                    // Log scale: a loop body and the code around it are both visible.
                    const float heat = c ? 0.25f + 0.75f * std::log1p(static_cast<float>(c)) * scale : 0.0f;
                    heatPixels_[a] = c ? IM_COL32(static_cast<int>(255.0f * heat),
                                                  static_cast<int>(120.0f * heat),
                                                  static_cast<int>(40.0f * (1.0f - heat)), 255)
                                       : IM_COL32(18, 18, 24, 255);
                }
                if (!heatTexture_) heatTexture_ = renderer->createTexture(256, 256, PomRenderer::Filter::Nearest);
                renderer->updateTexture(heatTexture_, heatPixels_.data());
            }
            if (renderer && heatTexture_) {
                // Never under one screen pixel per byte: a smaller map drops dots
                // (nearest sampling), and a lone hot byte is what one looks for.
                const float side = std::max(256.0f, std::floor(std::min(ImGui::GetContentRegionAvail().x,
                                                                        ImGui::GetContentRegionAvail().y)));
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::Image(renderer->asImTextureID(heatTexture_), ImVec2(side, side));
                if (ImGui::IsItemHovered()) {
                    const ImVec2 m = ImGui::GetIO().MousePos;
                    const int lo = std::clamp(static_cast<int>((m.x - origin.x) * 256.0f / side), 0, 255);
                    const int hi = std::clamp(static_cast<int>((m.y - origin.y) * 256.0f / side), 0, 255);
                    const uint16_t address = static_cast<uint16_t>((hi << 8) | lo);
                    const std::string* name = host.symbols ? host.symbols->find(address) : nullptr;
                    ImGui::SetTooltip("$%04X %s: %llu %s", static_cast<unsigned>(address),
                                      name ? name->c_str() : "",
                                      static_cast<unsigned long long>(count(address)),
                                      heatLayer_ == 0 ? "cycles" : heatLayer_ == 1 ? "reads" : "writes");
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) showInListing(address);
                }
            } else {
                ImGui::TextDisabled("No renderer: the heat map needs a window.");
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

} // namespace pom1
