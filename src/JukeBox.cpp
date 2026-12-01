// POM1 Apple 1 Emulator - P-LAB Apple-1 Juke-Box implementation.
// Hardware design: Claudio Parmigiani and Jacopo Rosselli (P-LAB, 2020-26).
// See JukeBox.h for the card description and scope.

#include "JukeBox.h"
#include "AtomicFile.h"

#include "FileBytes.h"
#include "Logger.h"
#include "SnapshotIO.h"

#include <cstring>
#include <fstream>

namespace {
bool isPowerOfTwo(size_t n)
{
    return n > 0 && (n & (n - 1)) == 0;
}
} // namespace

JukeBox::JukeBox()
{
    initBlankFlash();
}

void JukeBox::reset()
{
    // Real card: $CA00 latch powers up in an undefined state. We re-seat
    // to the known-good boot page so BD00R always lands at the `&' prompt.
    pickDefaultBootPage();
}

void JukeBox::initBlankFlash()
{
    rom.assign(kPageSize, 0xFF);
    pageCount    = 1;
    bankRegister = 0;
    bootPage     = 0;
    romPath.clear();
    romResident.store(false, std::memory_order_release);
    romSize = 0;
}

void JukeBox::initBlankEeprom()
{
    rom.assign(kEepromFileSize, 0xFF);
    pageCount    = 1;
    bankRegister = 0;
    bootPage     = 0;
    romPath.clear();
    romResident.store(false, std::memory_order_release);
    romSize = 0;
}

void JukeBox::clearRom()
{
    flushPendingRom();   // the buffer and its path are about to go
    if (chipMode == ChipMode::EEPROM28C256) {
        initBlankEeprom();
    } else {
        initBlankFlash();
    }
}

void JukeBox::setChipMode(ChipMode m)
{
    if (chipMode == m) return;
    chipMode = m;
    // Switching modes clears the buffer — a physical chip swap is
    // equivalent to losing the previous chip's contents from POM1's
    // viewpoint. The caller should reload a ROM via Memory::loadJukeBoxRom.
    clearRom();
}

bool JukeBox::loadRomFile(const std::string& path, std::string& error)
{
    error.clear();
    std::vector<uint8_t> bytes;
    if (!pom1::readFileBounded(path, kRomReadLimit, "Juke-Box ROM", bytes, error))
        return false;
    return loadRomImage(bytes, path, error);
}

bool JukeBox::loadRomImage(const std::vector<uint8_t>& bytes,
                           const std::string& path, std::string& error)
{
    error.clear();
    if (bytes.empty()) {
        error = "Juke-Box ROM is empty: " + path;
        return false;
    }
    flushPendingRom();   // pending guest writes belong to the OUTGOING image
    const size_t rawSize = bytes.size();

    if (chipMode == ChipMode::EEPROM28C256) {
        if (rawSize != kEepromFileSize) {
            error = "EEPROM ROM must be exactly 32 kB (" +
                    std::to_string(rawSize) + " bytes provided)";
            return false;
        }
        rom.assign(bytes.begin(), bytes.end());
        pageCount = 1;
    } else {
        if (rawSize < kMinRomFileSize || rawSize > kMaxRomFileSize) {
            error = "Flash ROM size out of range (" +
                    std::to_string(rawSize) + " bytes; expected " +
                    std::to_string(kMinRomFileSize) + ".." +
                    std::to_string(kMaxRomFileSize) + ")";
            return false;
        }
        // Pad up to the nearest 32 kB boundary. The real card mirrors
        // smaller chips (e.g. a 16 kB EPROM shows the same contents in
        // pages 0 and 1); we pad with $FF, which is close enough for a
        // chip that has no page decode.
        size_t paddedSize = (rawSize + kPageSize - 1) & ~(kPageSize - 1);
        if (paddedSize < kPageSize) paddedSize = kPageSize;
        if (!isPowerOfTwo(paddedSize / kPageSize)) {
            // Mustn't happen with valid ROMs (16 kB padded = 32 kB = 1 page).
            // Round up defensively.
            size_t pages = paddedSize / kPageSize;
            while (!isPowerOfTwo(pages)) ++pages;
            paddedSize = pages * kPageSize;
        }
        rom.assign(paddedSize, 0xFF);
        std::memcpy(rom.data(), bytes.data(), rawSize);
        pageCount = static_cast<uint8_t>(paddedSize / kPageSize);
    }

    romPath = path;
    romResident.store(true, std::memory_order_release);
    romSize = rawSize;
    bankRegister = 0;
    pickDefaultBootPage();

    pom1::log().info("JukeBox",
        "ROM loaded: " + path +
        " (" + std::to_string(romSize) + " bytes, " +
        std::to_string(static_cast<int>(pageCount)) + " page(s), mode=" +
        (chipMode == ChipMode::EEPROM28C256 ? "EEPROM" : "Flash") + ")" +
        (hasFirmware()
             ? " [firmware at page " + std::to_string(static_cast<int>(bootPage)) + "]"
             : " [NO firmware signature]"));
    return true;
}

