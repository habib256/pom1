#!/usr/bin/env python3
"""check_utf8_paths.py -- no file name crosses to the OS outside src/Utf8Path.h.

POM1 holds every path as UTF-8 text and converts it at the OS boundary in ONE
place (src/Utf8Path.h: pom1::fsPath, pom1::utf8, pom1::utf8Generic,
pom1::fopenUtf8, pom1::envPath / envUtf8). On Windows the narrow forms below go
through the process's ANSI code page: `C:\\Users\\J\u00e9r\u00f4me\\x.bin` opens another
name, or -- MSVC's path::string() on a character the page lacks -- throws.
POM1.exe's manifest makes that page UTF-8, but a test binary carries no
manifest and a libretro core runs in RetroArch's process: the code page is not
ours to fix, the code is.

Refused in first-party sources (src/ and tests/; third_party and stb out):
  .string() / .generic_string()      a path to ANSI text  -> pom1::utf8(p)
  fopen(                             a narrow open        -> pom1::fopenUtf8
  std::filesystem::path(x) / fs::path(x) from text        -> pom1::fsPath(x)
  a stream opened on `.c_str()`      a narrow open        -> pom1::fsPath(s)
  getenv("HOME"|"USERPROFILE"|"APPDATA"|"TEMP"|"XDG_..."|"POM1_..._DIR"...)
                                     a path in ANSI       -> pom1::envUtf8
A literal argument (`fs::path("roms")`, `fs::path()`) is ASCII by construction
and passes. What a text scan cannot see -- an implicit std::string -> path
conversion (`fs::exists(str)`, `dir / name`, `std::ifstream f(str)`) -- the
sweep of 2026-12 found with a compiler pass (doc/TESTING.md), and the
`utf8_paths_smoke` test exercises on Windows.

Usage: tools/check_utf8_paths.py [--self-test] [root]
"""
import os
import re
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

# (file, regex): a line of FILE matching REGEX is accepted. Keep the reason.
ALLOW = [
    ("src/Utf8Path.h", r"."),                       # the helper itself
    ("src/Utf8Args.h", r"."),                       # the command-line helper
    ("src/CliDispatcher.cpp", r'path\("\.\."\)'),   # an ASCII literal
    ("src/Logger.cpp", r"make_unique<std::ofstream>\(p,"),   # p IS a filesystem::path
    ("src/ResourceLocator.cpp", r"fs::path\(std::wstring"),   # wide, from GetModuleFileNameW
    ("src/bench/ProcessUtil.cpp", r"path\((std::wstring|shortHead|wide)"),  # wide, from Win32
    # Linux-only tests (zenity / the XDG portal): never built for Windows, and
    # on POSIX the narrow forms are the identity.
    ("tests/native_file_dialog_smoke_test.cpp", r"."),
    ("tests/portal_file_dialog_smoke_test.cpp", r"."),
]

RULES = [
    (re.compile(r"\.(generic_)?string\(\)"), "path::string() (use pom1::utf8)"),
    (re.compile(r"(^|[^_A-Za-z0-9:])fopen\(|std::fopen\("), "fopen (use pom1::fopenUtf8)"),
    (re.compile(r"(std::filesystem::|fs::)path\s*[({]\s*[^\s)}\"]"), "path(text) (use pom1::fsPath)"),
    (re.compile(r"fstream\s*\w*\s*[({][^,(){}]*\.c_str\(\)"), "stream on .c_str() (use pom1::fsPath)"),
    # A forwarding constructor hides the narrow open inside <memory>, where the
    # compiler pass of doc/TESTING.md cannot warn: the Windows CI found the
    # snapshot writer this way. Accepted: pom1::fsPath(...) or a path variable
    # named `p` / `path`-typed by its own line (allow-listed below).
    (re.compile(r"make_(unique|shared)<std::\w*fstream>\(\s*(?!pom1::fsPath\()"),
     "make_unique<fstream>(text) (wrap the name in pom1::fsPath)"),
    (re.compile(r'getenv\("(HOME|HOMEDRIVE|HOMEPATH|USERPROFILE|APPDATA|LOCALAPPDATA|TEMP|TMP|TMPDIR|PATH|'
                r'XDG_[A-Z_]*|CC65_HOME|POM1_[A-Z0-9_]*(DIR|DUMP|PATH|FILE))"\)'),
     "getenv of a path (use pom1::envUtf8)"),
]
EXTS = (".cpp", ".h", ".hpp", ".mm")


