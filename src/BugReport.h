// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// BugReport — Help ▸ Report a Bug: what the machine was when it happened.
// Pure: facts in, text out.
//
// The first reply to an issue is almost always a list of questions — which
// version, which machine, which cards, what was the CPU doing. This writes
// the answers before they are asked, as a Markdown block the user pastes
// under their own description.
//
// What it says is the MACHINE, never the person: no user name, no host name,
// no path. A loaded program is named by its file name only (pathless()).
// [D] POM2 Help ▸ Report a bug @ v1.3.0 (same author) — the idea; the fields
// are POM1's.

#ifndef POM1_BUG_REPORT_H
#define POM1_BUG_REPORT_H

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace pom1::bugreport {

struct Facts {
    std::string version;                 // "1.9.8"
    std::string platform;                // platformName()
    std::string renderer;                // "Metal", "OpenGL", "OpenGL ES"
    bool        devtools = true;         // built with the development environment
    std::string preset;                  // the machine's name
    std::string mode;                    // "strict" / "fantasy"
    int         ramKB = 0;
    std::vector<std::string> cards;      // plugged, by their --enable names
    bool        running = false;
    uint16_t    pc = 0;
    uint8_t     a = 0, x = 0, y = 0, sp = 0, p = 0;
    uint64_t    cycles = 0;
    int         cyclesPerFrame = 0;      // the speed setting
    int         windowW = 0, windowH = 0;
    float       uiScale = 1.0f;
    std::string program;                 // the last file loaded ("" = none); pathless() is applied
    std::string stopReason;              // why the debugger stopped it ("" = it did not)
};

/// What this binary was built for.
inline const char* platformName()
{
#if defined(__EMSCRIPTEN__)
    return "Web (WebAssembly)";
#elif defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "macOS";
#elif defined(__linux__)
    return "Linux";
#else
    return "other";
#endif
}

/// The graphics backend this binary was built with (POM1_RENDERER).
inline const char* rendererName()
{
#if defined(POM1_HAS_METAL)
    return "Metal";
#elif defined(__EMSCRIPTEN__)
    return "WebGL 2";
#else
    return "OpenGL";
#endif
}

/// A file's name without the folders it was in — under either separator.
inline std::string pathless(std::string_view path)
{
    const std::size_t slash = path.find_last_of("/\\");
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

/// The block to paste. Line ends are '\n'; nothing in it is longer than a line.
inline std::string text(const Facts& f)
{
    char line[256];
    std::string out = "### POM1 bug report\n\n";
    out += "<!-- Describe what you did, what you expected and what happened ABOVE this block. -->\n\n";
    out += "| | |\n|---|---|\n";
    const auto row = [&](const char* name, const std::string& value) {
        out += std::string("| ") + name + " | " + (value.empty() ? "-" : value) + " |\n";
    };
    row("POM1", f.version + (f.devtools ? "" : " (no DevBench)"));
    row("Platform", f.platform + (f.renderer.empty() ? "" : ", " + f.renderer));
    std::snprintf(line, sizeof line, "%d x %d, interface x%.2f", f.windowW, f.windowH, static_cast<double>(f.uiScale));
    row("Window", line);
    row("Machine", f.preset + (f.mode.empty() ? "" : " (" + f.mode + ")"));
    std::snprintf(line, sizeof line, "%d KB", f.ramKB);
    row("RAM", line);
    std::string cards;
    for (const std::string& c : f.cards) cards += (cards.empty() ? "" : ", ") + c;
    row("Cards", cards.empty() ? "none" : cards);
    row("Program", pathless(f.program));
    std::snprintf(line, sizeof line, "%s%s%s, %d cycles a frame", f.running ? "running" : "stopped",
                  f.stopReason.empty() ? "" : " - ", f.stopReason.c_str(), f.cyclesPerFrame);
    row("CPU", line);
    std::snprintf(line, sizeof line, "PC=$%04X A=$%02X X=$%02X Y=$%02X SP=$%02X P=$%02X", f.pc, f.a, f.x, f.y, f.sp, f.p);
    row("Registers", line);
    std::snprintf(line, sizeof line, "%llu", static_cast<unsigned long long>(f.cycles));
    row("Cycles", line);
    return out;
}

} // namespace pom1::bugreport

#endif // POM1_BUG_REPORT_H
