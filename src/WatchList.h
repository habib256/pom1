// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// WatchList — the addresses the Watch window shows, and nothing else.
//
// A watch never stops the machine: it is a list of addresses whose values are
// shown at all times (stopping on an access is a watchPOINT, DebugSession.h).
// Ported from POM2's `DebuggerWatchList.h` (same author, 2026-11-27), without
// the bank qualifier: the Apple-1 has one address space.
//
// Plain data with a text form, so it persists in one settings key and is
// testable without ImGui:
//
//     0010/b,00FE/w,D012/n
//
// four hex digits, then the format: b = one byte, w = a 16-bit little-endian
// word (a zero-page pointer), n = a byte in binary. Pinned by `watch_list_smoke`.

#ifndef POM1_WATCH_LIST_H
#define POM1_WATCH_LIST_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace pom1 {

struct WatchEntry {
    enum class Format : uint8_t { Byte, Word, Binary };
    uint16_t address = 0;
    Format   format = Format::Byte;
    // What the window last saw, and for how many refreshes it has been stable —
    // the highlight of a change fades with `age`.
    uint16_t last = 0;
    int      age = 1 << 20;
    bool     seen = false;       // a first reading is not a change
    bool operator==(const WatchEntry& o) const { return address == o.address && format == o.format; }
};

class WatchList {
public:
    static constexpr std::size_t kMax = 64;
    static constexpr int kHighlightRefreshes = 45;   // ~0.75 s at 60 Hz

    const std::vector<WatchEntry>& entries() const { return entries_; }

    /// False when it is already there or the list is full.
    bool add(uint16_t address, WatchEntry::Format format)
    {
        WatchEntry e; e.address = address; e.format = format;
        if (entries_.size() >= kMax) return false;
        for (const WatchEntry& have : entries_) if (have == e) return false;
        entries_.push_back(e);
        return true;
    }
    void remove(std::size_t index)
    {
        if (index < entries_.size()) entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(index));
    }
    void setFormat(std::size_t index, WatchEntry::Format format)
    {
        if (index < entries_.size()) { entries_[index].format = format; entries_[index].seen = false; entries_[index].age = 1 << 20; }
    }
    void clear() { entries_.clear(); }

    /// The value an entry shows, read from a 64 KB image.
    static uint16_t read(const WatchEntry& e, const uint8_t* memory)
    {
        const uint8_t lo = memory[e.address];
        if (e.format != WatchEntry::Format::Word) return lo;
        return static_cast<uint16_t>(lo | (memory[static_cast<uint16_t>(e.address + 1)] << 8));
    }

    /// One refresh: note which values moved since the last one.
    void refresh(const uint8_t* memory)
    {
        for (WatchEntry& e : entries_) {
            const uint16_t now = read(e, memory);
            if (e.seen && now != e.last) e.age = 0;
            else if (e.age < kHighlightRefreshes) ++e.age;
            e.last = now;
            e.seen = true;
        }
    }
    static bool highlighted(const WatchEntry& e) { return e.age < kHighlightRefreshes; }

    /// The value as the window prints it: "$5A", "$C600", "%01011010".
    static std::string valueText(WatchEntry::Format format, uint16_t value)
    {
        char out[16];
        switch (format) {
            case WatchEntry::Format::Word:
                std::snprintf(out, sizeof out, "$%04X", static_cast<unsigned>(value));
                break;
            case WatchEntry::Format::Binary:
                out[0] = '%';
                for (int bit = 0; bit < 8; ++bit) out[1 + bit] = (value & (0x80u >> bit)) ? '1' : '0';
                out[9] = '\0';
                break;
            default:
                std::snprintf(out, sizeof out, "$%02X", static_cast<unsigned>(value & 0xFF));
        }
        return out;
    }

    std::string text() const
    {
        std::string out;
        char item[16];
        for (const WatchEntry& e : entries_) {
            std::snprintf(item, sizeof item, "%s%04X/%c", out.empty() ? "" : ",",
                          static_cast<unsigned>(e.address),
                          e.format == WatchEntry::Format::Word ? 'w'
                          : e.format == WatchEntry::Format::Binary ? 'n' : 'b');
            out += item;
        }
        return out;
    }

    /// Replace the list by what `text` spells. A malformed item is skipped: a
    /// settings file edited by hand must not cost the rest of the list.
    void parse(std::string_view text)
    {
        entries_.clear();
        while (!text.empty()) {
            const std::size_t comma = text.find(',');
            const std::string_view item = text.substr(0, comma);
            text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
            uint16_t address = 0;
            WatchEntry::Format format = WatchEntry::Format::Byte;
            if (parseItem(item, address, format)) add(address, format);
        }
    }

    /// "0300", "$0300", "300" → an address. False on anything else.
    static bool parseAddress(std::string_view hex, uint16_t& out)
    {
        if (!hex.empty() && hex[0] == '$') hex.remove_prefix(1);
        if (hex.empty() || hex.size() > 4) return false;
        unsigned value = 0;
        for (const char c : hex) {
            const int digit = c >= '0' && c <= '9' ? c - '0'
                            : c >= 'A' && c <= 'F' ? c - 'A' + 10
                            : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (digit < 0) return false;
            value = value * 16 + static_cast<unsigned>(digit);
        }
        out = static_cast<uint16_t>(value);
        return true;
    }

private:
    static bool parseItem(std::string_view item, uint16_t& address, WatchEntry::Format& format)
    {
        if (item.size() != 6 || item[4] != '/') return false;
        switch (item[5]) {
            case 'b': format = WatchEntry::Format::Byte;   break;
            case 'w': format = WatchEntry::Format::Word;   break;
            case 'n': format = WatchEntry::Format::Binary; break;
            default:  return false;
        }
        return parseAddress(item.substr(0, 4), address);
    }

    std::vector<WatchEntry> entries_;
};

} // namespace pom1

#endif // POM1_WATCH_LIST_H
