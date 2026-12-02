// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// SourceMap — which source line an address came from, for the debugger's
// listing. Pure: the text of a debug file in, a table out. No file is opened
// here (the window does that) and nothing of the DevBench is used: this is
// the emulator's own reader, so a program assembled OUTSIDE POM1 can be
// debugged with its source beside the disassembly.
//
// Two formats, told apart by content (sniff()):
//
//   * a cc65 debug file — `ld65 --dbgfile prog.dbg`, from objects built -g.
//     [B] cc65 doc/debugfile.sgml and src/ld65/dbgfile.c (V2.19): one record a
//     line, `<type>\t<key>=<value>,...`. Used here: `file` (id, name), `seg`
//     (id, start), `span` (id, seg, start, size), `line` (file, line, type,
//     span = one id or several joined by '+'). A line's address is
//     seg.start + span.start of each of its spans. `type` 1 is a C source
//     line and 2 a macro expansion; absent, it is an assembly line.
//     When two lines claim an address, C wins over assembly (the assembly is
//     the compiler's own temporary file) and assembly over a macro body.
//     The source TEXT is not in the file: the window reads the sources.
//
//   * an ACME report — `acme -r prog.rep prog.a`.
//     [D] POM2 AcmeReport.h @ v1.3.0 (same author), which read ACME's writer
//     (meonwax/acme @ 99fae48b, input.c / output.c): a row is
//     printf("%6d  ", line); printf("%-4s %-19s", address, bytes); then the
//     source line as read — so the text starts 32 columns in and the report
//     CARRIES the source. An included file is announced by
//     "; ******** Source: NAME".
//     Kept simple on purpose: the address is the output buffer's, so code
//     under `!pseudopc` is listed where it is STORED, not where it runs —
//     POM2's reader follows those blocks, this one does not ([F]; settled by
//     porting its block tracking).

#ifndef POM1_SOURCE_MAP_H
#define POM1_SOURCE_MAP_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pom1::srcmap {

struct Line {
    int file = -1;     // index into Map::files
    int line = 0;      // 1-based
    int rank = 0;      // which claim won: higher is better
};

struct Map {
    std::vector<std::string> files;                 // names as the debug file wrote them
    std::vector<std::vector<std::string>> text;     // text[file][line - 1]; empty when not known
    std::unordered_map<uint16_t, Line> at;          // an instruction's first byte -> its line
    std::string error;                              // why a parse failed

    bool empty() const { return at.empty(); }
    const Line* find(uint16_t address) const
    {
        const auto it = at.find(address);
        return it == at.end() ? nullptr : &it->second;
    }
    /// The text of a line, or null when the source is not known.
    const std::string* textOf(const Line& l) const
    {
        if (l.file < 0 || static_cast<std::size_t>(l.file) >= text.size()) return nullptr;
        const std::vector<std::string>& lines = text[static_cast<std::size_t>(l.file)];
        if (l.line < 1 || static_cast<std::size_t>(l.line) > lines.size()) return nullptr;
        return &lines[static_cast<std::size_t>(l.line) - 1];
    }
    void claim(uint16_t address, int file, int line, int rank)
    {
        Line& slot = at[address];
        if (slot.file >= 0 && slot.rank >= rank) return;     // the first of the best rank keeps it
        slot = {file, line, rank};
    }
};

enum class Kind { Unknown, Cc65Dbg, AcmeReport };

namespace detail {

inline std::vector<std::string_view> lines(std::string_view text)
{
    std::vector<std::string_view> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t stop = text.find('\n', at);
        if (stop == std::string_view::npos) stop = text.size();
        std::string_view line = text.substr(at, stop - at);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        out.push_back(line);
        at = stop + 1;
    }
    return out;
}

/// `key=value,key="va,lue",...` -> the value of `key` ("" when absent).
inline std::string_view field(std::string_view record, std::string_view key)
{
    std::size_t at = 0;
    while (at < record.size()) {
        const std::size_t eq = record.find('=', at);
        if (eq == std::string_view::npos) break;
        const std::string_view name = record.substr(at, eq - at);
        std::size_t stop = eq + 1;
        bool quoted = false;
        while (stop < record.size() && (quoted || record[stop] != ',')) {
            if (record[stop] == '"') quoted = !quoted;
            ++stop;
        }
        std::string_view value = record.substr(eq + 1, stop - eq - 1);
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
        if (name == key) return value;
        at = stop + 1;
    }
    return {};
}

