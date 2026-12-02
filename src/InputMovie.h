#pragma once
// InputMovie.h -- an input movie: where a session started, and every key the
// machine received, dated to the emulated cycle. Pure: bytes in, a Movie out,
// and back; no Memory, no controller, no file I/O.
//
// WHY THIS EXISTS. Issue #40 asks for re-recording for longplays: play, rewind
// over a mistake, carry on, and end with a clean run that can be replayed
// (headless: `--movie-play`) and captured as video. Its foundation is a replay that lands on EXACTLY the same
// machine state, which on a 6502 means the same keys on the same cycles:
// POM1's programs poll $D011 in tight loops, so a key one cycle late is a key
// read on a different turn of the loop, and a game that seeds its randomness
// from that loop diverges from there on.
//
// A movie is therefore a snapshot (v7: it carries the DRAM-refresh phase and
// the queued keys a cycle-exact resume needs) plus (cycle, key) pairs counted
// from that snapshot, the cycle at which recording stopped, and a hash of the
// machine at that cycle. The hash is what lets a replay VERIFY itself: reaching
// the end cycle with a different state says, out loud, that something the
// movie does not carry -- a reset, a memory load, a card change, the host's
// clock read through the RTC -- happened while it was recorded.
//
// CHECKPOINTS (v2). One hash at the end says THAT a replay diverged, at the
// very end, and nothing about where. A recording now also notes the state hash
// about once per emulated second; a replay stops on those cycles and compares,
// so a divergence is reported between two checkpoints a second apart, not after
// a twenty-minute longplay.
//
// RESETS (v2). The red RESET key is input too: pressed on a cycle, it sends the
// 6502 through a vector, and nothing else changes. A recording notes it (cycle
// and vector) and a replay presses it on the same cycle, so a longplay can go
// through a reset.
//
// MACHINE CHANGES (v3). A hard reset, a program or snapshot load, a memory
// edit, a card change, a jump: none is a key, and a hard reset cannot even be
// re-done (it reseeds RAM, the GEN2 DRAM and the soft-switch latch from the
// host's random source). So the recording carries the machine AS IT CAME OUT of
// the change — a snapshot, ~115 KB, in the reset event — and the replay
// restores it on the same cycle. One ordered list for both kinds: a RESET key
// and a change on the same cycle replay in the order they happened.
//
// File layout, little-endian:
//     "POM1MOV1"            magic
//     u32 version           1 to 5 (kVersion is what is written)
//     u64 clock             v2 only: the A1-IO RTC's wall-clock reading at the
//                           start (A1IO_RTC::wallClockReading), 0 = no RTC
//     u32 n, n bytes        the start snapshot (a POM1SNAP blob)
//     u32 k, k x {u64 cycle, u8 key}   non-decreasing cycles, all <= end
//     u32 c, c x {u64 cycle, u64 hash} v2 only: increasing cycles, all <= end
//     u32 r, r x {u64 cycle, u16 vector}  v2: the RESET key
//            r x {u64 cycle, u16 vector, u32 keys, u32 p, p bytes}  v3:
//                           keys = how many of the movie's keys came before it;
//                           p = 0 the RESET key, else a machine change and
//                           the POM1SNAP blob of the machine right after it
//                           v4: or "EDIT" + n x {u16 address, u8 value} —
//                           memory edits, replayed as deposits on the bus
//                           v5: a snapshot — the start one or a machine
//                           change — may be PACKED (SnapshotPack.h, magic
//                           "POM1SNPZ"). This file does not look inside one:
//                           the replay unpacks it, and refuses a damaged one.
//     u64 end cycle
//     u64 end-state hash    stateHash() at the end cycle

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pom1::movie {

inline constexpr char kMagic[8] = {'P', 'O', 'M', '1', 'M', 'O', 'V', '1'};
inline constexpr uint32_t kVersion = 5;
/// Emulated cycles between two checkpoints: about one second. [F] A judgement:
/// a hash of the 64 KB costs ~60 us, so even a tenth of this would be free; a
/// second is simply fine enough to find a divergence and keeps the file small
/// (16 bytes per second).
inline constexpr uint64_t kCheckpointCycles = 1'000'000;
/// A snapshot is ~80 KB and a key 9 bytes: 32 MB is years of typing. Checked
/// before anything is allocated from a declared count.
inline constexpr std::size_t kMaxMovieBytes = 32u * 1024u * 1024u;
inline constexpr const char* kExtension = "p1m";

struct KeyEvent {
    uint64_t cycle = 0;   // emulated cycles since the start snapshot
    uint8_t key = 0;      // as handed to the keyboard (Memory::setKeyPressed)
    bool operator==(const KeyEvent& o) const { return cycle == o.cycle && key == o.key; }
};

struct Checkpoint {
    uint64_t cycle = 0;   // emulated cycles since the start snapshot
    uint64_t hash = 0;    // stateHash() there
    bool operator==(const Checkpoint& o) const { return cycle == o.cycle && hash == o.hash; }
};

struct ResetEvent {
    uint64_t cycle = 0;    // emulated cycles since the start snapshot
    uint16_t vector = 0;   // where a RESET key press goes from here on
    /// Empty: the RESET key. Otherwise a machine change: either the machine
    /// right after it (hard reset, load, card change, jump) — a POM1SNAP blob
    /// the replay restores — or memory edits (isEdits), a few bytes the replay
    /// deposits again. A snapshot costs ~115 KB, an edit three bytes.
    std::vector<uint8_t> machine;
    /// How many of the movie's keys the machine had received before it. A key
    /// and a change can share a cycle (nothing ran in between), and the cycle
    /// alone cannot say which came first: a key from before is in the snapshot
    /// (or was wiped by the reset), a key from after is still to be typed.
    uint32_t keysBefore = 0;
    bool operator==(const ResetEvent& o) const
    {
        return cycle == o.cycle && vector == o.vector && machine == o.machine &&
               keysBefore == o.keysBefore;
    }
};

struct Movie {
    std::vector<uint8_t> snapshot;
    std::vector<ResetEvent> resets;
    std::vector<KeyEvent> keys;
    std::vector<Checkpoint> checkpoints;
    /// What the RTC read when the movie started, or 0 when the machine has
    /// none. A replay pins the card to it: the host's clock and time zone on
    /// the day of the replay are not in the movie, and must not be read.
    uint64_t clockStart = 0;
    uint64_t endCycle = 0;
    uint64_t endHash = 0;
};

/// FNV-1a over the 64 KB address space and the 6502 registers: the state a
/// replay must reach at the end cycle. Deliberately not the whole snapshot --
/// that also holds host-side bookkeeping a faithful replay may differ in.
inline uint64_t stateHash(const uint8_t* ram64k, uint16_t pc, uint8_t a, uint8_t x,
                          uint8_t y, uint8_t sp, uint8_t p)
{
    uint64_t h = 1469598103934665603ULL;
    auto mix = [&h](uint8_t b) { h ^= b; h *= 1099511628211ULL; };
    for (std::size_t i = 0; i < 0x10000; ++i) mix(ram64k[i]);
    mix(static_cast<uint8_t>(pc)); mix(static_cast<uint8_t>(pc >> 8));
    mix(a); mix(x); mix(y); mix(sp); mix(p);
    return h;
}

namespace detail {
inline void put32(std::vector<uint8_t>& o, uint32_t v)
{
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
inline void put64(std::vector<uint8_t>& o, uint64_t v)
{
    for (int i = 0; i < 8; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
inline uint64_t get(const uint8_t* p, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
} // namespace detail

// ── Memory edits carried by a machine change (v4) ──────────────────────────
//
// Painting in an editor while recording is hundreds of edits, each separated
// from the next by CPU cycles. Carried as snapshots they filled a movie in
// ~270 strokes; carried as what they are — address, value — a stroke is a few
// bytes, and the replay deposits them on the bus exactly as the edit did.

using Edit = std::pair<uint16_t, uint8_t>;
inline constexpr char kEditTag[4] = {'E', 'D', 'I', 'T'};

inline bool isEdits(const std::vector<uint8_t>& machine)
{
    return machine.size() >= 4 && machine[0] == 'E' && machine[1] == 'D' && machine[2] == 'I' && machine[3] == 'T';
}
inline std::vector<uint8_t> packEdits(const std::vector<Edit>& edits)
{
    std::vector<uint8_t> o(kEditTag, kEditTag + 4);
    o.reserve(4 + edits.size() * 3);
    for (const Edit& e : edits) {
        o.push_back(static_cast<uint8_t>(e.first));
        o.push_back(static_cast<uint8_t>(e.first >> 8));
        o.push_back(e.second);
    }
    return o;
}
/// False when the blob is not a whole number of edits (or holds none).
inline bool unpackEdits(const std::vector<uint8_t>& machine, std::vector<Edit>& edits)
{
    edits.clear();
    if (!isEdits(machine) || machine.size() == 4 || (machine.size() - 4) % 3 != 0) return false;
    for (std::size_t at = 4; at < machine.size(); at += 3)
        edits.emplace_back(static_cast<uint16_t>(machine[at] | (machine[at + 1] << 8)), machine[at + 2]);
    return true;
}

inline std::vector<uint8_t> serialize(const Movie& m)
{
    std::vector<uint8_t> o(kMagic, kMagic + 8);
    detail::put32(o, kVersion);
    detail::put64(o, m.clockStart);
    detail::put32(o, static_cast<uint32_t>(m.snapshot.size()));
    o.insert(o.end(), m.snapshot.begin(), m.snapshot.end());
    detail::put32(o, static_cast<uint32_t>(m.keys.size()));
    for (const KeyEvent& k : m.keys) {
        detail::put64(o, k.cycle);
        o.push_back(k.key);
    }
    detail::put32(o, static_cast<uint32_t>(m.checkpoints.size()));
    for (const Checkpoint& c : m.checkpoints) {
        detail::put64(o, c.cycle);
        detail::put64(o, c.hash);
    }
    detail::put32(o, static_cast<uint32_t>(m.resets.size()));
    for (const ResetEvent& r : m.resets) {
        detail::put64(o, r.cycle);
        o.push_back(static_cast<uint8_t>(r.vector));
        o.push_back(static_cast<uint8_t>(r.vector >> 8));
        detail::put32(o, r.keysBefore);
        detail::put32(o, static_cast<uint32_t>(r.machine.size()));
        o.insert(o.end(), r.machine.begin(), r.machine.end());
    }
    detail::put64(o, m.endCycle);
    detail::put64(o, m.endHash);
    return o;
}

/// Parse a movie. Complete or rejected: on false, `out` is untouched and
/// `error` says why. The snapshot inside is NOT validated here -- restoring it
/// goes through the snapshot loader's own gate.
inline bool parse(const uint8_t* data, std::size_t size, Movie& out, std::string& error)
{
    using detail::get;
    auto fail = [&error](const std::string& why) { error = "input movie: " + why; return false; };
    if (size > kMaxMovieBytes) return fail("file too large");
    if (size < 8 + 4 + 4 + 4 + 8 + 8) return fail("file too short");
    for (int i = 0; i < 8; ++i)
        if (static_cast<char>(data[i]) != kMagic[i]) return fail("not a POM1 input movie");
    std::size_t at = 8;
    const uint32_t version = static_cast<uint32_t>(get(data + at, 4)); at += 4;
    if (version < 1 || version > kVersion) return fail("unsupported version " + std::to_string(version));
    Movie m;
    if (version >= 2) {
        if (size - at < 8) return fail("truncated before the clock");
        m.clockStart = get(data + at, 8); at += 8;
    }
    const uint64_t snapLen = get(data + at, 4); at += 4;
    if (snapLen == 0 || snapLen > size - at) return fail("snapshot length out of bounds");
    m.snapshot.assign(data + at, data + at + snapLen);
    at += static_cast<std::size_t>(snapLen);
    if (size - at < 4) return fail("truncated before the key count");
    const uint64_t count = get(data + at, 4); at += 4;
    if (count > (size - at) / 9) return fail("key count larger than the file");
    m.keys.reserve(static_cast<std::size_t>(count));
    for (uint64_t i = 0; i < count; ++i) {
        KeyEvent k;
        k.cycle = get(data + at, 8);
        k.key = data[at + 8];
        at += 9;
        if (!m.keys.empty() && k.cycle < m.keys.back().cycle)
            return fail("key cycles go backwards");
        m.keys.push_back(k);
    }
    if (version >= 2) {
        if (size - at < 4) return fail("truncated before the checkpoint count");
        const uint64_t checkpoints = get(data + at, 4); at += 4;
        if (checkpoints > (size - at) / 16) return fail("checkpoint count larger than the file");
        m.checkpoints.reserve(static_cast<std::size_t>(checkpoints));
        for (uint64_t i = 0; i < checkpoints; ++i) {
            Checkpoint c;
            c.cycle = get(data + at, 8);
            c.hash = get(data + at + 8, 8);
            at += 16;
            if (!m.checkpoints.empty() && c.cycle <= m.checkpoints.back().cycle)
                return fail("checkpoints out of order");
            m.checkpoints.push_back(c);
        }
        if (size - at < 4) return fail("truncated before the reset count");
        const uint64_t resets = get(data + at, 4); at += 4;
        const std::size_t resetBytes = version >= 3 ? 18 : 10;
        if (resets > (size - at) / resetBytes) return fail("reset count larger than the file");
        for (uint64_t i = 0; i < resets; ++i) {
            if (size - at < resetBytes) return fail("truncated inside a reset");
            ResetEvent r;
            r.cycle = get(data + at, 8);
            r.vector = static_cast<uint16_t>(get(data + at + 8, 2));
            at += 10;
            if (version >= 3) {
                r.keysBefore = static_cast<uint32_t>(get(data + at, 4)); at += 4;
                if (r.keysBefore > m.keys.size()) return fail("a reset counts keys the movie lacks");
                const uint64_t machine = get(data + at, 4); at += 4;
                if (machine > size - at) return fail("machine-change snapshot out of bounds");
                r.machine.assign(data + at, data + at + machine);
                at += static_cast<std::size_t>(machine);
                std::vector<Edit> edits;
                if (isEdits(r.machine) && (version < 4 || !unpackEdits(r.machine, edits)))
                    return fail("a machine change holds damaged memory edits");
            }
            if (!m.resets.empty() && r.cycle < m.resets.back().cycle)
                return fail("reset cycles go backwards");
            m.resets.push_back(r);
        }
    }
    if (size - at != 16) return fail("unexpected length after the keys");
    m.endCycle = get(data + at, 8);
    m.endHash = get(data + at + 8, 8);
    if (!m.resets.empty() && m.resets.back().cycle > m.endCycle)
        return fail("a reset is dated after the end");
    if (!m.checkpoints.empty() && m.checkpoints.back().cycle > m.endCycle)
        return fail("a checkpoint is dated after the end");
    if (!m.keys.empty() && m.keys.back().cycle > m.endCycle)
        return fail("a key lies past the end of the movie");
    out = std::move(m);
    return true;
}

/// A position on the emulated timeline: the cycles the CPU has run and the
/// keys the machine has been handed, both counted since power-on. The key
/// count is what makes a rewind exact: a key taken at cycle C and a state
/// captured at cycle C are ordered by it, where the cycle alone cannot say
/// which came first.
struct Clock {
    uint64_t cycles = 0;
    uint64_t keys = 0;
};

/// The movie machinery's state, driven by the controller under its state
/// lock. It only ever sees the timeline clock and keys: recording notes each
/// key the keyboard hands the machine with its cycle; playback hands them back
/// when their cycle comes and says how far the CPU may run before the next one,
/// so the controller stops EXACTLY there. The two agree because a key is always
/// taken between instructions, and a replay of the same state runs through the
/// same instruction boundaries.
///
/// RE-RECORDING. When the machine is sent back in time (a rewind seek), the
/// session follows it with rewindTo(): a recording keeps the keys typed before
/// that point and carries on from there, a replay resumes from there. A
/// recording keeps the keys it rewound past until a new key is typed, so a
/// seek back and then forward again (preview, then "resume live") loses
/// nothing. A replay can be taken over at any point (takeOver()): the keys
/// already played become the start of a new recording, which is how a run is
/// branched off an existing movie.
class Session {
public:
    enum class State { Idle, Recording, Playing };
    enum class Verdict { None, Verified, Diverged };
    /// What rewindTo() did.
    enum class Rewind { Unaffected, Followed, Restarted, Stopped };

    State state() const { return state_; }
    Verdict verdict() const { return verdict_; }
    uint64_t elapsed(Clock now) const
    {
        return state_ == State::Idle || now.cycles < base_.cycles ? 0 : now.cycles - base_.cycles;
    }
    std::size_t keys() const { return state_ == State::Recording ? live_ : movie_.keys.size(); }
    std::size_t keysPlayed() const { return next_; }
    /// After a Diverged verdict: the replay still matched at `first` and no
    /// longer at `second` (cycles since the movie's start; first == 0 when it
    /// never matched a checkpoint).
    std::pair<uint64_t, uint64_t> divergedBetween() const { return {lastGood_, divergedAt_}; }
    uint64_t length() const { return movie_.endCycle; }
    /// The RTC's wall-clock reading at the movie's start (0 = none).
    uint64_t clockStart() const { return movie_.clockStart; }
    void setClockStart(uint64_t reading) { movie_.clockStart = reading; }

    void startRecording(std::vector<uint8_t> snapshot, Clock now)
    {
        movie_ = Movie{};
        movie_.snapshot = std::move(snapshot);
        base_ = now;
        next_ = 0;
        live_ = 0;
        nextCheckpointAt_ = kCheckpointCycles;
        verdict_ = Verdict::None;
        state_ = State::Recording;
    }

    /// Recording: has a checkpoint come due? The controller then hashes the
    /// machine and calls recordCheckpoint() — at an instruction boundary, which
    /// is where a replay will stop to compare.
    bool checkpointDue(Clock now) const
    {
        return state_ == State::Recording && now.cycles - base_.cycles >= nextCheckpointAt_;
    }
    void recordCheckpoint(Clock now, uint64_t hash)
    {
        const uint64_t at = now.cycles - base_.cycles;
        dropCheckpointsFrom(at);
        movie_.checkpoints.push_back({at, hash});
        nextCheckpointAt_ = at + kCheckpointCycles;
    }

    /// Playing: the machine is at `now` with state hash `hashNow()`. Compares
    /// every checkpoint whose cycle has come; false = diverged (the replay is
    /// then closed with that verdict).
    template <typename HashNow>
    bool checkpointsHold(Clock now, HashNow&& hashNow)
    {
        if (state_ != State::Playing) return true;
        const uint64_t at = now.cycles - base_.cycles;
        while (nextCheckpoint_ < movie_.checkpoints.size() &&
               movie_.checkpoints[nextCheckpoint_].cycle <= at) {
            const Checkpoint& c = movie_.checkpoints[nextCheckpoint_];
            // Reached later than its cycle: the instruction boundaries already
            // differ from the recording's, which is a divergence in itself.
            if (c.cycle != at || c.hash != hashNow()) {
                divergedAt_ = c.cycle;
                verdict_ = Verdict::Diverged;
                state_ = State::Idle;
                return false;
            }
            lastGood_ = c.cycle;
            ++nextCheckpoint_;
        }
        return true;
    }

    /// The RESET key pressed at `now`, sending the CPU through `vector` — or,
    /// with `machine`, a change that left the machine in that snapshot.
    void recordReset(Clock now, uint16_t vector, std::vector<uint8_t> machine = {})
    {
        if (state_ != State::Recording) return;
        const uint64_t at = now.cycles - base_.cycles;
        dropResetsFrom(at + 1);                     // a new press ends a rewound-past future
        movie_.resets.push_back({at, vector, std::move(machine), static_cast<uint32_t>(live_)});
    }

    /// Recording: can the movie take `more` bytes and still be a file parse()
    /// accepts? A machine change costs a snapshot; a movie past kMaxMovieBytes
    /// would be written and then refused.
    bool roomFor(std::size_t more) const
    {
        std::size_t used = 64 + movie_.snapshot.size() + movie_.keys.size() * 9 +
                           movie_.checkpoints.size() * 16;
        for (const ResetEvent& r : movie_.resets) used += 18 + r.machine.size();
        // Headroom for what is still to come: an hour of checkpoints and typing.
        const std::size_t reserve = 1u * 1024u * 1024u;
        return used + more + reserve <= kMaxMovieBytes;
    }

    /// Playing, about to replay machine change `r`: hand over the keys that
    /// came before it and are still due (same cycle, typed first).
    template <typename Deliver>
    void deliverBefore(const ResetEvent& r, Deliver&& deliver)
    {
        while (next_ < movie_.keys.size() && next_ < r.keysBefore) deliver(movie_.keys[next_++].key);
    }

    /// Playing: replay every reset whose cycle has come, in order. `press`
    /// returns false when it could not (the replay is then the caller's to
    /// close); nothing further is replayed.
    template <typename Press>
    bool resetsDue(Clock now, Press&& press)
    {
        if (state_ != State::Playing) return true;
        const uint64_t at = now.cycles - base_.cycles;
        while (nextReset_ < movie_.resets.size() && movie_.resets[nextReset_].cycle <= at)
            if (!press(movie_.resets[nextReset_++])) return false;
        return true;
    }

    /// A key handed to the machine at `now` (the clock BEFORE counting it).
    void recordKey(Clock now, uint8_t key)
    {
        if (state_ != State::Recording) return;
        movie_.keys.resize(live_);              // a new key ends the rewound-past future
        movie_.keys.push_back({now.cycles - base_.cycles, key});
        ++live_;
    }

    Movie finishRecording(Clock now, uint64_t endHash)
    {
        movie_.keys.resize(live_);
        movie_.endCycle = now.cycles - base_.cycles;
        dropCheckpointsFrom(movie_.endCycle + 1);
        dropResetsFrom(movie_.endCycle + 1);
        movie_.endHash = endHash;
        state_ = State::Idle;
        return std::move(movie_);
    }

    void startPlaying(Movie m, Clock now)
    {
        movie_ = std::move(m);
        base_ = now;
        next_ = 0;
        live_ = 0;
        nextCheckpoint_ = 0;
        nextReset_ = 0;
        lastGood_ = divergedAt_ = 0;
        verdict_ = Verdict::None;
        state_ = State::Playing;
    }

    /// Turn a replay into a recording at `now`: the keys played so far are
    /// kept, the rest of the movie is dropped, and typing carries on from here.
    bool takeOver()
    {
        if (state_ != State::Playing) return false;
        movie_.keys.resize(next_);
        movie_.checkpoints.resize(nextCheckpoint_);      // those the replay has passed
        movie_.resets.resize(nextReset_);
        nextCheckpointAt_ = (movie_.checkpoints.empty() ? 0 : movie_.checkpoints.back().cycle)
                            + kCheckpointCycles;
        live_ = next_;
        next_ = 0;
        verdict_ = Verdict::None;
        state_ = State::Recording;
        return true;
    }

    /// The machine was just put back to a state taken at `at` (a rewind
    /// frame). `snapshotAt` is that state, used when a recording is sent back
    /// to before its own start: it then restarts from there, since a movie
    /// cannot hold what happened before its start snapshot.
    Rewind rewindTo(Clock at, const std::vector<uint8_t>& snapshotAt)
    {
        const bool before = at.cycles < base_.cycles || at.keys < base_.keys;
        const uint64_t k = before ? 0 : at.keys - base_.keys;
        switch (state_) {
        case State::Recording:
            if (before || k > movie_.keys.size()) {
                startRecording(snapshotAt, at);
                return Rewind::Restarted;
            }
            live_ = static_cast<std::size_t>(k);
            // What was hashed after this point belongs to a future being left —
            // and so does a RESET pressed from here on (a frame is always
            // captured after at least one instruction, so a reset dated at the
            // frame's own cycle came after it).
            dropResetsFrom(at.cycles - base_.cycles);
            dropCheckpointsFrom(at.cycles - base_.cycles + 1);
            nextCheckpointAt_ = at.cycles - base_.cycles + kCheckpointCycles;
            return Rewind::Followed;
        case State::Playing:
            if (before || k > movie_.keys.size()) {
                abort();
                return Rewind::Stopped;
            }
            next_ = static_cast<std::size_t>(k);
            nextReset_ = 0;
            while (nextReset_ < movie_.resets.size() &&
                   movie_.resets[nextReset_].cycle < at.cycles - base_.cycles)
                ++nextReset_;
            nextCheckpoint_ = 0;
            while (nextCheckpoint_ < movie_.checkpoints.size() &&
                   movie_.checkpoints[nextCheckpoint_].cycle <= at.cycles - base_.cycles)
                ++nextCheckpoint_;
            return Rewind::Followed;
        default:
            return Rewind::Unaffected;
        }
    }

    /// Hand every key whose cycle has come to `deliver`, in order.
    template <typename Deliver>
    void deliverDue(Clock now, Deliver&& deliver)
    {
        if (state_ != State::Playing) return;
        const uint64_t at = now.cycles - base_.cycles;
        while (next_ < movie_.keys.size() && movie_.keys[next_].cycle <= at)
            deliver(movie_.keys[next_++].key);
    }

    /// How many cycles the CPU may run before the next key or the end.
    uint64_t cyclesToNextStop(Clock now) const
    {
        const uint64_t at = now.cycles - base_.cycles;
        uint64_t stop = next_ < movie_.keys.size() ? movie_.keys[next_].cycle : movie_.endCycle;
        if (nextCheckpoint_ < movie_.checkpoints.size() &&
            movie_.checkpoints[nextCheckpoint_].cycle < stop)
            stop = movie_.checkpoints[nextCheckpoint_].cycle;
        if (nextReset_ < movie_.resets.size() && movie_.resets[nextReset_].cycle < stop)
            stop = movie_.resets[nextReset_].cycle;
        return stop > at ? stop - at : 0;
    }

    bool reachedEnd(Clock now) const
    {
        return state_ == State::Playing && next_ == movie_.keys.size()
            && nextReset_ == movie_.resets.size()
            && now.cycles - base_.cycles >= movie_.endCycle;
    }

    /// Close a playback that reached its end, judging the state it reached.
    void finishPlaying(uint64_t hashNow)
    {
        verdict_ = hashNow == movie_.endHash ? Verdict::Verified : Verdict::Diverged;
        if (verdict_ == Verdict::Diverged) divergedAt_ = movie_.endCycle;
        state_ = State::Idle;
    }

    /// Stop whatever is running without a verdict (the user stopped a replay).
    void abort()
    {
        state_ = State::Idle;
        verdict_ = Verdict::None;
    }

private:
    State state_ = State::Idle;
    Verdict verdict_ = Verdict::None;
    Movie movie_;
    Clock base_;
    std::size_t next_ = 0;   // playing: the next key to hand over
    std::size_t live_ = 0;   // recording: keys on the current timeline (<= movie_.keys.size())
    uint64_t nextCheckpointAt_ = kCheckpointCycles;   // recording: when the next one is due
    std::size_t nextCheckpoint_ = 0;                  // playing: the next one to compare
    uint64_t lastGood_ = 0, divergedAt_ = 0;

    std::size_t nextReset_ = 0;                       // playing: the next RESET to press
    void dropResetsFrom(uint64_t cycle)
    {
        while (!movie_.resets.empty() && movie_.resets.back().cycle >= cycle) movie_.resets.pop_back();
    }
    void dropCheckpointsFrom(uint64_t cycle)
    {
        while (!movie_.checkpoints.empty() && movie_.checkpoints.back().cycle >= cycle)
            movie_.checkpoints.pop_back();
    }
};

} // namespace pom1::movie
