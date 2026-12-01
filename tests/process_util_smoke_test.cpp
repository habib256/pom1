// process_util_smoke — pins the bench toolchain-discovery helpers that make a
// bundled cc65 work next to a shipped binary:
//   * executableDir()            resolves the running exe's directory
//   * whichExe(name, extraDirs)  searches caller dirs FIRST, then $PATH
// The exe-relative + POM1_CC65_DIR probe in Pom1BenchHost::probe() is built on
// these, so a regression here is what would silently break a packaged DevBench.
#include "ProcessUtil.h"
#include "Utf8Path.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

// Platform exe suffix whichExe() appends to the bare tool name.
#ifdef _WIN32
static const char* kExeSuffix = ".exe";
#else
static const char* kExeSuffix = "";
#endif

static fs::path makeFakeTool(const fs::path& dir, const std::string& bareName)
{
    fs::create_directories(dir);
    fs::path p = dir / pom1::fsPath((bareName + kExeSuffix));
    std::ofstream(p, std::ios::binary) << "#!/bin/sh\nexit 0\n";
    return p;
}

int main()
{
    // ---- isValidUtf8(): what runCapture() uses to spot ANSI tool output ----
    assert(bench::isValidUtf8(""));
    assert(bench::isValidUtf8("plain ascii"));
    assert(bench::isValidUtf8("J\xC3\xA9r\xC3\xB4me \xD0\x96 \xE6\x97\xA5 \xF0\x9F\x98\x80"));
    assert(!bench::isValidUtf8("J\xE9r\xF4me"));            // Windows-1252 bytes
    assert(!bench::isValidUtf8("\xC3"));                     // truncated
    assert(!bench::isValidUtf8("\xC0\xAF"));                // overlong '/'
    assert(!bench::isValidUtf8("\xED\xA0\x80"));           // a UTF-16 surrogate
    assert(!bench::isValidUtf8("\xF4\x90\x80\x80"));      // past U+10FFFF

    // ---- childPathArg(): a path a narrow-main tool (cc65) can read ---------
    // ASCII is never touched. A path the system code page cannot spell comes
    // back either unchanged (no 8.3 names on this volume, or not Windows) or as
    // another spelling OF THE SAME FILE with its leaf name intact.
    assert(bench::childPathArg("C:/plain/ascii/x.asm") == "C:/plain/ascii/x.asm");
    {
        const fs::path odd = fs::temp_directory_path() /
            pom1::fsPath("pom1_child_arg_\xD0\x96\xE6\x97\xA5");
        std::error_code oddEc;
        fs::create_directories(odd, oddEc);
        const fs::path src = odd / "prog.asm";
        std::ofstream(src, std::ios::binary) << "; x\n";
        const std::string given = pom1::utf8(src);
        const std::string arg = bench::childPathArg(given);
        if (arg != given) {
            std::printf("  childPathArg: %s\n", arg.c_str());
            assert(fs::equivalent(pom1::fsPath(arg), src, oddEc));
            assert(pom1::utf8(pom1::fsPath(arg).filename()) == "prog.asm");
        }
#ifndef _WIN32
        assert(arg == given);
#endif
        fs::remove_all(odd, oddEc);
    }

    // ---- executableDir(): non-empty + a real directory ---------------------
    const std::string exeDir = bench::executableDir();
    assert(!exeDir.empty() && "executableDir() returned empty");
    assert(fs::is_directory(pom1::fsPath(exeDir)) && "executableDir() is not a directory");
    // The test binary itself must live there.
    bool sawAnExe = false;
    for (const auto& e : fs::directory_iterator(pom1::fsPath(exeDir)))
        if (e.is_regular_file()) { sawAnExe = true; break; }
    assert(sawAnExe && "executableDir() holds no files");

    // ---- whichExe(): unknown tool resolves to "" ---------------------------
    assert(bench::whichExe("pom1_no_such_tool_xyzzy").empty());

    // ---- whichExe(): extraDirs are searched and FIRST one wins -------------
    fs::path base = fs::temp_directory_path() / "pom1_procutil_smoke";
    fs::remove_all(base);
    fs::path dirA = base / "a";   // higher priority (listed first)
    fs::path dirB = base / "b";   // lower priority
    fs::path toolA = makeFakeTool(dirA, "faketool");
    fs::path toolB = makeFakeTool(dirB, "faketool");

    std::string hit = bench::whichExe("faketool", {pom1::utf8(dirA), pom1::utf8(dirB)});
    assert(!hit.empty() && "extraDirs lookup failed to find the fake tool");
    assert(fs::weakly_canonical(pom1::fsPath(hit)) == fs::weakly_canonical(toolA) &&
           "first extraDir did not win over the second");

    // Order reversed -> the other dir wins (precedence is positional).
    std::string hit2 = bench::whichExe("faketool", {pom1::utf8(dirB), pom1::utf8(dirA)});
    assert(fs::weakly_canonical(pom1::fsPath(hit2)) == fs::weakly_canonical(toolB) &&
           "extraDirs precedence is not positional");

    // An empty / missing extraDir entry is skipped, not crashing.
    std::string hit3 = bench::whichExe("faketool", {"", pom1::utf8(dirA)});
    assert(fs::weakly_canonical(pom1::fsPath(hit3)) == fs::weakly_canonical(toolA));

    // A tool only on PATH is still found with no extraDirs (POSIX: /bin/sh).
#ifndef _WIN32
    assert(!bench::whichExe("sh").empty() && "sh not found on PATH");
#endif

    fs::remove_all(base);
    std::printf("process_util_smoke: OK\n");
    return 0;
}