/// Decimal, or hex with 0x. False on anything else or past `limit`.
inline bool number(std::string_view text, long long& value, long long limit = 0x7FFFFFFF)
{
    if (text.empty()) return false;
    int base = 10;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) { base = 16; text.remove_prefix(2); }
    if (text.empty()) return false;
    value = 0;
    for (char c : text) {
        int digit = -1;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        if (digit < 0) return false;
        value = value * base + digit;
        if (value > limit) return false;
    }
    return true;
}

} // namespace detail

inline Kind sniff(std::string_view text)
{
    for (std::string_view line : detail::lines(text.substr(0, std::min<std::size_t>(text.size(), 4096)))) {
        if (line.substr(0, 8) == "version\t") return Kind::Cc65Dbg;
        if (line.find("; ******** Source: ") != std::string_view::npos) return Kind::AcmeReport;
        // "%6d  " then an address or blanks: an ACME row.
        if (line.size() >= 8 && line[6] == ' ' && line[7] == ' ' && line.find_first_not_of(' ') < 6 &&
            line.find_first_not_of(" 0123456789") >= 6)
            return Kind::AcmeReport;
    }
    return Kind::Unknown;
}

inline bool parseCc65Dbg(std::string_view text, Map& out)
{
    out = Map{};
    struct Span { long long seg = -1, start = 0; };
    std::unordered_map<long long, long long> segStart;
    std::unordered_map<long long, Span> spans;
    std::unordered_map<long long, int> fileIndex;
    struct Pending { long long file, line, type; std::string_view spans; };
    std::vector<Pending> pending;
    bool versioned = false;
    for (std::string_view row : detail::lines(text)) {
        const std::size_t tab = row.find('\t');
        if (tab == std::string_view::npos) continue;
        const std::string_view type = row.substr(0, tab), rec = row.substr(tab + 1);
        long long id = 0;
        if (type == "version") { versioned = true; continue; }
        if (type == "file") {
            if (!detail::number(detail::field(rec, "id"), id)) continue;
            fileIndex[id] = static_cast<int>(out.files.size());
            out.files.emplace_back(detail::field(rec, "name"));
        } else if (type == "seg") {
            long long start = 0;
            if (detail::number(detail::field(rec, "id"), id) && detail::number(detail::field(rec, "start"), start, 0xFFFFFF))
                segStart[id] = start;
        } else if (type == "span") {
            Span s;
            if (detail::number(detail::field(rec, "id"), id) && detail::number(detail::field(rec, "seg"), s.seg) &&
                detail::number(detail::field(rec, "start"), s.start, 0xFFFFFF))
                spans[id] = s;
        } else if (type == "line") {
            Pending p{-1, 0, 0, detail::field(rec, "span")};
            if (p.spans.empty() || !detail::number(detail::field(rec, "file"), p.file) ||
                !detail::number(detail::field(rec, "line"), p.line))
                continue;
            if (!detail::field(rec, "type").empty() && !detail::number(detail::field(rec, "type"), p.type)) continue;
            pending.push_back(p);
        }
    }
    if (!versioned) { out.error = "not a cc65 debug file (no version record)"; return false; }
    // Records come in any order: lines are resolved once every span is known.
    for (const Pending& p : pending) {
        const auto file = fileIndex.find(p.file);
        if (file == fileIndex.end() || p.line < 1) continue;
        const int rank = p.type == 1 ? 3 : p.type == 0 ? 2 : 1;
        std::string_view list = p.spans;
        while (!list.empty()) {
            const std::size_t plus = list.find('+');
            long long id = 0;
            if (detail::number(list.substr(0, plus), id)) {
                const auto span = spans.find(id);
                const auto seg = span == spans.end() ? segStart.end() : segStart.find(span->second.seg);
                if (seg != segStart.end() && seg->second + span->second.start <= 0xFFFF)
                    out.claim(static_cast<uint16_t>(seg->second + span->second.start), file->second,
                              static_cast<int>(p.line), rank);
            }
            if (plus == std::string_view::npos) break;
            list.remove_prefix(plus + 1);
        }
    }
    out.text.resize(out.files.size());
    if (out.at.empty()) { out.error = "the debug file names no source line (were the objects built with -g?)"; return false; }
    return true;
}

