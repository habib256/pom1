// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// UiProbe — what a window SAYS about itself, for a test that drives the GUI.
//
// `--ui-event` can click, drag and type; a capture can be looked at by a
// person. Neither lets a ctest ASSERT anything: a click needs to know where
// the button is today (the layout, the font, the interface zoom move it), and
// a pass needs the window's state, not a picture of it. So a window that wants
// to be testable publishes, each frame it is drawn, a few `key=value` facts —
// where its controls are (window points, what --ui-event takes) and what it
// holds — and `--ui-event F:dump:NAME` writes them to screenshots/NAME.txt.
//
// Off unless a test asked (`--ui-script`, or a dump event): one branch a call.
// UI thread only — the registry is not locked. No ImGui here: the window
// formats its own rectangles, so this header stays includable anywhere.

#ifndef POM1_UI_PROBE_H
#define POM1_UI_PROBE_H

#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>

namespace pom1::uiprobe {

inline bool& enabled()
{
    static bool on = false;
    return on;
}
inline std::map<std::string, std::string>& values()
{
    static std::map<std::string, std::string> v;
    return v;
}

/// A key holds no '=' and no line end; a value no line end (they are replaced
/// by '_' and ' ' — a dump is one fact a line, always).
inline void set(const std::string& key, const std::string& value)
{
    if (!enabled()) return;
    std::string k = key, v = value;
    for (char& c : k) if (c == '=' || c == '\n' || c == '\r') c = '_';
    for (char& c : v) if (c == '\n' || c == '\r') c = ' ';
    values()[k] = v;
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
inline void setf(const std::string& key, const char* format, ...)
{
    if (!enabled()) return;
    char text[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    set(key, text);
}
/// Forget every fact whose key starts with `prefix` (a window that closed, a
/// popup that went away: a stale rectangle is a click in the wrong place).
inline void forget(const std::string& prefix)
{
    auto& v = values();
    for (auto it = v.lower_bound(prefix); it != v.end() && it->first.compare(0, prefix.size(), prefix) == 0;)
        it = v.erase(it);
}
/// Every fact, sorted by key, one `key=value` a line.
inline std::string text()
{
    std::string out;
    for (const auto& [key, value] : values()) out += key + "=" + value + "\n";
    return out;
}

} // namespace pom1::uiprobe

#endif // POM1_UI_PROBE_H
