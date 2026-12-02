// user_layouts -- UserLayouts.h: "Previous layout" and the personal layouts.
//
// What each section protects:
//   1. a name becomes a file name that is safe on every file system, never a
//      path, never the kept previous one;
//   2. the file format round-trips an ImGui settings text byte for byte, and
//      refuses what is not a layout; a size nobody could have had is dropped;
//   3. the store: saved, listed by name, replaced under the same name,
//      forgotten — and nothing else in the folder is touched or listed;
//   4. "Previous layout" flips between two arrangements and is never listed;
//   5. pinning: only a personal layout that exists, never a path, and a pin
//      on a layout that was forgotten is no pin;
//   6. a machine's own arrangement: in the same folder under a name no personal
//      layout can take, with the main window's line carried untouched; and the
//      two files earlier versions kept become one, losing nothing.

#include "UserLayouts.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace ul = pom1::userlayouts;

int main()
{
    const std::string ini =
        "[Window][Apple 1 Screen]\nPos=0,40\nSize=640,480\nDockId=0x00000002,0\n\n"
        "[Window][Memory Viewer]\nPos=700,40\nSize=560,400\n\n"
        "[POM1Windows][Open]\nMemoryViewer=1\nDebugger=0\n\n"
        "[Docking][Data]\nDockSpace ID=0x8B93E3BD Window=0xA787BDB4 Pos=0,40 Size=1280,740 Split=X\n";

    // ---- 1: names ---------------------------------------------------------------------
    {
        assert(ul::slug("My Debug Layout") == "my-debug-layout");
        assert(ul::slug("  Laptop 13\"  ") == "laptop-13");
        assert(ul::slug("A__B..C") == "a-b-c" && "runs of punctuation are one dash");
        assert(ul::slug("_previous") == "previous" && "never the kept one's name");
        assert(ul::slug("../../etc/passwd") == "etc-passwd" && "never a path");
        assert(ul::slug("C:\\Users\\x") == "c-users-x");
        assert(ul::slug("").empty() && ul::slug("   ").empty() && ul::slug("!!!").empty() && ul::slug("\x01\x02").empty());
        assert(ul::slug("été") == "t" && "non-ASCII letters are dropped, not guessed");
        assert(ul::slug(std::string(200, 'a')).size() == ul::kMaxName);
        for (const char* name : {"My Debug Layout", "x", "a-b", "9"}) assert(ul::slug(ul::slug(name)) == ul::slug(name));
        assert(ul::cleanName("  two  words \n") == "two  words" && ul::cleanName("\t").empty());
        std::printf("[1] names: a safe file name, never a path, never '_previous'\n");
    }

    // ---- 2: the format ----------------------------------------------------------------
    {
        ul::Snapshot s{"Laptop", 1382, 831, "", ini};
        const std::string text = ul::encode(s);
        assert(text.rfind("POM1LAYOUT 1\nname=Laptop\nsize=1382,831\n\n", 0) == 0);
        ul::Snapshot back;
        std::string error;
        assert(ul::decode(text, back, error) && back.name == "Laptop" && back.w == 1382 && back.h == 831);
        assert(back.ini == ini && "ImGui's text, byte for byte");
        // Captured fullscreen: no size, and none comes back.
        s.w = s.h = 0;
        assert(ul::encode(s).find("size=") == std::string::npos);
        assert(ul::decode(ul::encode(s), back, error) && back.w == 0 && back.h == 0);
        // A header line from a later version is skipped; CRLF headers read.
        assert(ul::decode("POM1LAYOUT 1\r\nname=X\r\nmonitor=2\r\nsize=800,600\r\n\r\n[Window][A]\n", back, error) &&
               back.name == "X" && back.w == 800 && back.ini == "[Window][A]\n");
        // Sizes nobody could have had.
        for (const char* size : {"size=0,0", "size=10,10", "size=99999,600", "size=800", "size=a,b", "size=-800,600"}) {
            assert(ul::decode(std::string("POM1LAYOUT 1\nname=X\n") + size + "\n\n[Window][A]\n", back, error));
            assert(back.w == 0 && back.h == 0);
        }
        // Not a layout.
        assert(!ul::decode("", back, error) && !ul::decode("[Window][A]\n", back, error) && back.ini.empty());
        assert(!ul::decode("POM1LAYOUT 2\nname=X\n\n[Window][A]\n", back, error) && "another format");
        assert(!ul::decode("POM1LAYOUT 1\nname=X\n", back, error) && error.find("cut short") != std::string::npos);
        assert(!ul::decode("POM1LAYOUT 1\nname=X\n\nhello\n", back, error) && error.find("no window") != std::string::npos);
        assert(!ul::decode(std::string("POM1LAYOUT 1\n\n[") + std::string(ul::kMaxBytes, 'x'), back, error));
        std::printf("[2] the file: round trip, a later version's header, absurd sizes, refusals\n");
    }

    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() /
        ("pom1_user_layouts_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string dir = pom1::utf8(root / "layouts");

    // ---- 3: the store -----------------------------------------------------------------
    {
        std::string slug, error;
        assert(ul::list(dir).empty() && !ul::hasPrevious(dir) && "a folder that does not exist yet");
        assert(ul::save(dir, {"zebra", 1000, 700, "", ini}, slug, error) && slug == "zebra");
        assert(ul::save(dir, {"Alpha Dev", 1200, 800, "", ini + "; a\n"}, slug, error) && slug == "alpha-dev");
        assert(ul::save(dir, {"beta", 0, 0, "", ini}, slug, error));
        assert(!ul::save(dir, {"???", 0, 0, "", ini}, slug, error) && !error.empty() && "a name with nothing in it");
        // Things that are not ours, in the same folder.
        std::ofstream(root / "layouts" / "notes.txt") << "mine";
        std::ofstream(root / "layouts" / "Broken.pom1layout") << "POM1LAYOUT 1\nname=Broken\n\n[x]\n";   // not a slug
        std::ofstream(root / "layouts" / "damaged.pom1layout") << "garbage";
        std::vector<ul::Entry> all = ul::list(dir);
        assert(all.size() == 3 && all[0].name == "Alpha Dev" && all[1].name == "beta" && all[2].name == "zebra" &&
               "by name, whatever the case");
        assert(all[0].slug == "alpha-dev");
        ul::Snapshot s;
        assert(ul::load(dir, "alpha-dev", s, error) && s.name == "Alpha Dev" && s.w == 1200 && s.ini == ini + "; a\n");
        // The same name again replaces it; so does one that differs by case only.
        assert(ul::save(dir, {"ALPHA dev", 640, 480, "", ini}, slug, error) && slug == "alpha-dev");
        all = ul::list(dir);
        assert(all.size() == 3 && all[0].name == "ALPHA dev");
        assert(ul::load(dir, "alpha-dev", s, error) && s.w == 640);
        // Forgetting: a slug only.
        assert(!ul::remove(dir, "") && !ul::remove(dir, "_previous") && !ul::remove(dir, "../layouts/beta") &&
               !ul::remove(dir, "Beta") && !ul::remove(dir, "nothing-here"));
        assert(ul::remove(dir, "beta") && ul::list(dir).size() == 2);
        assert(fs::exists(root / "layouts" / "notes.txt") && fs::exists(root / "layouts" / "damaged.pom1layout"));
        assert(!ul::load(dir, "beta", s, error) && !ul::load(dir, "damaged", s, error));
        std::printf("[3] the store: saved, listed by name, replaced, forgotten; strangers left alone\n");
    }

    // ---- 4: previous ------------------------------------------------------------------
    {
        std::string error;
        const ul::Snapshot a{"whatever", 1000, 700, "", ini + "; A\n"}, b{"", 0, 0, "", ini + "; B\n"};
        assert(ul::keepPrevious(dir, a, error) && ul::hasPrevious(dir));
        assert(ul::list(dir).size() == 2 && "the kept one is not a personal layout");
        ul::Snapshot got;
        // The flip: load the kept one, keep the one on screen in its place.
        assert(ul::load(dir, ul::kPrevious, got, error) && got.ini == a.ini && got.w == 1000 && got.name == "Previous layout");
        assert(ul::keepPrevious(dir, b, error));
        assert(ul::load(dir, ul::kPrevious, got, error) && got.ini == b.ini && got.w == 0);
        assert(ul::keepPrevious(dir, a, error) && ul::load(dir, ul::kPrevious, got, error) && got.ini == a.ini);
        std::printf("[4] previous: kept, flipped, never listed\n");
    }
    // ---- 5: pinned --------------------------------------------------------------------
    {
        std::string error, slug;
        assert(ul::pinned(dir).empty() && "nothing pinned to begin with");
        assert(!ul::setPinned(dir, "no-such-layout", error) && !error.empty() && ul::pinned(dir).empty());
        assert(!ul::setPinned(dir, "../layouts/zebra", error) && !ul::setPinned(dir, "_previous", error) &&
               !ul::setPinned(dir, "Zebra", error) && "a slug of a personal layout, nothing else");
        assert(ul::setPinned(dir, "zebra", error) && ul::pinned(dir) == "zebra");
        assert(ul::list(dir).size() == 2 && "the pin is not a layout");
        // Another one takes the pin; unpinning lets go.
        assert(ul::save(dir, {"Second", 0, 0, "", ini}, slug, error) && ul::setPinned(dir, "second", error));
        assert(ul::pinned(dir) == "second");
        assert(ul::setPinned(dir, "", error) && ul::pinned(dir).empty());
        // Forget the pinned layout: the pin dies with it.
        assert(ul::setPinned(dir, "second", error) && ul::remove(dir, "second") && ul::pinned(dir).empty());
        // A pin file someone damaged, or that names a path, pins nothing.
        for (const char* damaged : {"", "\n", "../zebra\n", "Zebra\n", "zebra/..\n", "_previous\n"}) {
            std::ofstream(root / "layouts" / "_pinned") << damaged;
            assert(ul::pinned(dir).empty());
        }
        std::ofstream(root / "layouts" / "_pinned") << "zebra\r\n";
        assert(ul::pinned(dir) == "zebra" && "a line end of either kind");
        std::printf("[5] pinned: a personal layout that exists, never a path, gone with its layout\n");
    }
    // ---- 6: the machines' own ---------------------------------------------------------
    {
        std::string error, slug;
        assert(ul::machineStem(3) == "_machine-03" && ul::machineStem(12) == "_machine-12" && ul::machineStem(-4) == "_machine-00");
        assert(ul::slug(ul::machineStem(3)) != ul::machineStem(3) && "no personal layout can be called that");
        const std::size_t personal = ul::list(dir).size();
        ul::Snapshot m{"Bare Apple-1 (July 1976)", 1215, 857, "1215 857 261 129 0 0", ini};
        assert(ul::saveMachine(dir, 3, m, error));
        assert(ul::list(dir).size() == personal && "a machine's arrangement is not listed among yours");
        ul::Snapshot got;
        assert(ul::loadMachine(dir, 3, got, error) && got.name == m.name && got.ini == ini && got.w == 1215 && got.h == 857);
        assert(got.os == "1215 857 261 129 0 0" && "the main window's line, untouched");
        assert(!ul::loadMachine(dir, 4, got, error) && "another machine has none yet");
        // A window left of the primary monitor: a negative position is a position.
        m.os = "1000 700 -1680 40 1 0";
        assert(ul::saveMachine(dir, 3, m, error) && ul::loadMachine(dir, 3, got, error) && got.os == m.os);
        // The line is digits, spaces and minus signs — or it is not that line.
        assert(ul::cleanOs("  800 600\n") == "800 600" && ul::cleanOs("800\t600") == "800 600");
        assert(ul::cleanOs("800 600; rm -rf").empty() && ul::cleanOs("").empty() && ul::cleanOs("   ").empty());
        assert(ul::cleanOs(std::string(200, '1')).empty());
        m.os = "name=evil";
        assert(ul::encode(m).find("\nos=") == std::string::npos && "a bad line is not written at all");
        // Personal layouts carry none, and say nothing of it.
        assert(ul::encode({"x", 800, 600, "", ini}).find("\nos=") == std::string::npos);
        // Forget, pin, remove: a machine's file is none of a personal layout's business.
        assert(!ul::remove(dir, ul::machineStem(3)) && !ul::setPinned(dir, ul::machineStem(3), error));
        assert(ul::removeMachine(dir, 3) && !ul::loadMachine(dir, 3, got, error) && !ul::removeMachine(dir, 3));

        // What an earlier version kept in two files.
        assert(ul::fromLegacy(ini, "1215 857 261 129 0 0\n", "Bare Apple-1 (July 1976)", got));
        assert(got.ini == ini && got.os == "1215 857 261 129 0 0" && got.w == 1215 && got.h == 857);
        assert(ul::decode(ul::encode(got), m, error) && m.ini == ini && m.os == got.os && m.w == 1215);
        assert(ul::fromLegacy(ini, "1215 857\n", "x", got) && got.os == "1215 857" && got.w == 1215 && "the two-field form");
        assert(ul::fromLegacy(ini, "", "x", got) && got.os.empty() && got.w == 0 && "no size file: the arrangement alone");
        assert(ul::fromLegacy(ini, "garbage here", "x", got) && got.os.empty() && got.ini == ini && "a damaged size file loses the size only");
        assert(!ul::fromLegacy("", "800 600", "x", got) && !ul::fromLegacy("no window here", "", "x", got));
        std::printf("[6] machines: same folder, a reserved name, the main window's line; two legacy files become one\n");
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    return 0;
}