bool JukeBox::pageHasFirmware(uint8_t page) const
{
    if (page >= pageCount) return false;
    const size_t off = static_cast<size_t>(page) * kPageSize + kProgramManagerOffset;
    if (off >= rom.size()) return false;
    return rom[off] == kProgramManagerSignature;
}

bool JukeBox::hasFirmware() const
{
    for (uint8_t p = 0; p < pageCount; ++p) {
        if (pageHasFirmware(p)) return true;
    }
    return false;
}

bool JukeBox::pickDefaultBootPage()
{
    for (uint8_t p = 0; p < pageCount; ++p) {
        if (pageHasFirmware(p)) {
            bootPage = p;
            bankRegister = p;   // seat the $CA00 latch so BD00R works
            return true;
        }
    }
    bootPage = 0;
    bankRegister = 0;
    return false;
}

void JukeBox::writeBankRegister(uint8_t value)
{
    bankRegister = value;
}

uint8_t JukeBox::getCurrentPage() const
{
    const uint8_t requested = bankRegister & 0x0F;
    if (pageCount == 0) return 0;
    // Use a true modulo, not `& (pageCount - 1)`: the AND-mask is only a valid
    // wrap when pageCount is a power of two. Live paths guarantee that, but
    // deserialize() restores pageCount from the snapshot unvalidated, so a
    // non-power-of-two value (older/corrupt .snap) would mis-select a bank.
    return static_cast<uint8_t>(requested % pageCount);
}

uint8_t JukeBox::getCurrentSubPage() const
{
    return (bankRegister >> 4) & 0x01;
}

size_t JukeBox::fileOffsetForAddress(uint16_t address) const
{
    const size_t pageBase = static_cast<size_t>(getCurrentPage()) * kPageSize;
    if (jumper == Jumper::RAM16_ROM32) {
        // Full 32 kB page visible at $4000-$BFFF. Sub-page bit ignored on
        // real hardware because both halves are simultaneously exposed.
        return pageBase + static_cast<size_t>(address - kRom32Base);
    }
    // RAM32/ROM16: only 16 kB visible at $8000-$BFFF. Sub-page bit picks
    // upper or lower half of the 32 kB page.
    const size_t subBase = static_cast<size_t>(getCurrentSubPage()) * kSubPageSize;
    return pageBase + subBase + static_cast<size_t>(address - kRom16Base);
}

uint8_t JukeBox::readByte(uint16_t address) const
{
    const size_t off = fileOffsetForAddress(address);
    if (off >= rom.size()) return 0xFF;
    return rom[off];
}

void JukeBox::writeByte(uint16_t address, uint8_t value)
{
    if (chipMode == ChipMode::Flash) return;          // flash: read-only
    if (!writable) return;                            // RW jumper off
    const size_t off = fileOffsetForAddress(address);
    if (off >= rom.size()) return;

    // 28c256 byte-write cycle: ~10 ms during which the chip is internally
    // programming the storage cell. A second byte arriving in that window
    // is silently rejected on real silicon. EVERY byte write — including a
    // same-value write — starts that program cycle, so in strict mode the
    // busy check + arming must run BEFORE the value-equality short-circuit;
    // otherwise a redundant write followed by a different one within the
    // window is wrongly accepted (and the counters under-report).
    if (siliconStrictMode) {
        if (writeBusyCycles > 0) {
            ++eepromWritesDropped;
            return;
        }
        writeBusyCycles = writeCycleCpu;
        ++eepromWritesTotal;          // the program cycle ran (even if same value)
        if (rom[off] != value) {      // only touch the backing file on a real change
            rom[off] = value;
            markRomDirty();
        }
        return;
    }

    // Permissive mode: writes land instantly (legacy POM1 behaviour so the UI
    // Page-Copy / Save-ROM tools are not throttled). Skip the disk write for a
    // redundant same-value store.
    if (rom[off] == value) return;
    rom[off] = value;
    ++eepromWritesTotal;
    markRomDirty();
}

void JukeBox::advanceCycles(int cycles)
{
    if (cycles <= 0) return;
    if (writeBusyCycles > 0) {
        writeBusyCycles = std::max(0, writeBusyCycles - cycles);
    }
    if (romDirty) {
        flushDelayCycles -= cycles;
        if (flushDelayCycles <= 0) flushPendingRom();
    }
}