inline bool parseAcmeReport(std::string_view text, Map& out)
{
    out = Map{};
    constexpr std::string_view kBanner = "; ******** Source: ";
    int file = -1;
    const auto enter = [&](std::string_view name) {
        for (std::size_t i = 0; i < out.files.size(); ++i)
            if (out.files[i] == name) { file = static_cast<int>(i); return; }
        file = static_cast<int>(out.files.size());
        out.files.emplace_back(name);
        out.text.emplace_back();
    };
    for (std::string_view row : detail::lines(text)) {
        const std::size_t banner = row.find(kBanner);
        if (banner != std::string_view::npos && row.find_first_not_of(' ') == banner) {
            enter(row.substr(banner + kBanner.size()));
            continue;
        }
        // "%6d  " — the line number, right-aligned in at least six columns.
        const std::size_t digits = row.find_first_not_of(' ');
        if (digits == std::string_view::npos) continue;
        const std::size_t afterNumber = row.find_first_not_of("0123456789", digits);
        if (afterNumber == std::string_view::npos || afterNumber == digits || afterNumber < 6) continue;
        if (row.substr(afterNumber, 2) != "  ") continue;
        long long line = 0;
        if (!detail::number(row.substr(digits, afterNumber - digits), line, 9999999) || line < 1) continue;
        if (file < 0) enter("(source)");                  // a report with no banner: one unnamed file
        const std::size_t body = afterNumber + 2;         // "%-4s %-19s" then the text
        const std::string_view rest = row.substr(std::min(body, row.size()));
        const std::size_t addressEnd = rest.find(' ');
        const std::string_view address = rest.substr(0, addressEnd);
        const std::size_t textAt = std::max<std::size_t>(body + 24, body + address.size() + 20);
        std::vector<std::string>& lines = out.text[static_cast<std::size_t>(file)];
        if (lines.size() < static_cast<std::size_t>(line)) lines.resize(static_cast<std::size_t>(line));
        lines[static_cast<std::size_t>(line) - 1] = std::string(row.substr(std::min(textAt, row.size())));
        long long at = 0;
        std::string hex = "0x";
        hex += address;
        if (address.empty() || !detail::number(hex, at, 0xFFFF)) continue;   // a row that emits nothing
        out.claim(static_cast<uint16_t>(at), file, static_cast<int>(line), 2);
    }
    if (out.at.empty()) { out.error = "the report lists no assembled line"; return false; }
    return true;
}

/// Whatever `text` is: false with `error` set when it is neither format.
inline bool parse(std::string_view text, Map& out)
{
    switch (sniff(text)) {
    case Kind::Cc65Dbg:    return parseCc65Dbg(text, out);
    case Kind::AcmeReport: return parseAcmeReport(text, out);
    case Kind::Unknown:    break;
    }
    out = Map{};
    out.error = "neither a cc65 debug file (ld65 --dbgfile) nor an ACME report (acme -r)";
    return false;
}

/// The text of source `file`, split into its lines (a cc65 map carries none).
inline void setText(Map& map, int file, std::string_view contents)
{
    if (file < 0 || static_cast<std::size_t>(file) >= map.files.size()) return;
    map.text.resize(map.files.size());
    std::vector<std::string>& lines = map.text[static_cast<std::size_t>(file)];
    lines.clear();
    for (std::string_view line : detail::lines(contents)) lines.emplace_back(line);
}

/// A line as the listing shows it: TABs opened to columns of 8, cut at `width`.
inline std::string shown(std::string_view line, std::size_t width)
{
    std::string out;
    for (char c : line) {
        if (c == '\t') do out += ' '; while (out.size() % 8 != 0);
        else out += (c >= 0x20 && c < 0x7F) ? c : '?';
        if (out.size() >= width) break;
    }
    if (out.size() > width) out.resize(width);
    return out;
}

} // namespace pom1::srcmap

#endif // POM1_SOURCE_MAP_H
