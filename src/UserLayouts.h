// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// UserLayouts — "Previous layout" and the personal layouts of
// Settings ▸ Layouts. No ImGui, no GLFW: names, file names, the file format,
// ordering and the files themselves.
//
// ── Why ────────────────────────────────────────────────────────────────────
// A window arrangement belonged to ONE machine preset (ini/imgui_preset_NN.ini)
// and Reset Windows Layout deleted it with nothing to bring it back. So:
//   * before a reset, or before a saved layout is applied, the arrangement on
//     screen is kept, and "Previous layout" puts it back — keeping, in turn,
//     the one it replaces, so the user flips between two arrangements;
//   * "Save current layout" names an arrangement and keeps it, whatever the
//     preset: a working layout is made once, not thirteen times.
// [D] POM2 UserLayouts.h @ v1.3.0 (same author) — the design; POM1's layout is
// one ImGui settings text (dock tree, every window's place, and the
// [POM1Windows] section that says which are open), so a snapshot is simpler.
//
// ── What a layout is ───────────────────────────────────────────────────────
// ImGui's settings text and the main window's size. NEVER a fullscreen size:
// fullscreen is a property of the session (doc/PRESETS.md), and a layout
// captured in it would shrink a windowed session to nothing or blow it up to
// a monitor it is not on — the caller passes 0 x 0 then.
//
// ── And the machines' own ──────────────────────────────────────────────────
// Each machine preset keeps an arrangement too, saved when the machine is left
// and at exit. It is a layout like any other, in the same folder and the same
// format (`_machine-NN.pom1layout`): the menu lists them, and one machine's
// arrangement can be applied on another. Versions before 1.9.9 kept it in two
// files, `ini/imgui_preset_NN.ini` and `ini/preset_NN.size`; those are read
// once, written here, and removed (fromLegacy).
//
// ── Where ──────────────────────────────────────────────────────────────────
// One file a layout, `<slug>.pom1layout`, in a directory the caller names
// (ini/layouts). A file each makes a layout something to copy to another
// machine. The kept "previous" arrangement is `_previous.pom1layout` beside
// them: a slug never starts with '_', so no name can collide with it and
// list() never shows it.

#ifndef POM1_USER_LAYOUTS_H
#define POM1_USER_LAYOUTS_H

#include "AtomicFile.h"
#include "FileBytes.h"
#include "Utf8Path.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace pom1::userlayouts {

inline constexpr std::string_view kExtension = ".pom1layout";
inline constexpr std::string_view kPrevious = "_previous";
inline constexpr std::string_view kMagic = "POM1LAYOUT 1";
inline constexpr std::size_t kMaxName = 48;
inline constexpr std::size_t kMaxBytes = 4u << 20;

struct Snapshot {
    std::string name;        // what the user called it
    int w = 0, h = 0;        // the main window, windowed; 0 x 0 = not recorded
    /// A MACHINE's layout also says where the main window was and whether it
    /// was maximized — the line WindowGeometry.h reads and writes ("W H X Y M
    /// FS"). This file carries it and does not interpret it. "" = none.
    std::string os;
    std::string ini;         // ImGui's settings text
};

/// `os` as it may be stored: one line of digits, spaces and minus signs, or "".
inline std::string cleanOs(std::string_view line)
{
    std::string out;
    for (char c : line) {
        if ((c >= '0' && c <= '9') || c == '-' || c == ' ') out += c;
        else if (c == '\n' || c == '\r' || c == '\t') out += ' ';
        else return {};                      // anything else: not that line
    }
    const std::size_t first = out.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    out = out.substr(first, out.find_last_not_of(' ') - first + 1);
    return out.size() <= 96 ? out : std::string();
}

/// The name with what a menu cannot show taken out: control characters gone,
/// spaces at both ends gone, cut at kMaxName. "" = not a name.
inline std::string cleanName(std::string_view name)
{
    std::string out;
    for (char c : name)
        if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7F) out += c;
    const std::size_t first = out.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    out = out.substr(first, out.find_last_not_of(' ') - first + 1);
    if (out.size() > kMaxName) out.resize(kMaxName);
    return out;
}

