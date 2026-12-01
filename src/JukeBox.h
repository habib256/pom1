// POM1 Apple 1 Emulator - P-LAB Apple-1 Juke-Box
//
// Claudio Parmigiani and Jacopo Rosselli's Apple-1 Juke-Box (P-LAB, 2020-26):
// a storage ROM card that replaces cassette loads with an instant menu of
// bundled programs + BASIC + the Program Manager firmware. The card accepts
// two physically distinct chip variants:
//
//   - FLASH mode (default): paged read-only memory, 16 kB to 512 kB
//     (27c128..27c020, 29c020, 29c040, 39sf040). Divided into 32 kB pages;
//     the `Px` command (x in 0..F) writes the page number to a write-only
//     latch at $CA00 which drives the flash chip's high address lines.
//     Up to 16 pages x 32 kB = 512 kB addressable. With ROM MAP 16 kB
//     logical jumper the `Sx` command (x in 0..1) additionally selects
//     upper/lower 16 kB half of the current 32 kB page, via bit 4 of $CA00.
//
//   - EEPROM mode: a 32 kB 28c256 swapped in for save-capable single-page
//     operation. Writes from the Save Program at $B800 persist to the
//     backing file. Only one page; Px/Sx are no-ops. Real hardware takes
//     ~25 s to save 4 kB (we flush synchronously, no delay modelled).
//
// The CodeTank daughterboard variant (fixed 16 kB window at $4000) lives in
// CodeTank.h/.cpp now — it shares no state with the Juke-Box and is plugged
// independently from the Hardware menu.
//
// Physical jumper selects where the ROM window sits on the Apple-1 bus:
//
//   - RAM16/ROM32: window $4000-$BFFF (full 32 kB page visible).
//     User RAM capped at $3FFF.
//   - RAM32/ROM16: window $8000-$BFFF (upper or lower 16 kB half only,
//     selected by the Sx sub-page bit). User RAM extends to $7FFF.
//
// The Program Manager sits at file offset $7D00 within each page. Its
// first byte is $A5 (LDA zp); we use that as the firmware-present signature
// and scan all pages at plug-in to pick the lowest page with a valid
// signature as the default boot page. Guarantees BD00R drops the user at
// the `&' prompt on any well-formed ROM, even if the ROM builder left some
// pages without the Program Manager (as happens with build_jukebox_rom.py).
//
// Build roms/jukebox.rom via doc/JUKEBOX_ROM_CREATOR/build_jukebox_rom.py
// (Python, deterministic). P-LAB's 2-packer.sh is the original but depends
// on GNU-only tools.

#ifndef POM1_JUKEBOX_H
#define POM1_JUKEBOX_H

