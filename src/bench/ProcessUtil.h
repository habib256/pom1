// Bench portable module — OS/process helpers, no emulator or ImGui dependency.
// Shared verbatim by POM1 / POM2 / NeoST. See bench/IBenchHost.h for the seam.
#ifndef BENCH_PROCESS_UTIL_H
#define BENCH_PROCESS_UTIL_H

#include <string>
#include <vector>

namespace bench {

// Quote a path/arg for a shell (single-quote on POSIX, double on Windows).
// On Windows the argument first goes through childPathArg().
std::string shellQuote(const std::string& s);

// A path as a narrow-`main` child can read it. cc65 receives its command line
// through the SYSTEM ANSI code page, so a path that page cannot spell (a
// Cyrillic folder on a Western Windows) reaches it as `?` and nothing opens.
// Windows only, and only for such a path: the leading part, up to the deepest
// component the page cannot spell, is replaced by its 8.3 short name; the rest
// is kept, so file names in the tool's messages stay the ones the user knows.
// Returns the argument unchanged when it is ASCII, when the page can spell it,
// when the volume has no 8.3 names, or on any other platform. runCapture()
// puts the original spelling back in the captured output.
std::string childPathArg(const std::string& utf8);

// True when `s` is well-formed UTF-8 (ASCII included). runCapture() uses it to
// tell a tool that answered in the ANSI code page from one that did not.
bool isValidUtf8(const std::string& s);

// Run a command (with stdout+stderr merged) and capture its output. Returns the
// process exit code, or -1 if the pipe couldn't be opened. No-op on WASM.
// Windows: output that is not UTF-8 is decoded from the system ANSI code page
// (what a narrow tool prints a path in), so `out` is UTF-8 on every platform.
int runCapture(const std::string& cmd, std::string& out);

// Absolute directory containing the running executable (Win: GetModuleFileNameW,
// macOS: _NSGetExecutablePath, Linux: /proc/self/exe). "" if unresolvable or on
// WASM (no real exe in the browser). Used to find a bundled toolchain next to a
// shipped binary, independent of the current working directory.
std::string executableDir();

// Resolve an executable. Searches `extraDirs` first (e.g. an exe-relative
// bundled-toolchain dir), then $PATH, then a couple of common toolchain dirs.
// Returns the full path, or "" if not found.
std::string whichExe(const char* name, const std::vector<std::string>& extraDirs = {});

} // namespace bench

#endif // BENCH_PROCESS_UTIL_H