/// The file name of a layout called `name`: lower-case ASCII letters, digits
/// and '-', never empty, never starting with '_' (that is the kept one's), the
/// same on every file system. Two names that differ only by case or by
/// punctuation share a slug — and so replace each other, which is what
/// "Save as" under an existing name means.
inline std::string slug(std::string_view name)
{
    std::string out;
    for (char c : cleanName(name)) {
        if (c >= 'A' && c <= 'Z') out += static_cast<char>(c - 'A' + 'a');
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
        else if (!out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out;
}

inline std::string encode(const Snapshot& s)
{
    std::string out(kMagic);
    out += "\nname=" + cleanName(s.name) + "\n";
    if (s.w > 0 && s.h > 0) out += "size=" + std::to_string(s.w) + "," + std::to_string(s.h) + "\n";
    if (const std::string os = cleanOs(s.os); !os.empty()) out += "os=" + os + "\n";
    out += "\n";                      // a blank line: the rest is ImGui's, verbatim
    out += s.ini;
    return out;
}

inline bool decode(std::string_view text, Snapshot& out, std::string& error)
{
    out = Snapshot{};
    const auto fail = [&](const char* why) { out = Snapshot{}; error = why; return false; };
    if (text.size() > kMaxBytes) return fail("layout file too large");
    std::size_t at = 0;
    bool first = true, body = false;
    while (at < text.size() && !body) {
        std::size_t stop = text.find('\n', at);
        if (stop == std::string_view::npos) stop = text.size();
        std::string_view line = text.substr(at, stop - at);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        at = std::min(stop + 1, text.size());
        if (first) {
            if (line != kMagic) return fail("not a POM1 layout file");
            first = false;
        } else if (line.empty()) {
            body = true;
        } else if (line.substr(0, 5) == "name=") {
            out.name = cleanName(line.substr(5));
        } else if (line.substr(0, 5) == "size=") {
            int w = 0, h = 0;
            const std::string value(line.substr(5));
            // A size nobody could have had is dropped, not applied.
            if (std::sscanf(value.c_str(), "%d,%d", &w, &h) == 2 && w >= 320 && h >= 200 && w <= 16384 && h <= 16384) {
                out.w = w; out.h = h;
            }
        } else if (line.substr(0, 3) == "os=") {
            out.os = cleanOs(line.substr(3));
        }                             // an unknown header line: a later version's, skipped
    }
    if (first) return fail("not a POM1 layout file");
    if (!body) return fail("layout file cut short");
    out.ini = std::string(text.substr(at));
    if (out.ini.find('[') == std::string::npos) return fail("layout file holds no window");
    return true;
}

// ── The files ──────────────────────────────────────────────────────────────

struct Entry {
    std::string name;    // as the menu shows it
    std::string slug;    // its file, without the extension
};

inline std::string pathOf(const std::string& dir, std::string_view slugOrPrevious)
{
    return dir + "/" + std::string(slugOrPrevious) + std::string(kExtension);
}

inline bool load(const std::string& dir, std::string_view slugOrPrevious, Snapshot& out, std::string& error)
{
    std::vector<uint8_t> bytes;
    if (!pom1::readFileBounded(pathOf(dir, slugOrPrevious), kMaxBytes, "window layout", bytes, error)) return false;
    return decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), out, error);
}

/// Every personal layout of `dir`, by name (case does not order them). A file
/// that does not decode is not listed; neither is the kept previous one.
inline std::vector<Entry> list(const std::string& dir)
{
    std::vector<Entry> out;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(pom1::fsPath(dir), ec)) {
        const std::string file = pom1::utf8(entry.path().filename());
        if (file.size() <= kExtension.size() || file.compare(file.size() - kExtension.size(), kExtension.size(), kExtension) != 0)
            continue;
        const std::string stem = file.substr(0, file.size() - kExtension.size());
        if (stem.empty() || stem[0] == '_' || slug(stem) != stem) continue;      // not one of ours
        Snapshot s;
        std::string error;
        if (!load(dir, stem, s, error)) continue;
        out.push_back({s.name.empty() ? stem : s.name, stem});
    }
    const auto lower = [](std::string v) {
        for (char& c : v) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return v;
    };
    std::sort(out.begin(), out.end(), [&](const Entry& a, const Entry& b) {
        const std::string x = lower(a.name), y = lower(b.name);
        return x != y ? x < y : a.slug < b.slug;
    });
    return out;
}

/// Keep `s` under its name (replacing a layout of the same slug). `slugOut` is
/// the file it went to. False when the name makes no file name.
inline bool save(const std::string& dir, const Snapshot& s, std::string& slugOut, std::string& error)
{
    slugOut = slug(s.name);
    if (slugOut.empty()) { error = "a layout needs a name with a letter or a digit in it"; return false; }
    std::error_code ec;
    std::filesystem::create_directories(pom1::fsPath(dir), ec);
    const std::string text = encode(s);
    return pom1::writeFileAtomic(pathOf(dir, slugOut), text.data(), text.size(), error);
}

/// Keep `s` as THE previous arrangement.
inline bool keepPrevious(const std::string& dir, Snapshot s, std::string& error)
{
    s.name = "Previous layout";
    std::error_code ec;
    std::filesystem::create_directories(pom1::fsPath(dir), ec);
    const std::string text = encode(s);
    return pom1::writeFileAtomic(pathOf(dir, kPrevious), text.data(), text.size(), error);
}

