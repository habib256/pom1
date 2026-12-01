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
// Ported from POM2 (src/Utf8Args.h), same author, same licence.

// Utf8Args — a program's command line as UTF-8, whatever the Windows code
// page. The first line of every POM1 `main`:
//
//     int main(int argc, char** argv)
//     {
//         pom1::Utf8Args utf8Args(argc, argv);
//
// On Windows a narrow `main` receives its arguments in the process's ANSI
// code page: `--load C:\Users\Jérôme\part5.bin` arrives as `J?r?me` on a
// Japanese system, and as Latin-1 bytes — not UTF-8 — on a Western one.
// POM1.exe's manifest makes that page UTF-8 on Windows 10 1903+, but the
// test binaries carry no manifest and older Windows ignore
// it. So the arguments are re-read from the WIDE command line
// (GetCommandLineW + CommandLineToArgvW, the same split the C runtime does)
// and converted to UTF-8 — the encoding every path in POM1 is held in
// (Utf8Path.h). One mechanism for every executable, manifest or not, MSVC or
// MinGW. On POSIX the arguments already are the bytes the OS gave: nothing
// changes.
#ifndef POM1_UTF8_ARGS_H
#define POM1_UTF8_ARGS_H

#include <string>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <shellapi.h>   // CommandLineToArgvW (shell32, in CMake's default Windows libraries)
#endif

namespace pom1 {

class Utf8Args {
public:
    /// Replaces `argc` / `argv` with UTF-8 copies that live as long as this
    /// object (declare it first in `main`). Leaves them alone on POSIX, or
    /// if Windows cannot split its own command line.
    Utf8Args(int& argc, char**& argv)
    {
#ifdef _WIN32
        int count = 0;
        wchar_t** wide = ::CommandLineToArgvW(::GetCommandLineW(), &count);
        if (!wide) return;
        storage_.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) storage_.push_back(toUtf8(wide[i]));
        ::LocalFree(wide);
        for (std::string& arg : storage_) pointers_.push_back(arg.data());
        pointers_.push_back(nullptr);
        argc = count;
        argv = pointers_.data();
#else
        (void)argc;
        (void)argv;
#endif
    }
    Utf8Args(const Utf8Args&) = delete;
    Utf8Args& operator=(const Utf8Args&) = delete;

private:
#ifdef _WIN32
    static std::string toUtf8(const wchar_t* wide)
    {
        const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        if (bytes <= 1) return std::string();
        std::string out(static_cast<std::size_t>(bytes), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), bytes, nullptr, nullptr);
        out.resize(static_cast<std::size_t>(bytes - 1));   // the terminator
        return out;
    }
#endif
    std::vector<std::string> storage_;
    std::vector<char*> pointers_;
};

}  // namespace pom1

#endif  // POM1_UTF8_ARGS_H
