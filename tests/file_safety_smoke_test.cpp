// file_safety_smoke -- a file the user owns is replaced whole or not at all,
// and a write that failed is not reported as a success.
//
// Pins lot A of the POM2 comparison (december 2026):
//   1. pom1::writeFileAtomic   replaces, creates, leaves no temporary behind,
//                              and on failure leaves the ORIGINAL untouched;
//   2. D64Image::save          goes through it, and says false when it failed;
//   3. Drive1541               answers `25, WRITE ERROR` to a SAVE whose image
//                              did not reach the host disk -- it used to answer
//                              `00, OK` and lose the program at the next mount;
//   4. JukeBox                 no longer rewrites its 32 kB ROM file on every
//                              changed byte: one deferred, atomic flush;
//   5. pom1::runGuarded        an exception out of a thread body is a log line,
//                              not std::terminate.

#include "AtomicFile.h"
#include "D64Image.h"
#include "Drive1541.h"
#include "FileBytes.h"
#include "JukeBox.h"
#include "Logger.h"
#include "MemoryRangeText.h"
#include "ThreadGuard.h"
#include "Utf8Path.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#  include <process.h>
#  define POM1_GETPID _getpid
#else
#  include <unistd.h>
#  define POM1_GETPID getpid
#endif

namespace fs = std::filesystem;

namespace {

std::vector<uint8_t> slurp(const fs::path& p)
{
    std::vector<uint8_t> bytes;
    std::string error;
    const bool ok = pom1::readFileBounded(pom1::utf8(p), 1u << 20, "test file", bytes, error);
    if (!ok) std::fprintf(stderr, "  read %s: %s\n", pom1::utf8(p).c_str(), error.c_str());
    assert(ok);
    return bytes;
}

int temporariesIn(const fs::path& dir)
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(dir))
        if (pom1::utf8(e.path().filename()).find(pom1::kTempSiblingSuffix) != std::string::npos) ++n;
    return n;
}

std::string errorChannel(pom1::Drive1541& drv)
{
    drv.openChannel(15, /*isOpenCommand=*/false);
    std::string out;
    uint8_t b = 0;
    bool eoi = false;
    while (drv.talkByte(b, eoi)) out.push_back(static_cast<char>(b));
    return out;
}

// A program write as the bus sees it: OPEN with "name,P,W" on secondary 1,
// then the data on that channel, then CLOSE.
void saveProgram(pom1::Drive1541& drv, const std::string& name)
{
    drv.openChannel(1, /*isOpenCommand=*/true);
    for (std::size_t i = 0; i < name.size(); ++i)
        drv.listenByte(static_cast<uint8_t>(name[i]), i + 1 == name.size());
    drv.unlistenAfterOpen(1);
    const uint8_t data[] = {0x01, 0x08, 0xA9, 0x41, 0x60};
    drv.openChannel(1, /*isOpenCommand=*/false);
    for (std::size_t i = 0; i < sizeof data; ++i)
        drv.listenByte(data[i], i + 1 == sizeof data);
    drv.closeChannel(1);
}

struct CountingLogger : pom1::Logger {
    int errors = 0;
    std::string last;
    void log(pom1::LogLevel level, const char*, const std::string& m) override {
        if (level == pom1::LogLevel::Error) { ++errors; last = m; }
    }
};

}  // namespace

