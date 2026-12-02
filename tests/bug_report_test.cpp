// bug_report -- BugReport.h: Help > Report a Bug says what the machine was.
//
// What each section protects:
//   1. every fact a maintainer asks for first is in the block, one a row;
//   2. it names the MACHINE, never the person: a loaded program appears by
//      its file name alone, under either path separator;
//   3. an empty machine still makes a well-formed block.

#include "BugReport.h"

#include <cassert>
#include <cstdio>
#include <string>

namespace br = pom1::bugreport;

int main()
{
    br::Facts f;
    f.version = "1.9.8"; f.platform = "macOS"; f.renderer = "Metal";
    f.preset = "POM1 Apple-1 Multiplexing Fantasy (2026)"; f.mode = "fantasy"; f.ramKB = 64;
    f.cards = {"aci", "xaci", "sid", "tms9918"};
    f.running = false; f.stopReason = "BREAKPOINT at $0404";
    f.pc = 0x0404; f.a = 0x41; f.x = 5; f.y = 0xFF; f.sp = 0xFD; f.p = 0x30;
    f.cycles = 123456789012ull; f.cyclesPerFrame = 17045;
    f.windowW = 1382; f.windowH = 831; f.uiScale = 1.25f;
    f.program = "/Users/someone/Documents/secret project/demo.bin";

    // ---- 1: the facts -------------------------------------------------------------
    {
        const std::string t = br::text(f);
        for (const char* wanted : {"| POM1 | 1.9.8 |", "| Platform | macOS, Metal |", "| Window | 1382 x 831, interface x1.25 |",
                                   "| Machine | POM1 Apple-1 Multiplexing Fantasy (2026) (fantasy) |", "| RAM | 64 KB |",
                                   "| Cards | aci, xaci, sid, tms9918 |", "| Program | demo.bin |",
                                   "| CPU | stopped - BREAKPOINT at $0404, 17045 cycles a frame |",
                                   "| Registers | PC=$0404 A=$41 X=$05 Y=$FF SP=$FD P=$30 |", "| Cycles | 123456789012 |"}) {
            if (t.find(wanted) == std::string::npos) std::printf("missing: %s\n%s", wanted, t.c_str());
            assert(t.find(wanted) != std::string::npos);
        }
        assert(t.rfind("### POM1 bug report\n", 0) == 0 && t.back() == '\n');
        assert(t.find("|---|---|") != std::string::npos && "a Markdown table GitHub renders");
        for (std::size_t at = 0, next; (next = t.find('\n', at)) != std::string::npos; at = next + 1)
            assert(next - at < 200 && "no line a paste would wrap into nonsense");
        std::printf("[1] the facts, one a row\n");
    }

    // ---- 2: the machine, not the person -------------------------------------------------
    {
        const std::string t = br::text(f);
        assert(t.find("someone") == std::string::npos && t.find("/Users") == std::string::npos &&
               t.find("secret project") == std::string::npos);
        assert(br::pathless("C:\\Users\\someone\\demo.bin") == "demo.bin");
        assert(br::pathless("a/b\\c/demo.txt") == "demo.txt" && br::pathless("demo.bin") == "demo.bin");
        assert(br::pathless("").empty() && br::pathless("folder/").empty());
        f.program = "C:\\Users\\someone\\x.hex";
        assert(br::text(f).find("| Program | x.hex |") != std::string::npos);
        std::printf("[2] a program by its file name alone\n");
    }

    // ---- 3: an empty machine ----------------------------------------------------------
    {
        const std::string t = br::text(br::Facts{});
        assert(t.find("| Cards | none |") != std::string::npos && t.find("| Program | - |") != std::string::npos);
        assert(t.find("| CPU | stopped, 0 cycles a frame |") != std::string::npos);
        br::Facts bare;
        bare.version = "2.0"; bare.devtools = false; bare.running = true;
        const std::string b = br::text(bare);
        assert(b.find("| POM1 | 2.0 (no DevBench) |") != std::string::npos && b.find("| CPU | running, ") != std::string::npos);
        assert(std::string(br::platformName()).size() > 2);
        std::printf("[3] nothing plugged, nothing loaded: still a block\n");
    }
    return 0;
}