#include "CardTypes.h"
#include "Peripheral.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class JukeBox : public pom1::Peripheral {
public:
    std::string_view name() const override { return "Juke-Box"; }

    // Jumper position: which part of a 32 kB page is visible in the CPU
    // address space.
    // Definitions live at namespace scope in CardTypes.h so Memory.h can name
    // them without including this header (a nested type cannot be forward-
    // declared, and these two were what kept JukeBox.h in ~105 TU). The aliases
    // keep every existing `JukeBox::Jumper` / `JukeBox::ChipMode` spelling valid.
    using Jumper = pom1::JukeBoxJumper;

    // Physical chip socketed on the card. Per Parmigiani/Rosselli you
    // physically swap between one and the other; POM1 exposes it as a
    // user-selectable mode because the emulator has no socket.
    using ChipMode = pom1::JukeBoxChipMode;

    static constexpr size_t   kPageSize              = 0x8000;   // 32 kB
    static constexpr size_t   kSubPageSize           = 0x4000;   // 16 kB
    static constexpr size_t   kMinRomFileSize        = 0x4000;   // 16 kB
    static constexpr size_t   kMaxRomFileSize        = 0x80000;  // 512 kB
    static constexpr size_t   kEepromFileSize        = 0x8000;   // 32 kB
    // Read cap for readFileBounded: generous, so a slightly-oversize file
    // still gets the precise "out of range" message from loadRomImage().
    static constexpr size_t   kRomReadLimit          = 64u << 20;
    // Where Memory::loadJukeBoxRom looks, in order (via ResourceLocator).
    static constexpr const char* kDefaultRomNames[]  = {"roms/jukebox.rom", "jukebox.rom"};

    static constexpr uint16_t kRom32Base             = 0x4000;
    static constexpr uint16_t kRom32End              = 0xBFFF;
    static constexpr uint16_t kRom16Base             = 0x8000;
    static constexpr uint16_t kRom16End              = 0xBFFF;
    static constexpr uint16_t kBankRegisterAddr      = 0xCA00;   // Px / Sx latch
    static constexpr uint16_t kProgramManagerAddr    = 0xBD00;
    static constexpr uint16_t kProgramManagerOffset  = 0x7D00;   // within a page
    static constexpr uint16_t kSaveProgramAddr       = 0xB800;
    static constexpr uint16_t kSaveProgramOffset     = 0x7800;
    // First byte of the Program Manager (LDA zp). Per the RW manual the
    // signon prints "BD00: A5" right after BD00R.
    static constexpr uint8_t  kProgramManagerSignature = 0xA5;

    JukeBox();
    ~JukeBox();

    // Write the EEPROM buffer back to `romPath` NOW if a guest write left it
    // behind. The normal path is deferred: advanceCycles() flushes about one
    // emulated second after the LAST write, so a 4 kB BASIC save is one file
    // replacement, not four thousand truncate-and-rewrite passes over the
    // user's only copy. Called before anything that changes the buffer or the
    // path under it (load, clear, snapshot restore), on unplug, and at
    // destruction. Returns false when the write failed; the buffer stays dirty
    // and the next tick retries.
    bool flushPendingRom();
    bool hasPendingRomWrite() const { return romDirty; }

    // Reset any transient state. Does NOT wipe the ROM buffer or reset
    // romPath — matches real flash / EEPROM keeping contents across reset.
    // Does re-derive the default boot page (the CPU latch at $CA00 powers
    // up in an undefined state on the real card; we re-seat to a known-good
    // page so BD00R works immediately on hard reset).
    void reset() override;

    // Memory interface. Dispatched by PeripheralBus; the two address-space
    // handles (RAM16/ROM32 window + RAM32/ROM16 window) are registered by
    // Memory::setJukeBoxEnabled() and exactly one is active at a time.
    uint8_t readByte(uint16_t address) const;
    void    writeByte(uint16_t address, uint8_t value);

    // Bank-select latch at $CA00. Write-only on real hardware; POM1 returns
    // $FF on read since the Program Manager never reads it back (no
    // `AD 00 CA` in the disassembled firmware). Bits 0-3 = Px page, bit 4
    // = Sx sub-page; upper bits ignored.
    void writeBankRegister(uint8_t value);

    uint8_t getBankRegister() const { return bankRegister; }
    uint8_t getCurrentPage() const;      // 0..pageCount-1 (wraps for undersized ROMs)
    uint8_t getCurrentSubPage() const;   // 0 (lower) or 1 (upper)

    // Duplicate one 32 kB page over another inside the in-memory ROM buffer.
    // POM1-only authoring helper — real flash needs erase+program sequences
    // and a dedicated programmer; the EEPROM 28c256 has only one page so
    // this returns false there. Changes are RAM-only until the user saves
    // the ROM back to disk.
    bool copyPage(uint8_t fromPage, uint8_t toPage, std::string& error);

    // Persist the current in-memory ROM buffer back to `path` (or `romPath`
    // when `path` is empty). Used by the UI to commit page-copy edits.
    bool saveRomFile(const std::string& path, std::string& error) const;

    // Load a ROM file from disk. Accepts 16 kB..512 kB for Flash mode, exactly
    // 32 kB for EEPROM mode. Shorter flash files are padded with $FF up to
    // the nearest page boundary. `error` is populated on failure; previous
    // contents are preserved on error. Picks default boot page on success.
    bool loadRomFile(const std::string& path, std::string& error);
    // Same, from bytes already in memory — lets a caller do the disk read
    // BEFORE taking stateMutex (pom1::stageJukeBoxRom). `path` is recorded
    // as romPath exactly as loadRomFile would.
    bool loadRomImage(const std::vector<uint8_t>& bytes, const std::string& path,
                      std::string& error);
    // True once a ROM image is in the buffer (romPath non-empty). The one
    // accessor safe WITHOUT stateMutex: it only decides whether a disk read
    // is worth staging, and a stale answer costs a read, never correctness.
    bool isRomResident() const { return romResident.load(std::memory_order_acquire); }

    // Empty the ROM buffer. Drops romPath and pageCount. For EEPROM mode
    // this prepares an empty 32 kB slate; for Flash mode we start with a
    // single $FF page so the card is "installed but blank".
    void clearRom();

    // Firmware-present scan: returns true iff at least one page carries
    // `$A5` at file offset $7D00 within the page.
    bool hasFirmware() const;

    // True if the given page (0..15) has the Program Manager signature.
    // Out-of-range pages return false.
    bool pageHasFirmware(uint8_t page) const;

    // Lowest page index that passes `pageHasFirmware`, or 0 if none.
    uint8_t getBootPage() const { return bootPage; }

    // Re-scan the ROM for firmware pages and seat the bank register on
    // the lowest match. Called by loadRomFile() and reset(). Returns true
    // if a firmware page was found.
    bool pickDefaultBootPage();

    Jumper getJumper() const { return jumper; }
    void   setJumper(Jumper j) { jumper = j; }

    ChipMode getChipMode() const { return chipMode; }
    void     setChipMode(ChipMode m);

    // EEPROM write-protect jumper. Only meaningful in EEPROM mode. When
    // false, writes in the ROM window are silently dropped. When true and
    // chipMode == EEPROM28C256, writes land in the rom buffer and are
    // persisted to the backing file. In Flash mode writes are always
    // dropped regardless of this flag (real flash needs erase + program
    // command sequences, not modelled).
    bool   isWritable() const { return writable; }
    void   setWritable(bool w) { writable = w; }

    const std::string& getRomPath() const { return romPath; }
    size_t             getRomSize() const { return romSize; }
    uint8_t            getPageCount() const { return pageCount; }

    // Direct access to the ROM buffer. Size is `rom.size()` = at least
    // `kPageSize`, up to `kMaxRomFileSize`. Used by the Memory Viewer
    // and snapshot dumps.
    const uint8_t* getRomPointer() const { return rom.data(); }
    size_t         getRomBufferSize() const { return rom.size(); }

    struct Snapshot {
        std::string romPath;
        size_t      romSize         = 0;
        uint8_t     pageCount       = 0;
        uint8_t     bankRegister    = 0;
        uint8_t     currentPage     = 0;
        uint8_t     currentSubPage  = 0;
        uint8_t     bootPage        = 0;
        Jumper      jumper          = Jumper::RAM16_ROM32;
        ChipMode    chipMode        = ChipMode::Flash;
        bool        writable        = false;
        bool        firmwarePresent = false;
    };
    void copySnapshot(Snapshot& out) const;

    // Snapshot round-trip: bank-select latch ($CA00) + ROM buffer (writable
    // EEPROM modifications survive reload) + chipMode + jumper. The romPath
    // is written for human-readable diagnostics but ignored on load — the
    // path is set by Memory at construction. If the saved chipMode is
    // EEPROM, the buffer overrides any on-disk file; if Flash, the buffer
    // is restored too so paged-ROM state is consistent.
    void serialize(pom1::SnapshotWriter& writer) const override;
    void deserialize(pom1::SnapshotReader& reader) override;

    // ---------------- EEPROM 28c256 write-cycle timing ----------------
    //
    // Real 28c256 silicon needs a ~10 ms write cycle per byte. A second
    // byte arriving before the first cycle ends is silently rejected on
    // hardware (the chip is internally busy programming the storage cell;
    // some 28c256 revisions return inverted-data via I/O7 status polling).
    // POM1 emulates this when `siliconStrictMode` is ON — matches what the
    // TMS9918 does for VDP timing. When OFF the legacy behaviour stands
    // (every write lands instantly, no drops) so the UI Page-Copy /
    // Save-ROM operations are not throttled.
    //
    // `writeCycleCpu` is the per-byte busy duration in 6502 cycles.
    // Default = ceil(10 ms × 1 022 727 Hz) = 10 228 cycles. Min 1, max
    // unbounded (typically 5000..20000 = 5..20 ms).
    void setSiliconStrictMode(bool enabled) { siliconStrictMode = enabled; }
    bool isSiliconStrictMode() const { return siliconStrictMode; }
    void setEepromWriteCycleCpu(int cycles) { writeCycleCpu = std::max(1, cycles); }
    int  getEepromWriteCycleCpu() const { return writeCycleCpu; }
    void advanceCycles(int cycles);
    bool isEepromWriteBusy() const { return writeBusyCycles > 0; }
    int  getEepromWriteBusyCycles() const { return writeBusyCycles; }
    uint64_t getEepromWritesTotal() const { return eepromWritesTotal; }
    uint64_t getEepromWritesDropped() const { return eepromWritesDropped; }
    void resetEepromCounters() { eepromWritesTotal = 0; eepromWritesDropped = 0; }