int main()
{
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() /
        pom1::fsPath("pom1_file_safety_" + std::to_string(static_cast<long>(POM1_GETPID())));
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    assert(!ec);

    // ── 1. writeFileAtomic ───────────────────────────────────────────────
    {
        const fs::path target = root / "data.bin";
        const std::string first = "first version";
        const std::string second = "second, longer version";
        assert(pom1::writeFileAtomic(target, first.data(), first.size(), ec));
        assert(slurp(target).size() == first.size());
        assert(pom1::writeFileAtomic(target, second.data(), second.size(), ec));
        const std::vector<uint8_t> back = slurp(target);
        assert(std::string(back.begin(), back.end()) == second);
        assert(temporariesIn(root) == 0);

        // Two temporaries for one target never share a name.
        assert(pom1::tempSiblingPath(target) != pom1::tempSiblingPath(target));

        // freshSiblingPath: a name POM1 picks itself never lands on a file.
        assert(pom1::freshSiblingPath(root / "take.p1m") == root / "take.p1m");
        { std::ofstream(root / "take.p1m") << "1"; }
        assert(pom1::freshSiblingPath(root / "take.p1m") == root / "take_2.p1m");
        { std::ofstream(root / "take_2.p1m") << "2"; }
        assert(pom1::freshSiblingPath(root / "take.p1m") == root / "take_3.p1m");

        // A target whose directory does not exist: false, with a message, and
        // nothing created.
        std::string error;
        const std::string nowhere = pom1::utf8(root / "missing" / "x.bin");
        assert(!pom1::writeFileAtomic(nowhere, first.data(), first.size(), error));
        assert(!error.empty());
        assert(!fs::exists(root / "missing"));

        // A failed replacement leaves the original as it was. The target is a
        // DIRECTORY here, so the rename cannot succeed on any platform.
        const fs::path blocked = root / "blocked";
        fs::create_directories(blocked / "inside");
        assert(!pom1::writeFileAtomic(blocked, first.data(), first.size(), ec));
        assert(fs::is_directory(blocked / "inside"));
        assert(temporariesIn(root) == 0);
    }

    // ── 2 + 3. D64Image::save and the 1541's answer ──────────────────────
    {
        const fs::path dir = root / "disks";
        fs::create_directories(dir);
        const std::string d64Path = pom1::utf8(dir / "work.d64");
        {
            std::vector<uint8_t> blank(174848, 0);
            pom1::D64Image fresh;
            assert(fresh.mountBytes(blank.data(), blank.size(), d64Path));
            assert(fresh.format("POM1", "01"));
            assert(fresh.save());
            assert(temporariesIn(dir) == 0);
        }

        pom1::Drive1541 drv;
        assert(drv.mount(d64Path));
        saveProgram(drv, "GOOD,P,W");
        const std::string ok = errorChannel(drv);
        if (ok.rfind("00, OK", 0) != 0) std::fprintf(stderr, "  SAVE answered '%s'\n", ok.c_str());
        assert(ok.rfind("00, OK", 0) == 0);

        // The host directory goes away under the mounted image: the next SAVE
        // lands in the in-memory image and cannot reach the disk.
        fs::remove_all(dir, ec);
        assert(!drv.image().save());
        saveProgram(drv, "LOST,P,W");
        const std::string failed = errorChannel(drv);
        if (failed.rfind("25, WRITE ERROR", 0) != 0)
            std::fprintf(stderr, "  failed SAVE answered '%s'\n", failed.c_str());
        assert(failed.rfind("25, WRITE ERROR", 0) == 0);
    }

    // ── 4. Juke-Box EEPROM: one deferred flush, not one rewrite per byte ──
    {
        const fs::path romPath = root / "eeprom.rom";
        {
            std::vector<uint8_t> blank(32768, 0xFF);
            assert(pom1::writeFileAtomic(romPath, blank.data(), blank.size(), ec));
        }
        std::string error;
        JukeBox jb;
        jb.setChipMode(JukeBox::ChipMode::EEPROM28C256);
        const bool loaded = jb.loadRomFile(pom1::utf8(romPath), error);
        if (!loaded) std::fprintf(stderr, "  loadRomFile: %s\n", error.c_str());
        assert(loaded);
        jb.setWritable(true);

        for (int i = 0; i < 64; ++i)
            jb.writeByte(static_cast<uint16_t>(0x4000 + i), static_cast<uint8_t>(i));
        assert(jb.hasPendingRomWrite());
        assert(slurp(romPath)[1] == 0xFF && "the file must not be rewritten per byte");

        jb.advanceCycles(500'000);                 // half a second: still waiting
        assert(jb.hasPendingRomWrite());
        jb.advanceCycles(600'000);                 // past the delay: flushed
        assert(!jb.hasPendingRomWrite());
        const std::vector<uint8_t> onDisk = slurp(romPath);
        assert(onDisk.size() == 32768);
        assert(temporariesIn(root) == 0);

        // A write still pending when the card goes away reaches the file too.
        {
            JukeBox scoped;
            scoped.setChipMode(JukeBox::ChipMode::EEPROM28C256);
            assert(scoped.loadRomFile(pom1::utf8(romPath), error));
            scoped.setWritable(true);
            scoped.writeByte(0x4000, 0x5A);
            assert(scoped.hasPendingRomWrite());
        }
        const std::vector<uint8_t> afterDtor = slurp(romPath);
        bool found5A = false;
        for (uint8_t b : afterDtor) if (b == 0x5A) { found5A = true; break; }
        assert(found5A && "the destructor must flush a pending EEPROM write");
    }

    // ── formatMemoryRange: File > Save Memory, pure ──────────────────────
    {
        std::vector<uint8_t> mem(65536, 0);
        for (int i = 0; i < 20; ++i) mem[0x0300 + i] = static_cast<uint8_t>(0xA0 + i);
        mem[0xFFFF] = 0x7E;
        assert(pom1::formatMemoryRange(mem.data(), 0x0300, 0x0302, true) == std::string("\xA0\xA1\xA2"));
        assert(pom1::formatMemoryRange(mem.data(), 0x0300, 0x0311, false) ==
               "0300: A0 A1 A2 A3 A4 A5 A6 A7 A8 A9 AA AB AC AD AE AF\n0310: B0 B1\n");
        // The top of the address space: terminates, and includes $FFFF.
        const std::string top = pom1::formatMemoryRange(mem.data(), 0xFFF0, 0xFFFF, false);
        assert(top.rfind("FFF0:", 0) == 0 && top.find(" 7E\n") != std::string::npos);
        assert(pom1::formatMemoryRange(mem.data(), 0xFFFF, 0xFFFF, true).size() == 1);
        assert(pom1::formatMemoryRange(mem.data(), 0x0400, 0x0300, true).empty());
    }

    // ── 5. runGuarded ────────────────────────────────────────────────────
    {
        CountingLogger counter;
        pom1::Logger* previous = &pom1::log();
        pom1::setLogger(&counter);
        pom1::runGuarded("Test", [] { throw std::runtime_error("boom"); });
        pom1::runGuarded("Test", [] { throw 42; });
        bool ran = false;
        std::thread t = pom1::guardedThread("Test", [&ran] { ran = true; throw std::bad_alloc(); });
        t.join();
        pom1::setLogger(previous);
        assert(ran);
        assert(counter.errors == 3);
        assert(!counter.last.empty());
    }

    fs::remove_all(root, ec);
    std::puts("file_safety_smoke: OK");
    return 0;
}
