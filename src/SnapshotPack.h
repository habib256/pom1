// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// SnapshotPack — a machine snapshot, smaller. Pure: bytes in, bytes out.
//
// A POM1SNAP blob is ~115 KB, most of it the 64 KB of RAM and a 16 KB VRAM
// that a program fills with long runs and repeated tables. Two places keep
// MANY of them: a snapshot FILE the user saves (quick slots, sessions between
// two assemblies), and an input movie, which carries one for every machine
// change that is not a key or a memory edit. Packed, a movie holds several
// times more of them before it is full.
//
// The container:
//     "POM1SNPZ"   magic (never the start of a raw snapshot, which is "POM1SNAP")
//     u32          format, 1
//     u32          raw size
//     u32          FNV-1a of the raw bytes
//     stream       tokens, to the end:
//                    c < $80   a literal run: c + 1 bytes follow          (1-128)
//                    c >= $80  a match: (c & $7F) + 3 bytes, copied from
//                              `offset` bytes back; u16 offset follows    (3-130)
//                  a match may overlap what it writes (offset 1 = a run).
//
// The codec is this file's own — an LZ77 small enough to read in one sitting —
// rather than a library: the format has to be readable in ten years by
// whoever holds a movie and this header. It is not a strong compressor; on a
// machine snapshot it does what matters (runs and repeats).
//
// unpack() trusts NOTHING: a count, an offset or a size that does not fit is a
// refusal, the output never grows past the declared size, and the checksum
// must match. Rewind frames are NOT packed (they are delta-encoded already and
// restored on a 741 µs budget).

#ifndef POM1_SNAPSHOT_PACK_H
#define POM1_SNAPSHOT_PACK_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace pom1::snappack {

inline constexpr char kMagic[8] = {'P', 'O', 'M', '1', 'S', 'N', 'P', 'Z'};
inline constexpr uint32_t kFormat = 1;
inline constexpr std::size_t kHeader = 8 + 4 + 4 + 4;
/// A packed blob never declares more than this (the snapshot reader's own limit).
inline constexpr std::size_t kMaxRaw = 64u * 1024u * 1024u;

inline bool isPacked(const uint8_t* data, std::size_t size)
{
    return size >= kHeader && std::memcmp(data, kMagic, sizeof kMagic) == 0;
}
inline bool isPacked(const std::vector<uint8_t>& bytes) { return isPacked(bytes.data(), bytes.size()); }

inline uint32_t checksum(const uint8_t* data, std::size_t size)
{
    uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 16777619u;
    return h;
}