def scan_text(text):
    """-> [(line_no, reason, line)]. `//` tails are comments, not calls."""
    out = []
    for no, line in enumerate(text.split("\n"), 1):
        code = re.sub(r"//.*$", "", line)
        for rx, why in RULES:
            if rx.search(code):
                out.append((no, why, line))
                break
    return out


def allowed(rel, line):
    return any(rel == f and re.search(rx, line) for f, rx in ALLOW)


def check(root):
    bad = []
    walks = []
    for top in ("src", "tests"):
        for base, dirs, files in os.walk(os.path.join(root, top)):
            dirs[:] = sorted(d for d in dirs if d not in ("third_party", "fixtures"))
            walks.append((base, files))
    for base, files in walks:
        for name in sorted(files):
            if not name.endswith(EXTS) or name.startswith("stb_"):
                continue
            path = os.path.join(base, name)
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            with open(path, encoding="utf-8", errors="replace") as fh:
                for no, why, line in scan_text(fh.read()):
                    if not allowed(rel, line):
                        bad.append(f"{rel}:{no}: {why}\n\t{line.strip()}")
    for b in bad:
        print(b)
    if bad:
        print(f"check_utf8_paths: FAILED -- {len(bad)} path(s) cross to the OS outside "
              "src/Utf8Path.h", file=sys.stderr)
        return 1
    print("check_utf8_paths: passed")
    return 0


def self_test():
    good = ('std::ifstream f(pom1::fsPath(name), std::ios::binary);\n'
            'auto t = pom1::utf8(p);\nauto r = fs::path("roms") / fs::path();\n'
            '// p.string() in a comment, fopen( too\nint x = 1; // fs::path(name)\n'
            'const char* e = std::getenv("POM1_FILE_DIALOG");\n'
            'auto f = std::make_unique<std::ifstream>(pom1::fsPath(name));\n')
    assert scan_text(good) == [], scan_text(good)
    for bad in ('auto s = p.string();', 'auto s = p.filename().generic_string();',
                'FILE* f = std::fopen(name.c_str(), "rb");', 'FILE* f = fopen(name, "rb");',
                'auto q = std::filesystem::path(name) / "x";', 'auto q = fs::path{name};',
                'std::ifstream in(name.c_str(), std::ios::binary);',
                'const char* h = std::getenv("USERPROFILE");',
                'const char* h = getenv("POM1_CC65_DIR");',
                'auto f = std::make_unique<std::ofstream>(name, std::ios::binary);'):
        hits = scan_text("int a;\n" + bad + "\n")
        assert len(hits) == 1 and hits[0][0] == 2, (bad, hits)
    with tempfile.TemporaryDirectory() as tmp:
        os.makedirs(os.path.join(tmp, "src", "third_party"))
        with open(os.path.join(tmp, "src", "third_party", "x.cpp"), "w") as fh:
            fh.write("auto s = p.string();\n")
        with open(os.path.join(tmp, "src", "Utf8Path.h"), "w") as fh:
            fh.write("auto s = p.string();\n")
        assert check(tmp) == 0
        with open(os.path.join(tmp, "src", "bad.cpp"), "w") as fh:
            fh.write("auto s = p.string();\n")
        assert check(tmp) == 1
    print("check_utf8_paths: self-test passed")
    return 0


if __name__ == "__main__":
    args = sys.argv[1:]
    if args and args[0] == "--self-test":
        sys.exit(self_test())
    sys.exit(check(args[0] if args else os.path.dirname(HERE)))
