// screen_export -- the two pure seams behind File > Copy Screen Text and
// File > Save Screenshot (ScreenText.h, ScreenshotExport.h).
//
// What each section protects:
//   1. the text a person pastes is what they read: no trailing spaces, no
//      blank lines under the text, layout above and between kept;
//   2. a clipboard is never handed a control code;
//   3. a screenshot is numbered past the HIGHEST existing picture, never into
//      a hole, never over a file; other files in the folder are not ours;
//   4. every emulated dot becomes a whole square of opaque pixels.

#define POM1_SCREENSHOT_EXPORT_PURE
#include "ScreenText.h"
#include "ScreenshotExport.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace st = pom1::screentext;
namespace ss = pom1::screenshot;

int main()
{
    // ---- 1: tidy ------------------------------------------------------------------
    {
        const std::string blankRow(40, ' ');
        std::string rows;
        rows += blankRow + "\n";                                        // layout above: kept
        rows += std::string("\\") + std::string(39, ' ') + "\n";
        rows += std::string("E000R") + std::string(35, ' ') + "\n";
        rows += blankRow + "\n";                                        // between: kept
        rows += std::string("   >PRINT 1+1") + std::string(27, ' ') + "\n";   // leading spaces: kept
        for (int i = 0; i < 19; ++i) rows += blankRow + "\n";           // under the text: dropped
        const std::string text = st::tidy(rows);
        assert(text == "\n\\\nE000R\n\n   >PRINT 1+1\n");
        assert(st::lineCount(text) == 5);
        assert(st::tidy(std::string(24 * 41, ' ')).empty() && "a blank screen copies nothing");
        std::string allBlank;
        for (int i = 0; i < 24; ++i) allBlank += blankRow + "\n";
        assert(st::tidy(allBlank).empty() && st::lineCount("") == 0);
        assert(st::tidy("").empty());
        assert(st::tidy("A") == "A\n" && st::tidy("A\n") == "A\n" && "the final newline is optional");
        assert(st::tidy("A  \nB") == "A\nB\n");
        // A full row keeps its 40 characters.
        assert(st::tidy(std::string(40, 'X') + "\n") == std::string(40, 'X') + "\n");
        // Windows line ends on request.
        assert(st::tidy("A \nB\n\n", "\r\n") == "A\r\nB\r\n" && st::lineCount("A\r\nB\r\n", "\r\n") == 2);
        std::printf("[1] tidy: trailing spaces and trailing blank lines go, layout stays\n");
    }

    // ---- 2: no control code reaches the clipboard --------------------------------------
    {
        std::string dirty = "A";
        dirty += '\x07';
        dirty += "B";
        dirty += '\x7F';
        dirty += static_cast<char>(0xC1);
        dirty += "\n";
        const std::string text = st::tidy(dirty);
        assert(text == "A B\n" && "bell -> space; DEL and a high byte at the end are trailing spaces");
        for (char c : st::tidy(std::string("\x01\x02ok\x1B\n", 6)))
            assert(c == '\n' || (c >= 0x20 && c <= 0x7E));
        std::printf("[2] only printable ASCII and line ends\n");
    }

    // ---- 3: numbering -----------------------------------------------------------------
    {
        const std::string_view p = "pom1_screen_";
        assert(ss::numberOf("pom1_screen_001.png", p) == 1 && ss::numberOf("pom1_screen_042.png", p) == 42);
        assert(ss::numberOf("pom1_screen_1000.png", p) == 1000 && "past 999 the number just grows");
        assert(ss::numberOf("pom1_screen_01.png", p) == -1 && "two digits is not our format");
        assert(ss::numberOf("pom1_screen_0x1.png", p) == -1 && ss::numberOf("pom1_screen_.png", p) == -1);
        assert(ss::numberOf("pom1_screen_001.jpg", p) == -1 && ss::numberOf("heatmap_001.png", p) == -1);
        assert(ss::numberOf("pom1_screen_001.png.tmp", p) == -1 && ss::numberOf("", p) == -1);
        assert(ss::numberOf("pom1_screen_99999999999999999999.png", p) == -1 && "no overflow");

        assert(ss::nextName({}, p) == "pom1_screen_001.png");
        assert(ss::nextName({"pom1_latest.png", "heatmap_007.png", "notes.txt"}, p) == "pom1_screen_001.png");
        assert(ss::nextName({"pom1_screen_001.png", "pom1_screen_002.png"}, p) == "pom1_screen_003.png");
        // A hole (002 deleted) is NOT filled: the new picture comes after the last.
        assert(ss::nextName({"pom1_screen_001.png", "pom1_screen_003.png"}, p) == "pom1_screen_004.png");
        assert(ss::nextName({"pom1_screen_999.png"}, p) == "pom1_screen_1000.png");
        // The name it gives is one it recognises, and is never one that exists.
        std::vector<std::string> folder;
        for (int i = 0; i < 1200; ++i) {
            const std::string name = ss::nextName(folder, p);
            assert(ss::numberOf(name, p) == i + 1);
            for (const std::string& f : folder) assert(f != name);
            folder.push_back(name);
        }
        std::printf("[3] numbering: past the highest, never into a hole, never over a file\n");
    }

    // ---- 4: scaling -------------------------------------------------------------------
    {
        const uint32_t src[6] = {0x00112233u, 0x00445566u, 0x00778899u,
                                 0x00AABBCCu, 0x00DDEEFFu, 0x00010203u};    // 3 x 2, alpha 0
        const std::vector<uint32_t> out = ss::scaled(src, 3, 2, 3);
        assert(out.size() == 9u * 6u);
        for (int y = 0; y < 6; ++y)
            for (int x = 0; x < 9; ++x)
                assert(out[static_cast<std::size_t>(y * 9 + x)] == (src[(y / 3) * 3 + x / 3] | 0xFF000000u));
        assert(ss::scaled(src, 3, 2, 1) == std::vector<uint32_t>({0xFF112233u, 0xFF445566u, 0xFF778899u,
                                                                  0xFFAABBCCu, 0xFFDDEEFFu, 0xFF010203u}));
        assert(ss::scaled(src, 3, 2, 0).size() == 6 && "a factor under 1 is 1");
        assert(ss::scaled(src, 3, 2, 100).size() == 6u * 64u && "and it stops at 8");
        std::printf("[4] scaling: whole squares, opaque\n");
    }
    return 0;
}
