// Pom1 Apple 1 Emulator
// Copyright (C) 2026 VERHILLE Arnaud
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//
// Ported from POM2 (src/Utf8Path.h), same author, same licence.

// Utf8Path — the ONE place a file name crosses between POM1 and the OS.
//
// The rule: inside POM1 a path held as text (std::string, const char*) is
// UTF-8 — on every platform, in every binary. It becomes an OS path only
// here, and an OS path becomes text only here:
//
//   std::filesystem::path p = pom1::fsPath(text);   // text -> OS
//   std::string text        = pom1::utf8(p);        // OS   -> text
//   std::FILE* f            = pom1::fopenUtf8(text, "rb");
//   std::ifstream in(pom1::fsPath(text), std::ios::binary);
//
// Why it matters only on Windows, and why a manifest is not enough there:
// a narrow `std::filesystem::path(std::string)`, `path::string()`,
// `fopen(const char*)` and `std::ifstream(std::string)` go through the
// process's ANSI code page. POM1.exe declares UTF-8 as that page in its
// manifest (packaging/windows/POM1.manifest, Windows 10 1903+), but a test
// binary carries none, an older Windows ignores it, and a libretro
// core runs in RetroArch's process with RetroArch's code page. Through the
// ANSI page `C:\Users\Jérôme\…` either opens a different name or — MSVC's
// `path::string()` on a character the page cannot hold — throws.
// `u8path` and `u8string` convert UTF-8 <-> UTF-16 explicitly, whatever the
// code page; a `std::filesystem::path` handed to a stream opens through the
// wide API. On POSIX every function here is the identity: the bytes reach the
// OS unchanged.
//
// `tools/check_utf8_paths.py` (ctest `utf8_paths_sync`) keeps new code on
// this rule, in src/ and in tests/.
//
// C++17: `u8path` / `u8string` returning std::string are what C++17 offers;
// under C++20 only fsPath / utf8 / utf8Generic change.
#ifndef POM1_UTF8_PATH_H
#define POM1_UTF8_PATH_H

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <share.h>    // _SH_DENYNO
#include <stdio.h>    // _wfsopen (MSVC and MinGW)
#endif

namespace pom1 {

/// UTF-8 text -> an OS path (UTF-16 on Windows). Identity on POSIX.
inline std::filesystem::path fsPath(std::string_view utf8)
{
    return std::filesystem::u8path(utf8.begin(), utf8.end());
}

/// An OS path -> UTF-8 text, never through the ANSI code page (and so never
/// the exception MSVC's `path::string()` throws on a character the page
/// cannot hold). Identity on POSIX.
inline std::string utf8(const std::filesystem::path& path)
{
    return path.u8string();
}

/// The same with `/` separators on every platform (`path::generic_string`).
inline std::string utf8Generic(const std::filesystem::path& path)
{
    return path.generic_u8string();
}

/// `fopen` on a UTF-8 name. `mode` is the usual ASCII mode string.
inline std::FILE* fopenUtf8(std::string_view utf8Path, const char* mode)
{
#ifdef _WIN32
    // _wfsopen + _SH_DENYNO is what fopen itself does (sharing allowed);
    // _wfopen_s would lock the file against every other open.
    std::wstring wideMode;
    for (const char* m = mode; *m; ++m) wideMode.push_back(static_cast<wchar_t>(*m));
    return ::_wfsopen(fsPath(utf8Path).c_str(), wideMode.c_str(), _SH_DENYNO);
#else
    return std::fopen(std::string(utf8Path).c_str(), mode);
#endif
}

/// An environment variable that names a path (%LOCALAPPDATA%, $HOME, …).
/// Windows: read from the WIDE environment — the narrow getenv hands back the
/// ANSI code page's spelling, `?` for a character it lacks. Empty when unset
/// or empty.
inline std::filesystem::path envPath(const char* name)
{
#ifdef _WIN32
    std::wstring wideName;
    for (const char* c = name; *c; ++c)
        wideName.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*c)));
#  ifdef _MSC_VER
#    pragma warning(push)
#    pragma warning(disable : 4996)   // _wgetenv: the value is copied at once
#  endif
    const wchar_t* value = ::_wgetenv(wideName.c_str());
#  ifdef _MSC_VER
#    pragma warning(pop)
#  endif
    return value && *value ? std::filesystem::path(value) : std::filesystem::path();
#else
    const char* value = std::getenv(name);
    return value && *value ? std::filesystem::path(value) : std::filesystem::path();
#endif
}

/// The same variable as UTF-8 text; empty when unset.
inline std::string envUtf8(const char* name)
{
    return utf8(envPath(name));
}

}  // namespace pom1

#endif  // POM1_UTF8_PATH_H
