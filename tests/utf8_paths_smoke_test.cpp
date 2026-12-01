// utf8_paths_smoke -- a UTF-8 path opens, is created, listed, saved to and
// read back by POM1's own loaders, in a folder whose name no single ANSI code
// page holds (e-acute, u-umlaut, Cyrillic ZHE, two kanji). src/Utf8Path.h is
// the rule; tools/check_utf8_paths.py is the text guard; this is the proof.
//
// Where it proves something: the Windows CI job. This binary carries NO
// manifest on purpose (tests/CMakeLists.txt), so its ANSI code page is the
// runner's own -- Windows-1252 on the en-US image. ZHE and the kanji are not
// in 1252: a narrow `fs::path(std::string)`, `fopen(const char*)`,
// `std::ifstream(std::string)` or `path::string()` left on any of these code
// paths opens a `?`-mangled name or throws (MSVC), and the test fails. The
// code page is printed so a run on a UTF-8 runner, where it proves less, says
// so. On POSIX the same steps pass trivially -- which still catches a
// regression of the helpers themselves.
//
// The folder name is spelled in escapes: this source stays ASCII, so no
// compiler's source-charset guess is part of the test.

#include "D64Image.h"
#include "EmulationController.h"
#include "FileBytes.h"
#include "ResourceLocator.h"
#include "Utf8Args.h"
#include "Utf8Path.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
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

// "Jérôme ü Ж 日本" as UTF-8 bytes.
const char kFolder[] = "J\xC3\xA9r\xC3\xB4me \xC3\xBC \xD0\x96 \xE6\x97\xA5\xE6\x9C\xAC";
const char kFile[]   = "pr\xC3\xB3" "ba_\xD0\x96.bin";

std::vector<uint8_t> slurp(const std::string& path)
{
    std::vector<uint8_t> bytes;
    std::string error;
    const bool ok = pom1::readFileBounded(path, 1u << 20, "test file", bytes, error);
    if (!ok) std::fprintf(stderr, "  readFileBounded(%s): %s\n", path.c_str(), error.c_str());
    assert(ok);
    return bytes;
}

}  // namespace

int main(int argc, char** argv)
{
    pom1::Utf8Args utf8Args(argc, argv);
#ifdef _WIN32
    std::printf("utf8_paths_smoke: ANSI code page %u%s\n", ::GetACP(),
                ::GetACP() == 65001 ? " (UTF-8: this run proves less)" : "");
    std::fflush(stdout);
#endif

    std::error_code ec;
    const fs::path root = fs::temp_directory_path() /
        pom1::fsPath("pom1_utf8_" + std::to_string(static_cast<long>(POM1_GETPID())));
    const fs::path dir = root / pom1::fsPath(kFolder);
    fs::remove_all(root, ec);
    fs::create_directories(dir, ec);
    assert(!ec && fs::is_directory(dir));

    // 1. Text <-> path is lossless, and the text IS the UTF-8 we wrote.
    const std::string dirText = pom1::utf8(dir);
    assert(pom1::fsPath(dirText) == dir);
    assert(pom1::utf8(dir.filename()) == kFolder);
    assert(pom1::utf8Generic(dir).find('\\') == std::string::npos);
    const std::string binPath = pom1::utf8(dir / pom1::fsPath(kFile));

    // 2. fopenUtf8 creates it; the bounded reader -- the one entry point every
    //    parser shares -- reads it back.
    const uint8_t program[] = {0xA9, 0x41, 0x8D, 0x12, 0xD0, 0x60};
    {
        std::FILE* f = pom1::fopenUtf8(binPath, "wb");
        assert(f);
        assert(std::fwrite(program, 1, sizeof program, f) == sizeof program);
        assert(std::fclose(f) == 0);
    }
    assert(fs::file_size(pom1::fsPath(binPath)) == sizeof program);
    {
        const std::vector<uint8_t> back = slurp(binPath);
        assert(back.size() == sizeof program && back[1] == 0x41);
    }

    // 3. The directory listing hands the name back as the same UTF-8.
    {
        std::set<std::string> names;
        for (const auto& e : fs::directory_iterator(dir))
            names.insert(pom1::utf8(e.path().filename()));
        assert(names.count(kFile) == 1);
    }

    // 4. The resource locator finds it under a rooted, accented directory.
    {
        const pom1::ResourceLocator loc = pom1::ResourceLocator::rootedAt(dir);
        assert(!loc.find(kFile).empty());
    }

    // 5. The machine's own loaders and savers: memory image in, range out,
    //    snapshot out and back in.
    {
        auto emu = std::make_unique<EmulationController>(nullptr, /*initializeAudioHardware=*/false);
        std::string error;
        const bool loaded = emu->loadBinary(binPath, 0x0300, error, nullptr, /*startCpu=*/false);
        if (!loaded) std::fprintf(stderr, "  loadBinary: %s\n", error.c_str());
        assert(loaded);

        const std::string rangePath = pom1::utf8(dir / pom1::fsPath("range.bin"));
        assert(emu->saveMemoryRange(rangePath, 0x0300, 0x0305, /*binaryFormat=*/true, error));
        const std::vector<uint8_t> range = slurp(rangePath);
        assert(range.size() >= sizeof program);
        assert(std::equal(program, program + sizeof program, range.end() - sizeof program));

        const std::string snapPath = pom1::utf8(dir / pom1::fsPath("state.snap"));
        const bool saved = emu->saveSnapshot(snapPath, error);
        if (!saved) std::fprintf(stderr, "  saveSnapshot: %s\n", error.c_str());
        assert(saved);
        emu->writeMemory(0x0301, 0xEE);
        const bool restored = emu->loadSnapshot(snapPath, error);
        if (!restored) std::fprintf(stderr, "  loadSnapshot: %s\n", error.c_str());
        assert(restored);
        assert(emu->saveMemoryRange(rangePath, 0x0300, 0x0305, true, error));
        const std::vector<uint8_t> again = slurp(rangePath);
        assert(again[again.size() - sizeof program + 1] == 0x41);
    }

    // 6. A disk image: mounted from bytes under an accented name, saved (a
    //    temp file plus a rename, both on that name), mounted again from disk.
    {
        const std::string d64Path = pom1::utf8(dir / pom1::fsPath("disque.d64"));
        std::vector<uint8_t> blank(174848, 0);
        pom1::D64Image image;
        assert(image.mountBytes(blank.data(), blank.size(), d64Path));
        assert(image.format("POM1", "01"));
        assert(image.save());
        assert(fs::file_size(pom1::fsPath(d64Path)) == blank.size());
        pom1::D64Image again;
        assert(again.mount(d64Path));
    }

    // 7. A path in the environment comes back as UTF-8.
    {
#ifdef _WIN32
        _wputenv_s(L"POM1_UTF8_PROBE", dir.c_str());
#else
        setenv("POM1_UTF8_PROBE", dirText.c_str(), 1);
#endif
        assert(pom1::envUtf8("POM1_UTF8_PROBE") == dirText);
        assert(pom1::envPath("POM1_UTF8_PROBE") == dir);
        assert(pom1::envUtf8("POM1_UTF8_PROBE_UNSET").empty());
    }

    fs::remove_all(root, ec);
    std::puts("utf8_paths_smoke: OK");
    return 0;
}
