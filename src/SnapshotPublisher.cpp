// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud

#include "SnapshotPublisher.h"

#include <cstring>

#include "CassetteDevice.h"
#include "M6502.h"
#include "Memory.h"
#include "TMS9918.h"

void SnapshotPublisher::publish(Memory& mem, const M6502& cpu, bool cpuRunning)
{
    // Publish directly into latestSnapshot: its memory vector is already sized
    // to 64 KB, so a std::memcpy into the existing allocation avoids the
    // alloc-and-free of a fresh stack-constructed EmulationSnapshot every frame.
    std::lock_guard<decltype(snapshotMutex)> lock(snapshotMutex);
    EmulationSnapshot& snapshot = latestSnapshot;

    // Page-level dirty copy: Memory::memWrite sets one bit per touched page
    // (256 B). We walk the bitmap and memcpy only the dirty pages into the
    // snapshot's RAM mirror, then clear the bitmap so the next publish starts
    // fresh. Contiguous runs are collapsed into a single memcpy — typical
    // programs touch a handful of contiguous pages per frame (zero page,
    // stack, one or two program pages), so this is usually 1-3 memcpys of
    // a few hundred bytes each instead of a flat 64 KB copy. Idle Wozmon
    // (PIA polling only, no mem[] writes) has `anyDirtyPage() == false` and
    // the snapshot data stays fresh from the previous copy for free.
    if (mem.anyDirtyPage()) {
        const auto& pages = mem.getDirtyPages();
        const uint8_t* memPtr = mem.getMemoryPointer();
        uint8_t* dstPtr = snapshot.memory.data();
        int p = 0;
        while (p < 256) {
            if (!pages.test(static_cast<std::size_t>(p))) { ++p; continue; }
            const int runStart = p;
            while (p < 256 && pages.test(static_cast<std::size_t>(p))) ++p;
            const std::size_t offset = static_cast<std::size_t>(runStart) << 8;
            const std::size_t length = static_cast<std::size_t>(p - runStart) << 8;
            std::memcpy(dstPtr + offset, memPtr + offset, length);
        }
        mem.clearDirtyPages();
    }
    // Juke-Box reads come from the EEPROM buffer, not mem[]; mirror the
    // active ROM window into the snapshot every frame so the Memory Map and
    // hex viewer match the CPU (including after EEPROM writes in RW mode).
    if (mem.isJukeBoxEnabled()) {
        const JukeBox& jb = mem.getJukeBox();
        const uint8_t* rom = jb.getRomPointer();
        const size_t romSize = jb.getRomBufferSize();
        uint8_t* dst = snapshot.memory.data();
        const size_t pageOff = static_cast<size_t>(jb.getCurrentPage())
                               * JukeBox::kPageSize;
        if (jb.getJumper() == JukeBox::Jumper::RAM16_ROM32) {
            if (pageOff + JukeBox::kPageSize <= romSize)
                std::memcpy(dst + 0x4000, rom + pageOff, JukeBox::kPageSize);
        } else {
            const size_t subOff = static_cast<size_t>(jb.getCurrentSubPage())
                                  * JukeBox::kSubPageSize;
            if (pageOff + subOff + JukeBox::kSubPageSize <= romSize)
                std::memcpy(dst + 0x8000, rom + pageOff + subOff, JukeBox::kSubPageSize);
        }
    }
    // Same idea for CodeTank — the bus serves reads directly from the
    // CodeTank ROM buffer, so mirror the wired-in 16 kB half into the
    // snapshot for the Memory Viewer.
    if (mem.isCodeTankEnabled()) {
        const CodeTank& ct = mem.getCodeTank();
        const uint8_t* rom = ct.getRomPointer();
        const size_t romSize = ct.getRomSize();
        const size_t halfOff = (ct.getJumper() == CodeTank::Jumper::Upper16)
                               ? CodeTank::kHalfSize : 0u;
        if (halfOff + CodeTank::kHalfSize <= romSize)
            std::memcpy(snapshot.memory.data() + CodeTank::kBase,
                        rom + halfOff, CodeTank::kHalfSize);
    }
    snapshot.programCounter = cpu.getProgramCounter();
    if (cycleCounter) snapshot.emulatedCycles = *cycleCounter;
    snapshot.accumulator    = cpu.getAccumulator();
    snapshot.xRegister      = cpu.getXRegister();
    snapshot.yRegister      = cpu.getYRegister();
    snapshot.stackPointer   = cpu.getStackPointer();
    snapshot.statusRegister = cpu.getStatusRegister();
    snapshot.cpuRunning     = cpuRunning;
    snapshot.keyReady       = mem.isKeyReady();
    snapshot.lastKey        = mem.getLastKey();
    snapshot.writeInRom     = mem.getWriteInRom();
    snapshot.ramSizeKB      = mem.getRamSizeKB();
    snapshot.oorStrictMode  = mem.isOutOfRangeStrictMode();
    snapshot.vdpDroppedWrites = mem.getTMS9918().droppedWriteCount();

    CassetteDevice& cassette = mem.getCassetteDevice();
    snapshot.cassetteLoadedTape                = cassette.hasLoadedTape();
    snapshot.cassetteRecordedTape              = cassette.hasRecordedTape();
    snapshot.cassettePlaybackActive            = cassette.isPlaybackActive();
    snapshot.cassettePlaybackArmed             = cassette.isPlaybackArmed();
    snapshot.cassetteRewinding                 = cassette.isRewinding();
    snapshot.cassetteAudioAvailable            = cassette.isAudioAvailable();
    snapshot.cassettePlaybackPaused            = cassette.isPlaybackPaused();
    snapshot.cassetteAudioStreamMode           = cassette.isAudioStreamMode();
    snapshot.cassetteQueuedAudioSeconds        = cassette.getQueuedAudioSeconds();
    snapshot.cassettePlaybackPositionSeconds   = cassette.getPlaybackPositionSeconds();
    snapshot.cassettePlaybackTotalSeconds      = cassette.getPlaybackTotalSeconds();
    snapshot.cassetteLoadedTransitionCount     = cassette.getLoadedTransitionCount();
    snapshot.cassetteRecordedTransitionCount   = cassette.getRecordedTransitionCount();
    snapshot.cassetteVolume                    = cassette.getVolume();
    snapshot.cassetteLoadedTapePath            = cassette.getLoadedTapePath();
    snapshot.cassetteLoadInfo                  = cassette.getLoadInfo();

    // One value for "what is plugged", published beside the per-card bools the
    // peripheral sub-snapshots hang off. The UI reads THIS.
    snapshot.cards = mem.enabledCards();
    snapshot.sidEnabled     = mem.isSIDEnabled();
    snapshot.sidSpecialEditionEnabled = mem.isSIDSpecialEditionEnabled();
    snapshot.sidChipModel   = mem.getSID().getChipModel();
    snapshot.microSDEnabled = mem.isMicroSDEnabled();
    // TMS9918: skip when the card is unplugged — the UI doesn't render it so
    // stale snapshot contents are harmless and we save a 16 KB memcpy.
    if (mem.isTMS9918Enabled()) {
        mem.getTMS9918().copySnapshot(snapshot.tms9918);
    }
    snapshot.wifiModemEnabled = mem.isWiFiModemEnabled();
    if (snapshot.wifiModemEnabled) {
        mem.getWiFiModem().copySnapshot(snapshot.wifiModem);
    }
    snapshot.terminalCardEnabled = mem.isTerminalCardEnabled();
    if (snapshot.terminalCardEnabled) {
        mem.getTerminalCard().copySnapshot(snapshot.terminalCard);
    }
    snapshot.telemetryEnabled = mem.isTelemetryEnabled();
    if (snapshot.telemetryEnabled) {
        mem.getTelemetryPort().copySnapshot(snapshot.telemetry);
    }
    snapshot.a1ioRtcEnabled = mem.isA1IO_RTCEnabled();
    if (snapshot.a1ioRtcEnabled) {
        mem.getA1IO_RTC().copySnapshot(snapshot.a1ioRtc);
    }
    snapshot.jukeBoxEnabled = mem.isJukeBoxEnabled();
    // Always copy the Juke-Box snapshot — it's tiny (a path string + a
    // handful of flags) and the Hardware window wants to display the
    // current jumper/firmware state even when the card is "unplugged"
    // but loaded in the UI.
    mem.getJukeBox().copySnapshot(snapshot.jukeBox);
    snapshot.codeTankEnabled = mem.isCodeTankEnabled();
    mem.getCodeTank().copySnapshot(snapshot.codeTank);

    // PR-40 printer: always copy the snapshot so the UI can show recent
    // paper contents (and switch mode) even if the card is momentarily
    // unplugged via the menu — matches the Juke-Box pattern above.
    snapshot.pr40Enabled = mem.isPR40Enabled();
    mem.getPR40().copySnapshot(snapshot.pr40);

    // SWTPC GT-6144: skip the 768-byte framebuffer copy when the card is
    // unplugged (same rationale as TMS9918). Snapshot lingers at whatever
    // the UI last saw, which is harmless since the window is hidden.
    snapshot.gt6144Enabled = mem.isGT6144Enabled();
    if (snapshot.gt6144Enabled) {
        mem.getGT6144().copySnapshot(snapshot.gt6144);
    }

    // GEN2 release card: copy the last completed video frame's soft-switch
    // journal + bracketing display states. Cheap when idle (empty vector).
    snapshot.gen2Enabled = mem.isHgrFramebufferAttached();
    if (snapshot.gen2Enabled) {
        snapshot.gen2FiftyHz        = mem.isGen2FiftyHz();
        snapshot.gen2DisplayState   = mem.gen2DisplayState();
        snapshot.gen2FrameStartState = mem.gen2PublishedFrameStartState();
        snapshot.gen2VideoEvents    = mem.gen2PublishedVideoEvents();
        // Beam-accuracy Phase A: the GEN2 renderer must read the framebuffer from
        // the frame-atomic latch (frozen at the V-blank rollover), NOT the async
        // dirty-page copy above, so single-buffer animation never renders a
        // half-drawn frame. Overlay the latch onto $2000-$5FFF of the render
        // mirror (both HGR pages); the dirty-page copy still serves the hex/memory
        // views for the rest of RAM.
        std::memcpy(snapshot.memory.data() + 0x2000, mem.gen2FrameLatch(), 0x4000);

        // One more field in the ring when one has completed since the last
        // publish -- the scanner's position inside the field has wrapped. A
        // slice is at most 6 000 cycles against 17 030 per field, so no field
        // goes by unseen (WASM's 50 000-cycle slices can; the ring then keeps
        // the latest, which is all Memory still holds anyway). The text pages
        // are taken here, within one slice of the rollover: not beam-exact, but
        // no longer whatever they hold whenever the UI happens to draw.
        const uint64_t position = mem.peekGen2VideoCycle();
        if (snapshot.gen2Fields.empty() || position < gen2LastPosition_) {
            auto field = std::make_shared<pom1::Gen2Field>();
            field->seq = ++gen2FieldSeq_;
            std::memcpy(field->hgr.data(), mem.gen2FrameLatch(), field->hgr.size());
            std::memcpy(field->text.data(), mem.getMemoryPointer() + 0x0400, field->text.size());
            field->events     = snapshot.gen2VideoEvents;
            field->frameStart = snapshot.gen2FrameStartState;
            field->endState   = pom1::gen2EndState(field->frameStart, field->events);
            field->fiftyHz    = snapshot.gen2FiftyHz;
            snapshot.gen2Fields.push_back(std::move(field));
            if (snapshot.gen2Fields.size() > pom1::kGen2FieldRingCapacity)
                snapshot.gen2Fields.erase(snapshot.gen2Fields.begin());
        }
        gen2LastPosition_ = position;
    } else {
        snapshot.gen2VideoEvents.clear();
        snapshot.gen2Fields.clear();
    }
}

void SnapshotPublisher::setMovieStatus(uint8_t state, uint8_t verdict, uint64_t cycles,
                                       uint64_t length, uint32_t keys, uint32_t keysPlayed)
{
    std::lock_guard<decltype(snapshotMutex)> lock(snapshotMutex);
    latestSnapshot.movieState      = state;
    latestSnapshot.movieVerdict    = verdict;
    latestSnapshot.movieCycles     = cycles;
    latestSnapshot.movieLength     = length;
    latestSnapshot.movieKeys       = keys;
    latestSnapshot.movieKeysPlayed = keysPlayed;
}

void SnapshotPublisher::setMovieNote(bool cutPending, const std::string& note)
{
    std::lock_guard<decltype(snapshotMutex)> lock(snapshotMutex);
    latestSnapshot.movieCutPending = cutPending;
    latestSnapshot.movieNote = note;
}

void SnapshotPublisher::copyTo(EmulationSnapshot& out) const
{
    std::lock_guard<decltype(snapshotMutex)> lock(snapshotMutex);
    out = latestSnapshot;
}