JukeBox::~JukeBox()
{
    flushPendingRom();
}

void JukeBox::markRomDirty()
{
    // ~1 s of emulated time after the LAST write (1 022 727 cycles/s): every
    // further byte of the same save pushes the flush back.
    romDirty = true;
    flushDelayCycles = 1'000'000;
}

bool JukeBox::flushPendingRom()
{
    if (!romDirty) return true;
    if (romPath.empty()) { romDirty = false; return true; }
    // All or nothing (AtomicFile.h). This used to truncate the user's ROM in
    // place on EVERY changed byte, with no error check: a crash or a full disk
    // mid-save left 32 kB of something else under the same name.
    std::string error;
    if (!pom1::writeFileAtomic(romPath, rom.data(), rom.size(), error)) {
        pom1::log().warn("JukeBox", error);
        flushDelayCycles = 1'000'000;   // stay dirty, retry in a second
        return false;
    }
    romDirty = false;
    return true;
}

bool JukeBox::copyPage(uint8_t fromPage, uint8_t toPage, std::string& error)
{
    if (chipMode != ChipMode::Flash) {
        error = "Page copy is a flash-mode operation (EEPROM has only one page).";
        return false;
    }
    if (pageCount <= 1) {
        error = "ROM has only one page — nothing to copy.";
        return false;
    }
    if (fromPage >= pageCount || toPage >= pageCount) {
        error = "Page index out of range.";
        return false;
    }
    if (fromPage == toPage) {
        error = "Source and destination pages are identical.";
        return false;
    }
    const size_t fromOff = static_cast<size_t>(fromPage) * kPageSize;
    const size_t toOff   = static_cast<size_t>(toPage)   * kPageSize;
    if (fromOff + kPageSize > rom.size() || toOff + kPageSize > rom.size()) {
        error = "ROM buffer too small for page copy.";
        return false;
    }
    std::memmove(rom.data() + toOff, rom.data() + fromOff, kPageSize);
    return true;
}

bool JukeBox::saveRomFile(const std::string& path, std::string& error) const
{
    const std::string& target = path.empty() ? romPath : path;
    if (target.empty()) {
        error = "No ROM file path set.";
        return false;
    }
    return pom1::writeFileAtomic(target, rom.data(), rom.size(), error);
}

void JukeBox::copySnapshot(Snapshot& out) const
{
    out.romPath         = romPath;
    out.romSize         = romSize;
    out.pageCount       = pageCount;
    out.bankRegister    = bankRegister;
    out.currentPage     = getCurrentPage();
    out.currentSubPage  = getCurrentSubPage();
    out.bootPage        = bootPage;
    out.jumper          = jumper;
    out.chipMode        = chipMode;
    out.writable        = writable;
    out.firmwarePresent = hasFirmware();
}

void JukeBox::serialize(pom1::SnapshotWriter& w) const
{
    w.writeU8 (static_cast<uint8_t>(jumper));
    w.writeU8 (static_cast<uint8_t>(chipMode));
    w.writeU8 (writable ? 1 : 0);
    w.writeU8 (bankRegister);
    w.writeU8 (pageCount);
    w.writeU8 (bootPage);
    w.writeU32(static_cast<uint32_t>(romSize));
    w.writeByteVector(rom);
    w.writeString(romPath);
}

void JukeBox::deserialize(pom1::SnapshotReader& r)
{
    flushPendingRom();   // what the guest wrote before the restore still reaches its file
    // Clamp enums restored from a (possibly corrupt) snapshot to a known-good
    // default, mirroring IECCard/Drive1541::deserialize. Jumper/ChipMode are 0..1.
    { uint8_t v = r.readU8(); jumper   = (v <= 1) ? static_cast<Jumper>(v)   : Jumper::RAM16_ROM32; }
    { uint8_t v = r.readU8(); chipMode = (v <= 1) ? static_cast<ChipMode>(v) : ChipMode::Flash; }
    writable      = r.readU8() != 0;
    bankRegister  = r.readU8();
    pageCount     = r.readU8();
    bootPage      = r.readU8();
    romSize       = static_cast<size_t>(r.readU32());
    rom           = r.readByteVector();
    // romPath read for round-trip completeness, but the actual on-disk path
    // is owned by Memory's preset / UI loader — we keep the saved value
    // visible via copySnapshot but don't reopen the file.
    romPath       = r.readString();
    romResident.store(!romPath.empty(), std::memory_order_release);
}