private:
    // Convert a CPU address (inside the current ROM window) to an offset
    // into the `rom` buffer, honouring the current page + sub-page and the
    // physical jumper position. PeripheralBus has already routed the
    // access to us, so the address is guaranteed to sit inside the window.
    size_t fileOffsetForAddress(uint16_t address) const;

    // An EEPROM write changed the buffer: the backing file is now behind.
    // Arms the deferred flush below.
    void markRomDirty();

    // Initialise the buffer for Flash mode (single blank page, $FF filled).
    void initBlankFlash();
    // Initialise the buffer for EEPROM mode (32 kB, $FF filled).
    void initBlankEeprom();

    std::vector<uint8_t> rom;
    Jumper      jumper        = Jumper::RAM16_ROM32;
    ChipMode    chipMode      = ChipMode::Flash;
    bool        writable      = false;
    uint8_t     bankRegister  = 0;    // $CA00 latch value
    uint8_t     pageCount     = 0;    // rom.size() / kPageSize
    uint8_t     bootPage      = 0;    // chosen by pickDefaultBootPage
    std::string romPath;
    std::atomic<bool> romResident{false};  // mirrors !romPath.empty(), see isRomResident()
    size_t      romSize       = 0;    // original loaded file size (pre-pad)

    // EEPROM 28c256 write-cycle timing state. See setSiliconStrictMode().
    // Default writeCycleCpu = ceil(10 ms × CpuClock::POM1_CPU_CLOCK_HZ).
    bool        siliconStrictMode = false;
    int         writeCycleCpu     = 10228;  // 10 ms @ 1.022727 MHz
    int         writeBusyCycles   = 0;      // remaining busy cycles (decremented by advanceCycles)
    bool        romDirty          = false;  // buffer ahead of romPath (see flushPendingRom)
    int         flushDelayCycles  = 0;      // cycles left before the deferred flush
    uint64_t    eepromWritesTotal   = 0;
    uint64_t    eepromWritesDropped = 0;
};

#endif // POM1_JUKEBOX_H