inline bool hasPrevious(const std::string& dir)
{
    std::error_code ec;
    return std::filesystem::exists(pom1::fsPath(pathOf(dir, kPrevious)), ec);
}

/// Forget a personal layout. Only a slug names one: never a path, never the
/// kept previous arrangement.
inline bool remove(const std::string& dir, std::string_view layoutSlug)
{
    if (layoutSlug.empty() || slug(layoutSlug) != layoutSlug) return false;
    std::error_code ec;
    return std::filesystem::remove(pom1::fsPath(pathOf(dir, layoutSlug)), ec) && !ec;   // a pin on it dies with it (pinned())
}

// ── The machines' own ──────────────────────────────────────────────────────
//
// A machine's arrangement lives in the same folder, under a name no personal
// layout can take (it starts with '_'): `_machine-NN.pom1layout`, NN the
// preset's index — which a shipped preset keeps for ever (MachinePresets.h).
// list() does not show them; the menu lists the machines itself, by name.

inline std::string machineStem(int index)
{
    char stem[24];
    std::snprintf(stem, sizeof stem, "_machine-%02d", index < 0 ? 0 : index > 999 ? 999 : index);
    return stem;
}
inline bool loadMachine(const std::string& dir, int index, Snapshot& out, std::string& error)
{
    return load(dir, machineStem(index), out, error);
}
inline bool saveMachine(const std::string& dir, int index, const Snapshot& s, std::string& error)
{
    std::error_code ec;
    std::filesystem::create_directories(pom1::fsPath(dir), ec);
    const std::string text = encode(s);
    return pom1::writeFileAtomic(pathOf(dir, machineStem(index)), text.data(), text.size(), error);
}
inline bool removeMachine(const std::string& dir, int index)
{
    std::error_code ec;
    return std::filesystem::remove(pom1::fsPath(pathOf(dir, machineStem(index))), ec) && !ec;
}

/// A machine's arrangement as EARLIER versions kept it — two files beside the
/// layouts folder's parent, `imgui_preset_NN.ini` and `preset_NN.size` — made
/// into one Snapshot. `sizeLine` may be empty (no size file). False when the
/// ini text holds no window: there is nothing to carry over.
inline bool fromLegacy(std::string_view iniText, std::string_view sizeLine, std::string_view name, Snapshot& out)
{
    out = Snapshot{};
    if (iniText.find('[') == std::string_view::npos) return false;
    out.name = cleanName(name);
    out.ini = std::string(iniText);
    out.os = cleanOs(sizeLine);
    int w = 0, h = 0;
    if (!out.os.empty() && std::sscanf(out.os.c_str(), "%d %d", &w, &h) == 2 && w >= 320 && h >= 200 && w <= 16384 && h <= 16384) {
        out.w = w; out.h = h;
    }
    return true;
}

// ── Pinned ─────────────────────────────────────────────────────────────────
//
// Every machine keeps its own arrangement, and changing machine brings that
// machine's windows: a DevBench and a bare Apple-1 do not need the same ones.
// PINNING a personal layout overrides that — it is applied at start and at
// every machine change instead of the machine's own, which is left untouched
// while the pin holds. One small file, `_pinned`, holds the slug; a pin on a
// layout that no longer exists is no pin.

inline std::string pinnedPath(const std::string& dir) { return dir + "/_pinned"; }

/// The slug of the pinned layout, or "" (none, or its layout is gone).
inline std::string pinned(const std::string& dir)
{
    std::vector<uint8_t> bytes;
    std::string error;
    if (!pom1::readFileBounded(pinnedPath(dir), 256, "pinned layout", bytes, error)) return {};
    std::string name(bytes.begin(), bytes.end());
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r' || name.back() == ' ')) name.pop_back();
    if (name.empty() || slug(name) != name) return {};       // only a slug: never a path
    std::error_code ec;
    return std::filesystem::exists(pom1::fsPath(pathOf(dir, name)), ec) ? name : std::string();
}

/// Pin `layoutSlug`, or unpin with "". False when it names no personal layout.
inline bool setPinned(const std::string& dir, std::string_view layoutSlug, std::string& error)
{
    std::error_code ec;
    if (layoutSlug.empty()) {
        std::filesystem::remove(pom1::fsPath(pinnedPath(dir)), ec);
        return true;
    }
    if (slug(layoutSlug) != layoutSlug || !std::filesystem::exists(pom1::fsPath(pathOf(dir, layoutSlug)), ec)) {
        error = "no such layout to pin";
        return false;
    }
    const std::string text = std::string(layoutSlug) + "\n";
    return pom1::writeFileAtomic(pinnedPath(dir), text.data(), text.size(), error);
}

} // namespace pom1::userlayouts

#endif // POM1_USER_LAYOUTS_H