namespace detail {
inline void put32(std::vector<uint8_t>& o, uint32_t v)
{
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
inline uint32_t get32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
} // namespace detail

inline std::vector<uint8_t> pack(const uint8_t* raw, std::size_t size)
{
    std::vector<uint8_t> o(kMagic, kMagic + sizeof kMagic);
    o.reserve(kHeader + size / 4);
    detail::put32(o, kFormat);
    detail::put32(o, static_cast<uint32_t>(size));
    detail::put32(o, checksum(raw, size));

    constexpr std::size_t kMinMatch = 3, kMaxMatch = 130, kMaxOffset = 65535, kMaxLiteral = 128;
    constexpr std::size_t kHashBits = 15;
    std::vector<uint32_t> last(std::size_t{1} << kHashBits, 0xFFFFFFFFu);   // hash of 3 bytes -> where they last began
    const auto hash = [&](std::size_t at) {
        const uint32_t v = static_cast<uint32_t>(raw[at]) | (static_cast<uint32_t>(raw[at + 1]) << 8) |
                           (static_cast<uint32_t>(raw[at + 2]) << 16);
        return static_cast<std::size_t>((v * 2654435761u) >> (32 - kHashBits));
    };
    std::size_t literalFrom = 0;
    const auto flushLiterals = [&](std::size_t to) {
        while (literalFrom < to) {
            const std::size_t n = std::min(kMaxLiteral, to - literalFrom);
            o.push_back(static_cast<uint8_t>(n - 1));
            o.insert(o.end(), raw + literalFrom, raw + literalFrom + n);
            literalFrom += n;
        }
    };
    std::size_t at = 0;
    while (at + kMinMatch <= size) {
        const std::size_t h = hash(at);
        const uint32_t candidate = last[h];
        last[h] = static_cast<uint32_t>(at);
        std::size_t length = 0;
        if (candidate != 0xFFFFFFFFu && at - candidate <= kMaxOffset) {
            const std::size_t limit = std::min(kMaxMatch, size - at);
            while (length < limit && raw[candidate + length] == raw[at + length]) ++length;
        }
        if (length < kMinMatch) { ++at; continue; }
        flushLiterals(at);
        const std::size_t offset = at - candidate;
        o.push_back(static_cast<uint8_t>(0x80 | (length - kMinMatch)));
        o.push_back(static_cast<uint8_t>(offset));
        o.push_back(static_cast<uint8_t>(offset >> 8));
        // The positions a match covers are worth finding again (a table, twice).
        for (std::size_t i = 1; i < length && at + i + kMinMatch <= size; ++i) last[hash(at + i)] = static_cast<uint32_t>(at + i);
        at += length;
        literalFrom = at;
    }
    flushLiterals(size);
    return o;
}
inline std::vector<uint8_t> pack(const std::vector<uint8_t>& raw) { return pack(raw.data(), raw.size()); }

/// False, with `error` set and `raw` empty, on anything that is not a whole,
/// intact packed blob.
inline bool unpack(const uint8_t* data, std::size_t size, std::vector<uint8_t>& raw, std::string& error)
{
    raw.clear();
    const auto fail = [&](const char* why) {
        raw.clear();
        error = std::string("packed snapshot: ") + why;
        return false;
    };
    if (!isPacked(data, size)) return fail("not one");
    if (detail::get32(data + 8) != kFormat) return fail("unknown format");
    const std::size_t rawSize = detail::get32(data + 12);
    if (rawSize > kMaxRaw) return fail("declares more than a snapshot can hold");
    // The stream cannot expand by more than 130 bytes for 3: a declared size
    // past that is a lie, refused before a byte is reserved for it.
    if (rawSize > (size - kHeader) * 44 + 130) return fail("declares more than its bytes can make");
    raw.reserve(rawSize);
    std::size_t at = kHeader;
    while (at < size) {
        const uint8_t c = data[at++];
        if (c < 0x80) {
            const std::size_t n = static_cast<std::size_t>(c) + 1;
            if (n > size - at) return fail("a literal run past the end");
            if (n > rawSize - raw.size()) return fail("more bytes than declared");
            raw.insert(raw.end(), data + at, data + at + n);
            at += n;
        } else {
            const std::size_t n = static_cast<std::size_t>(c & 0x7F) + 3;
            if (size - at < 2) return fail("a match cut short");
            const std::size_t offset = static_cast<std::size_t>(data[at]) | (static_cast<std::size_t>(data[at + 1]) << 8);
            at += 2;
            if (offset == 0 || offset > raw.size()) return fail("a match from before the start");
            if (n > rawSize - raw.size()) return fail("more bytes than declared");
            for (std::size_t i = 0, from = raw.size() - offset; i < n; ++i) raw.push_back(raw[from + i]);   // may overlap
        }
    }
    if (raw.size() != rawSize) return fail("fewer bytes than declared");
    if (checksum(raw.data(), raw.size()) != detail::get32(data + 16)) return fail("checksum mismatch");
    return true;
}

/// A blob that may be packed: `bytes` becomes the raw snapshot either way.
/// False only for a packed blob that does not unpack.
inline bool unpackInPlace(std::vector<uint8_t>& bytes, std::string& error)
{
    if (!isPacked(bytes)) return true;
    std::vector<uint8_t> raw;
    if (!unpack(bytes.data(), bytes.size(), raw, error)) return false;
    bytes.swap(raw);
    return true;
}

} // namespace pom1::snappack

#endif // POM1_SNAPSHOT_PACK_H
