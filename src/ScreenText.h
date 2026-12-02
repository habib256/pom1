// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// ScreenText — the Apple-1 screen as text someone can paste: File ▸ Copy
// screen text. Pure: the terminal's rows in, a string out.
//
// The terminal section is 40 x 24 cells and every cell holds something, so
// the raw rows (Apple1Terminal::text()) are 24 lines of exactly 40 characters,
// most of them spaces. What a person wants on the clipboard is what they READ:
// no trailing spaces, no blank lines under the last line of text. Blank lines
// ABOVE and BETWEEN are kept — they are layout — and so are leading spaces.

#ifndef POM1_SCREEN_TEXT_H
#define POM1_SCREEN_TEXT_H

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace pom1::screentext {

/// `rows`: lines separated by '\n' (a final '\n' is optional). Returns the same
/// lines without their trailing spaces and without the blank lines at the end,
/// each ended by `eol`. An all-blank screen gives an empty string. A character
/// that is not printable ASCII becomes a space (the grid holds none today; a
/// clipboard must never be handed a control code).
inline std::string tidy(std::string_view rows, std::string_view eol = "\n")
{
    std::string out;
    std::size_t kept = 0;                  // the length of `out` after the last line with text
    std::size_t at = 0;
    while (at < rows.size()) {
        const std::size_t stop = std::min(rows.find('\n', at), rows.size());
        std::string line(rows.substr(at, stop - at));
        at = stop + 1;
        for (char& c : line)
            if (c < 0x20 || c > 0x7E) c = ' ';
        const std::size_t last = line.find_last_not_of(' ');
        line.erase(last == std::string::npos ? 0 : last + 1);
        out += line;
        out += eol;
        if (!line.empty()) kept = out.size();
    }
    out.erase(kept);
    return out;
}

/// How many lines tidy() returned text for (the status line says it).
inline int lineCount(std::string_view tidied, std::string_view eol = "\n")
{
    int n = 0;
    for (std::size_t at = tidied.find(eol); at != std::string_view::npos; at = tidied.find(eol, at + eol.size())) ++n;
    return n;
}

} // namespace pom1::screentext

#endif // POM1_SCREEN_TEXT_H
