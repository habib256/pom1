// snapshot_pack -- SnapshotPack.h: a machine snapshot packed and unpacked.
//
// What each section protects:
//   1. the round trip, byte for byte, on what a snapshot is made of: nothing,
//      one byte, long runs, repeated tables, noise, and each size around the
//      codec's own limits (a literal run of 128, a match of 130);
//   2. it PACKS: zeros and tables shrink by an order of magnitude, noise does
//      not grow by more than a hundredth;
//   3. a raw snapshot is never taken for a packed one, and passes through
//      unpackInPlace untouched;
//   4. unpack() trusts nothing: every truncation, every single-byte change, a
//      size that lies, an offset from before the start — refused, the output
//      left empty, and never more memory reserved than the bytes could make.

#include "SnapshotPack.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace sp = pom1::snappack;

namespace {

uint32_t rng = 0x1234ABCDu;
uint8_t noise()
{
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return static_cast<uint8_t>(rng >> 11);
}

bool roundTrips(const std::vector<uint8_t>& raw)
{
    const std::vector<uint8_t> packed = sp::pack(raw);
    std::vector<uint8_t> back;
    std::string error;
    return sp::isPacked(packed) && sp::unpack(packed.data(), packed.size(), back, error) && back == raw;
}

// What a POM1 machine holds: a header, 64 KB with a program, a stack, a text
// page and zeros, and a second block of tables.
std::vector<uint8_t> machineLike()
{
    std::vector<uint8_t> m = {'P', 'O', 'M', '1', 'S', 'N', 'A', 'P', 7, 0, 0, 0};
    m.resize(m.size() + 65536, 0);
    for (std::size_t i = 0; i < 2048; ++i) m[12 + 0x0300 + i] = noise();          // a program
    for (std::size_t i = 0; i < 960; ++i) m[12 + 0x2000 + i] = static_cast<uint8_t>(0xA0 + (i % 40 == 0));
    for (std::size_t i = 0; i < 8192; ++i) m[12 + 0xE000 + i] = static_cast<uint8_t>((i * 7) ^ (i >> 5));   // a ROM
    for (int repeat = 0; repeat < 64; ++repeat)
        for (int i = 0; i < 256; ++i) m.push_back(static_cast<uint8_t>(i));       // a table, 64 times
    return m;
}

} // namespace

int main()
{
    // ---- 1: round trips ---------------------------------------------------------------
    {
        assert(roundTrips({}));
        assert(roundTrips({0x42}));
        assert(roundTrips({1, 2}));
        assert(roundTrips({7, 7, 7}));
        for (std::size_t n : {std::size_t{3}, std::size_t{127}, std::size_t{128}, std::size_t{129}, std::size_t{130},
                              std::size_t{131}, std::size_t{132}, std::size_t{133}, std::size_t{259}, std::size_t{260},
                              std::size_t{261}, std::size_t{65535}, std::size_t{65536}, std::size_t{65537},
                              std::size_t{200000}}) {
            assert(roundTrips(std::vector<uint8_t>(n, 0x00)) && "a run of zeros");
            assert(roundTrips(std::vector<uint8_t>(n, 0xEA)) && "a run of anything");
            std::vector<uint8_t> random(n);
            for (uint8_t& b : random) b = noise();
            assert(roundTrips(random) && "noise");
            std::vector<uint8_t> period(n);
            for (std::size_t i = 0; i < n; ++i) period[i] = static_cast<uint8_t>(i % 5);
            assert(roundTrips(period) && "a short period: matches that overlap themselves");
            std::vector<uint8_t> mixed(n);
            for (std::size_t i = 0; i < n; ++i) mixed[i] = (i / 97) % 2 ? noise() : static_cast<uint8_t>(i / 97);
            assert(roundTrips(mixed) && "runs and noise in turn");
        }
        // A repeat farther back than an offset can say (65535) is still right.
        std::vector<uint8_t> far(70000);
        for (uint8_t& b : far) b = noise();
        std::vector<uint8_t> twice = far;
        twice.insert(twice.end(), far.begin(), far.end());
        assert(roundTrips(twice));
        assert(roundTrips(machineLike()));
        std::printf("[1] round trips: empty, runs, noise, periods, the codec's own limits\n");
    }

    // ---- 2: it packs ----------------------------------------------------------------
    {
        const std::vector<uint8_t> zeros(65536, 0);
        const std::size_t z = sp::pack(zeros).size();
        assert(z < 65536 / 30 && "64 KB of zeros: thirty times smaller at least");
        const std::vector<uint8_t> machine = machineLike();
        const std::size_t m = sp::pack(machine).size();
        std::vector<uint8_t> random(65536);
        for (uint8_t& b : random) b = noise();
        const std::size_t r = sp::pack(random).size();
        assert(r <= 65536 + 65536 / 100 + sp::kHeader && "noise costs a hundredth, no more");
        std::printf("[2] 64 KB of zeros -> %zu bytes; a machine of %zu -> %zu (%.1fx); noise %zu -> %zu\n", z,
                    machine.size(), m, static_cast<double>(machine.size()) / static_cast<double>(m), random.size(), r);
        assert(m * 4 < machine.size() && "a machine: four times smaller at least");
    }

    // ---- 3: raw is raw ---------------------------------------------------------------
    {
        std::vector<uint8_t> raw = machineLike();
        const std::vector<uint8_t> kept = raw;
        std::string error;
        assert(!sp::isPacked(raw) && sp::unpackInPlace(raw, error) && raw == kept && error.empty());
        std::vector<uint8_t> packed = sp::pack(kept);
        assert(sp::isPacked(packed) && sp::unpackInPlace(packed, error) && packed == kept);
        std::vector<uint8_t> tiny = {'P', 'O', 'M', '1', 'S', 'N', 'P', 'Z'};       // the magic and nothing else
        assert(!sp::isPacked(tiny) && sp::unpackInPlace(tiny, error) && "too short to be one: passed through");
        std::vector<uint8_t> out;
        assert(!sp::unpack(kept.data(), kept.size(), out, error) && out.empty() && !error.empty());
        std::printf("[3] a raw snapshot is not a packed one\n");
    }

    // ---- 4: nothing is trusted -----------------------------------------------------------
    {
        const std::vector<uint8_t> raw = machineLike();
        const std::vector<uint8_t> packed = sp::pack(raw);
        std::vector<uint8_t> out;
        std::string error;
        // Every truncation.
        for (std::size_t cut = 0; cut < packed.size(); cut += (cut < 64 ? 1 : 37)) {
            out.assign(3, 0xFF);
            assert(!sp::unpack(packed.data(), cut, out, error) && out.empty());
        }
        // Every byte of the header and a byte in forty of the stream, changed.
        int refused = 0, tried = 0;
        for (std::size_t at = 0; at < packed.size(); at += (at < 64 ? 1 : 41)) {
            std::vector<uint8_t> bad = packed;
            bad[at] ^= 0x41;
            ++tried;
            if (!sp::unpack(bad.data(), bad.size(), out, error)) { ++refused; assert(out.empty()); }
            // Accepted only when it says the SAME thing another way (a match
            // into a run of zeros copies zeros from any offset in it).
            else assert(out == raw && "a changed byte never yields a different machine");
        }
        assert(refused * 10 >= tried * 9 && "and nearly all of them are simply refused");
        // A size that lies: far more than the stream could make. Refused before
        // anything is reserved (4 GB would be an allocation, not a refusal).
        std::vector<uint8_t> liar = packed;
        liar[12] = 0xFF; liar[13] = 0xFF; liar[14] = 0xFF; liar[15] = 0xFF;
        assert(!sp::unpack(liar.data(), liar.size(), out, error) && out.capacity() < 1024 * 1024);
        liar[15] = 0x03;                                    // 67 MB: under 4 GB, over the limit
        assert(!sp::unpack(liar.data(), liar.size(), out, error) && out.capacity() < 1024 * 1024);
        // A match from before the start, by hand.
        std::vector<uint8_t> early(sp::kMagic, sp::kMagic + 8);
        for (int b : {1, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0}) early.push_back(static_cast<uint8_t>(b));
        early.push_back(0x80); early.push_back(1); early.push_back(0);              // 3 bytes from 1 back, of nothing
        assert(!sp::unpack(early.data(), early.size(), out, error) && error.find("before the start") != std::string::npos);
        early[early.size() - 2] = 0;                                              // offset 0
        assert(!sp::unpack(early.data(), early.size(), out, error));
        // An unknown format.
        std::vector<uint8_t> future = packed;
        future[8] = 2;
        assert(!sp::unpack(future.data(), future.size(), out, error) && error.find("unknown format") != std::string::npos);
        // Trailing bytes are more than declared.
        std::vector<uint8_t> longer = packed;
        longer.push_back(0); longer.push_back(0x55);
        assert(!sp::unpack(longer.data(), longer.size(), out, error));
        // Random bytes behind a valid header never crash and never succeed.
        for (int round = 0; round < 400; ++round) {
            std::vector<uint8_t> junk(sp::kMagic, sp::kMagic + 8);
            for (int b : {1, 0, 0, 0}) junk.push_back(static_cast<uint8_t>(b));
            const std::size_t claim = noise() % 2000;
            junk.push_back(static_cast<uint8_t>(claim)); junk.push_back(static_cast<uint8_t>(claim >> 8));
            junk.push_back(0); junk.push_back(0);
            for (int i = 0; i < 4; ++i) junk.push_back(noise());
            const std::size_t n = noise() % 300;
            for (std::size_t i = 0; i < n; ++i) junk.push_back(noise());
            if (sp::unpack(junk.data(), junk.size(), out, error)) assert(out.size() == claim);   // a 2^-32 accident at most
            else assert(out.empty());
        }
        std::printf("[4] truncations, changed bytes (%d of %d refused), lying sizes, bad offsets, junk\n", refused, tried);
    }
    return 0;
}
