// input_movie_smoke -- an input movie recorded on a live machine replays to the
// same state, cycle for cycle, and says so; a tampered one says it did not.
//
// Issue #40 (re-recording for longplays) stands on this: keys dated to the
// emulated cycle, handed back on the same cycle, from a snapshot that carries
// everything a cycle-exact resume needs (v7's RUN section).
//
// The program under test polls the keyboard and, for every key, logs the key
// AND the low byte of a loop counter at the moment it read it. A key delivered
// even one poll late logs a different counter -- so equal logs mean the keys
// landed on the same turns of the loop, not merely in the same order.
//
// Sections:
//   1. the file format round-trips and refuses what it cannot trust
//   2. the session: due keys, where the CPU must stop, the verdict
//   3. record on a LIVE machine with DRAM refresh on, keys typed in real time;
//      replay on a fresh live machine and on a deterministic one: identical
//      logs, verdict Verified (the refresh setting and phase come back through
//      the snapshot -- the replay machines start with refresh OFF)
//   4. a tampered movie replays to a Diverged verdict
//   5. re-recording: a rewind while recording takes the movie back with the
//      machine; the re-recorded movie replays Verified (issue #40)
//   6. a replay taken over mid-way becomes a recording; the branch replays
//   7. a movie recorded on a GEN2 machine brings the card back on replay
// Given a directory, it leaves three movies there for movie_play_cli.

#include "EmulationController.h"
#include "Utf8Args.h"
#include "Utf8Path.h"
#include "InputMovie.h"
#include "SnapshotPack.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace mv = pom1::movie;
using Mode = EmulationController::ExecutionMode;

//   0280 AD 11 D0  LDA $D011      key ready?
//   0283 10 10     BPL $0295
//   0285 AD 10 D0  LDA $D010      the key
//   0288 A6 13     LDX $13        log index
//   028A 9D 00 03  STA $0300,X    log the key
//   028D A5 10     LDA $10
//   028F 9D 00 04  STA $0400,X    log the counter when it was read
//   0292 E8        INX
//   0293 86 13     STX $13
//   0295 E6 10     INC $10        count loop turns
//   0297 D0 E7     BNE $0280
//   0299 E6 11     INC $11
//   029B 4C 80 02  JMP $0280
const uint8_t kProgram[] = {
    0xAD, 0x11, 0xD0, 0x10, 0x10, 0xAD, 0x10, 0xD0, 0xA6, 0x13, 0x9D, 0x00, 0x03,
    0xA5, 0x10, 0x9D, 0x00, 0x04, 0xE8, 0x86, 0x13, 0xE6, 0x10, 0xD0, 0xE7, 0xE6,
    0x11, 0x4C, 0x80, 0x02,
};

struct Log {
    std::vector<uint8_t> keys, counters;
    bool operator==(const Log& o) const { return keys == o.keys && counters == o.counters; }
};

// Controllers and snapshots are ~260 KB each: they live on the heap, or the
// test's frame outgrows Windows' thread stack (see CLAUDE.md, Testing).
Log readLog(EmulationController& emu)
{
    auto s = std::make_unique<EmulationSnapshot>();
    emu.copySnapshot(*s);
    Log l;
    const int n = s->memory[0x13];
    l.keys.assign(s->memory.begin() + 0x0300, s->memory.begin() + 0x0300 + n);
    l.counters.assign(s->memory.begin() + 0x0400, s->memory.begin() + 0x0400 + n);
    return l;
}

// Load the key-logging program with an empty log, and run it. Typed pairs:
// MSVC's /W4 flags pair<uint16_t, uint8_t> built from two ints (C4244).
void startProgram(EmulationController& emu)
{
    std::vector<std::pair<uint16_t, uint8_t>> writes;
    for (std::size_t i = 0; i < sizeof kProgram; ++i)
        writes.emplace_back(static_cast<uint16_t>(0x0280 + i), kProgram[i]);
    writes.emplace_back(static_cast<uint16_t>(0x0013), static_cast<uint8_t>(0));
    emu.writeMemoryBatch(writes);
    emu.jumpTo(0x0280);
}

// The movie fields of a snapshot, without keeping the snapshot.
struct Status {
    uint8_t movieState = 0, movieVerdict = 0;
    uint32_t movieKeys = 0, movieKeysPlayed = 0;
    bool gen2Enabled = false;
};

Status snap(EmulationController& emu)
{
    auto s = std::make_unique<EmulationSnapshot>();
    emu.copySnapshot(*s);
    return {s->movieState, s->movieVerdict, s->movieKeys, s->movieKeysPlayed, s->gen2Enabled};
}

// Wait (bounded) for a live replay to reach its end and deliver a verdict.
uint8_t awaitVerdict(EmulationController& emu)
{
    for (int i = 0; i < 1000; ++i) {
        const Status s = snap(emu);
        if (s.movieState == 0 && s.movieVerdict != 0) return s.movieVerdict;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 0;
}

// What the program logs for typed keys: $D010 reads with bit 7 set.
std::vector<uint8_t> typed(const char* keys)
{
    std::vector<uint8_t> v;
    for (; *keys; ++keys) v.push_back(static_cast<uint8_t>(*keys | 0x80));
    return v;
}

mv::Clock C(uint64_t cycles) { return {cycles, 0}; }

std::vector<uint8_t> tiny(uint64_t end)
{
    mv::Movie m;
    m.snapshot = {1, 2, 3};
    m.keys = {{10, 'A'}, {10, 'B'}, {40, 'C'}};
    m.endCycle = end;
    m.endHash = 0x1234;
    return mv::serialize(m);
}

bool parses(const std::vector<uint8_t>& b)
{
    mv::Movie m;
    std::string e;
    return mv::parse(b.data(), b.size(), m, e);
}

} // namespace

int main(int argc, char** argv)
{
    pom1::Utf8Args utf8Args(argc, argv);
    // argv[1]: a directory to leave movies in for movie_play_cli (tools/test_movie_play.py).
    const std::string fixtures = argc > 1 ? argv[1] : "";
    // ---- 1: format ------------------------------------------------------------
    {
        const std::vector<uint8_t> b = tiny(50);
        mv::Movie m;
        std::string e;
        assert(mv::parse(b.data(), b.size(), m, e));
        assert(m.snapshot.size() == 3 && m.keys.size() == 3 && m.keys[2] == (mv::KeyEvent{40, 'C'}));
        assert(m.endCycle == 50 && m.endHash == 0x1234);
        assert(mv::serialize(m) == b && "round trip");

        std::vector<uint8_t> bad = b; bad[0] = 'X';
        assert(!parses(bad) && "magic");
        bad = b; bad[8] = 9;
        assert(!parses(bad) && "version");

        // A version-1 file (no checkpoint block) still reads: the same bytes
        // with the version put back and the empty checkpoint count taken out.
        std::vector<uint8_t> v1 = b;
        v1[8] = 1;
        v1.erase(v1.end() - 16 - 8, v1.end() - 16);          // the checkpoint and reset counts
        v1.erase(v1.begin() + 12, v1.begin() + 20);          // and the clock field
        mv::Movie old;
        assert(mv::parse(v1.data(), v1.size(), old, e) && old.keys == m.keys && old.checkpoints.empty());

        // Checkpoints ride in the file, in order, never after the end.
        mv::Movie cp = m;
        cp.checkpoints = {{20, 0xAA}, {45, 0xBB}};
        const std::vector<uint8_t> withCp = mv::serialize(cp);
        mv::Movie reread;
        assert(mv::parse(withCp.data(), withCp.size(), reread, e) && reread.checkpoints == cp.checkpoints);
        cp.checkpoints = {{45, 0xAA}, {20, 0xBB}};
        assert(!parses(mv::serialize(cp)) && "checkpoints out of order");
        cp.checkpoints = {{51, 0xAA}};
        assert(!parses(mv::serialize(cp)) && "a checkpoint after the end");
        bad = b; bad.pop_back();
        assert(!parses(bad) && "truncated");
        bad = b; bad.push_back(0);
        assert(!parses(bad) && "trailing bytes");
        assert(!parses(tiny(39)) && "a key past the end");
        bad = b; bad[8 + 4 + 8 + 4 + 3] = 0xFF;   // key count low byte -> huge
        assert(!parses(bad) && "count larger than the file");
        mv::Movie back = m; back.keys[1].cycle = 5;
        assert(!parses(mv::serialize(back)) && "cycles going backwards");

        // Resets (v3): the RESET key and a machine change with the machine it left,
        // each with the number of keys that came before it.
        mv::Movie rs = m;
        rs.resets = {{10, 0xFF00, {}, 0}, {40, 0xFF00, {9, 8, 7, 6}, 2}};
        const std::vector<uint8_t> withResets = mv::serialize(rs);
        assert(mv::parse(withResets.data(), withResets.size(), reread, e) && reread.resets == rs.resets);
        bad = withResets; bad.erase(bad.end() - 17);          // one byte of the machine snapshot
        assert(!parses(bad) && "a machine snapshot cut short");
        rs.resets[1].keysBefore = 4;
        assert(!parses(mv::serialize(rs)) && "a reset counting keys the movie lacks");
        rs.resets = {{51, 0xFF00, {}, 0}};
        assert(!parses(mv::serialize(rs)) && "a reset after the end");
        // A version-2 file's resets are ten bytes each and still read.
        rs.resets = {{10, 0x0280, {}, 0}};
        std::vector<uint8_t> v2 = mv::serialize(rs);
        v2[8] = 2;
        v2.erase(v2.end() - 16 - 8, v2.end() - 16);          // keysBefore and the snapshot length
        mv::Movie old2;
        assert(mv::parse(v2.data(), v2.size(), old2, e) && old2.resets == rs.resets);
        std::printf("[1] format: round trip, 10 refusals, v1 and v2 still read\n");
    }

    // ---- 2: session -----------------------------------------------------------
    {
        mv::Movie m;
        m.keys = {{100, 'A'}, {100, 'B'}, {250, 'C'}};
        m.endCycle = 300;
        m.endHash = 42;
        mv::Session s;
        s.startPlaying(m, C(1000));                      // counter already at 1000
        std::string got;
        auto type = [&got](uint8_t k) { got.push_back(static_cast<char>(k)); };
        assert(s.cyclesToNextStop(C(1000)) == 100);
        s.deliverDue(C(1099), type);
        assert(got.empty() && "not yet");
        s.deliverDue(C(1100), type);
        assert(got == "AB" && "both keys of cycle 100, in order");
        assert(s.cyclesToNextStop(C(1100)) == 150);
        s.deliverDue(C(1260), type);                     // overshoot: still delivered
        assert(got == "ABC" && s.cyclesToNextStop(C(1260)) == 40);
        assert(!s.reachedEnd(C(1299)) && s.reachedEnd(C(1300)));
        s.finishPlaying(41);
        assert(s.verdict() == mv::Session::Verdict::Diverged);
        s.startPlaying(m, C(0));
        s.deliverDue(C(300), type);
        s.finishPlaying(42);
        assert(s.verdict() == mv::Session::Verdict::Verified);
        std::printf("[2] session: due keys, stops, verdicts\n");
    }

    // ---- 2b: re-recording, pure -------------------------------------------------
    {
        using R = mv::Session::Rewind;
        const std::vector<uint8_t> frame = {9, 9};
        mv::Session s;
        s.startRecording({1}, {1000, 7});                // 7 keys typed before the start
        s.recordKey({1100, 7}, 'A');
        s.recordKey({1200, 8}, 'X');
        s.recordKey({1300, 9}, 'Y');
        assert(s.keys() == 3);
        // Back to a frame taken after A, before X: the mistake is off the timeline...
        assert(s.rewindTo({1150, 8}, frame) == R::Followed && s.keys() == 1);
        // ...but still there if the user goes forward again without typing.
        assert(s.rewindTo({1350, 10}, frame) == R::Followed && s.keys() == 3);
        assert(s.rewindTo({1150, 8}, frame) == R::Followed);
        s.recordKey({1500, 8}, 'B');                     // a new key ends that future
        assert(s.keys() == 2);
        assert(s.rewindTo({1600, 10}, frame) == R::Restarted
               && "a frame beyond the keys this timeline holds cannot be followed");
        mv::Movie m = s.finishRecording({1700, 10}, 5);
        assert(m.snapshot == frame && m.keys.empty() && m.endCycle == 100);

        s.startRecording({1}, {1000, 7});
        s.recordKey({1100, 7}, 'A');
        s.recordKey({1200, 8}, 'B');
        // Same cycle as the start, but the key count says the frame precedes it.
        assert(s.rewindTo({1000, 6}, frame) == R::Restarted && s.keys() == 0);
        s.recordKey({1050, 6}, 'Q');
        m = s.finishRecording({1100, 7}, 5);
        assert(m.keys.size() == 1 && m.keys[0] == (mv::KeyEvent{50, 'Q'}) && m.snapshot == frame);

        // Playing: a rewind resumes the replay from that point; before its
        // start, it stops the replay.
        mv::Movie p;
        p.keys = {{100, 'A'}, {200, 'B'}, {300, 'C'}};
        p.endCycle = 400;
        s.startPlaying(p, {0, 0});
        std::string got;
        auto type = [&got](uint8_t k) { got.push_back(static_cast<char>(k)); };
        s.deliverDue({250, 0}, type);
        assert(got == "AB" && s.keysPlayed() == 2);
        assert(s.rewindTo({150, 1}, frame) == R::Followed && s.keysPlayed() == 1);
        s.deliverDue({250, 1}, type);
        assert(got == "ABB");
        // Take over at key 2: the played keys start a recording.
        assert(s.takeOver() && s.state() == mv::Session::State::Recording && s.keys() == 2);
        s.recordKey({260, 2}, 'Z');
        m = s.finishRecording({400, 3}, 1);
        assert(m.keys.size() == 3 && m.keys[2] == (mv::KeyEvent{260, 'Z'}) && m.endCycle == 400);
        s.startPlaying(p, {1000, 5});
        assert(s.rewindTo({900, 5}, frame) == R::Stopped
               && s.state() == mv::Session::State::Idle);
        assert(!s.takeOver() && "nothing to take over");
        std::printf("[2b] re-recording: follow, keep the future, restart, take over\n");
    }

    // ---- 3: record live, replay live and deterministic ---------------------------
    std::vector<uint8_t> recording;
    Log recorded;
    {
        auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        EmulationController& emu = *emuOwned;
        emu.setDramRefreshEnabled(true);   // the replays start with it OFF
        startProgram(emu);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        std::string err;
        assert(emu.startInputMovieRecording(err));
        for (char c : std::string("HELLO")) {
            emu.queueKey(c);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        assert(emu.stopInputMovie(&recording) && !recording.empty());
        recorded = readLog(emu);
        assert(recorded.keys.size() == 5 && "all five keys reached the program");
    }
    mv::Movie parsed;
    {
        std::string e;
        assert(mv::parse(recording.data(), recording.size(), parsed, e));
        assert(parsed.keys.size() == 5 && parsed.endCycle > parsed.keys.back().cycle);
    }
    {
        auto liveOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        EmulationController& live = *liveOwned;
        std::string err;
        assert(live.playInputMovie(recording, err));
        const uint8_t v = awaitVerdict(live);
        const Log l = readLog(live);
        std::printf("[3] live replay: verdict %u, keys %zu\n", v, l.keys.size());
        assert(v == 1 && "a live replay reaches the recorded state");
        assert(l == recorded && "same keys read on the same loop turns");
    }
    {
        auto detOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& det = *detOwned;
        std::string err;
        assert(det.playInputMovie(recording, err));
        det.runCyclesSync(parsed.endCycle + 5000);
        const Status s = snap(det);
        std::printf("    deterministic replay: verdict %u\n", s.movieVerdict);
        assert(s.movieState == 0 && s.movieVerdict == 1);
        assert(readLog(det) == recorded);
    }

    // ---- 4: tampering is caught ----------------------------------------------------
    {
        mv::Movie t = parsed;
        t.keys[2].key = 'J';               // a different key...
        t.keys[3].cycle += 200000;          // ...and one typed much later
        t.keys[4].cycle = std::max(t.keys[4].cycle, t.keys[3].cycle);
        t.endCycle = std::max(t.endCycle, t.keys[4].cycle);
        auto detOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& det = *detOwned;
        std::string err;
        assert(det.playInputMovie(mv::serialize(t), err));
        det.runCyclesSync(t.endCycle + 5000);
        const Status s = snap(det);
        std::printf("[4] tampered replay: verdict %u\n", s.movieVerdict);
        assert(s.movieVerdict == 2 && "a replay that did not reach the recorded state says so");
    }

    // ---- 5: re-record over a mistake with the rewind timeline -----------------------
    // Type A, let a rewind frame be taken, type a wrong key, rewind to that frame,
    // type B. The movie must hold A then B -- the mistake gone -- and replay to
    // exactly the machine that was left running.
    std::vector<uint8_t> rerecorded;
    Log rerecordedLog;
    {
        auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        EmulationController& emu = *emuOwned;
        startProgram(emu);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        std::string err;
        emu.setRewindEnabled(true);
        assert(emu.startInputMovieRecording(err));
        emu.queueKey('A');
        std::this_thread::sleep_for(std::chrono::milliseconds(600));   // >= 2 captures
        const std::size_t afterA = emu.getRewindStatus().frameCount - 1;
        assert(afterA >= 1 && "a rewind frame was taken after A");
        emu.queueKey('X');
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        assert(readLog(emu).keys == typed("AX"));
        emu.rewindResumeHere(afterA);
        assert(readLog(emu).keys == typed("A") && "the machine went back");
        const Status st = snap(emu);
        assert(st.movieState == 1 && st.movieKeys == 1 && "the movie went back with it");
        emu.queueKey('B');
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        assert(emu.stopInputMovie(&rerecorded));
        rerecordedLog = readLog(emu);
        assert(rerecordedLog.keys == typed("AB"));
        emu.setRewindEnabled(false);
    }
    {
        mv::Movie m;
        std::string e;
        assert(mv::parse(rerecorded.data(), rerecorded.size(), m, e));
        assert(m.keys.size() == 2 && m.keys[0].key == 'A' && m.keys[1].key == 'B');
        auto detOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& det = *detOwned;
        std::string err;
        assert(det.playInputMovie(rerecorded, err));
        det.runCyclesSync(m.endCycle + 5000);
        const Status s = snap(det);
        std::printf("[5] re-recorded over a mistake: verdict %u, log %zu keys\n",
                    s.movieVerdict, readLog(det).keys.size());
        assert(s.movieVerdict == 1 && "the re-recorded movie replays to the machine it ended on");
        assert(readLog(det) == rerecordedLog);
    }

    // ---- 5b: a machine change rewound over leaves the movie with the machine --------
    // Type A, hard-reset by mistake (the movie takes the changed machine), rewind
    // to before it, type B: the movie holds A, B and no change, and replays.
    {
        auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Live);
        EmulationController& emu = *emuOwned;
        startProgram(emu);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        std::string err;
        emu.setRewindEnabled(true);
        assert(emu.startInputMovieRecording(err));
        emu.queueKey('A');
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        const std::size_t afterA = emu.getRewindStatus().frameCount - 1;
        assert(afterA >= 1);
        emu.hardReset(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        assert(snap(emu).movieState == 1 && "the hard reset did not close the recording");
        emu.rewindResumeHere(afterA);
        assert(readLog(emu).keys == typed("A") && "the program is back");
        emu.queueKey('B');
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::vector<uint8_t> bytes;
        assert(emu.stopInputMovie(&bytes));
        const Log log = readLog(emu);
        emu.setRewindEnabled(false);
        mv::Movie m;
        assert(mv::parse(bytes.data(), bytes.size(), m, err));
        assert(m.keys.size() == 2 && m.resets.empty() && "the reset left with the timeline it was on");
        auto det = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        assert(det->playInputMovie(bytes, err));
        det->runCyclesSync(m.endCycle + 5000);
        std::printf("[5b] hard reset rewound over: verdict %u\n", snap(*det).movieVerdict);
        assert(snap(*det).movieVerdict == 1 && readLog(*det) == log);
    }

    // ---- 6: take over a replay, branch, and replay the branch ------------------------
    {
        std::vector<uint8_t> branch;
        Log branchLog;
        {
            auto detOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            EmulationController& det = *detOwned;
            std::string err;
            assert(det.playInputMovie(recording, err));
            det.runCyclesSync(parsed.keys[1].cycle + 100);   // H and E played
            assert(snap(det).movieKeysPlayed == 2);
            assert(det.startInputMovieRecording(err) && "take over");
            assert(snap(det).movieState == 1);
            det.runCyclesSync(3000);
            det.queueKey('Z');
            det.deliverQueuedKeys();
            det.runCyclesSync(20000);
            assert(det.stopInputMovie(&branch));
            branchLog = readLog(det);
            assert(branchLog.keys == typed("HEZ"));
        }
        auto detOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& det = *detOwned;
        std::string err;
        assert(det.playInputMovie(branch, err));
        mv::Movie m;
        assert(mv::parse(branch.data(), branch.size(), m, err));
        det.runCyclesSync(m.endCycle + 5000);
        const Status s = snap(det);
        std::printf("[6] branch taken over a replay: verdict %u\n", s.movieVerdict);
        assert(s.movieVerdict == 1 && readLog(det) == branchLog);
    }

    // ---- 6b: checkpoints, pure -----------------------------------------------------
    {
        mv::Session rec;
        rec.startRecording({1}, C(500));
        assert(!rec.checkpointDue(C(500 + mv::kCheckpointCycles - 1)));
        assert(rec.checkpointDue(C(500 + mv::kCheckpointCycles)));
        rec.recordCheckpoint(C(500 + mv::kCheckpointCycles + 3), 0x11);       // at the slice's end
        assert(!rec.checkpointDue(C(500 + 2 * mv::kCheckpointCycles)));
        rec.recordCheckpoint(C(500 + 2 * mv::kCheckpointCycles + 9), 0x22);
        const mv::Movie m = rec.finishRecording(C(500 + 3 * mv::kCheckpointCycles), 0x33);
        assert(m.checkpoints.size() == 2 && m.checkpoints[0].cycle == mv::kCheckpointCycles + 3);

        // A replay stops ON a checkpoint, and says between which two it broke.
        mv::Session play;
        play.startPlaying(m, C(0));
        assert(play.cyclesToNextStop(C(0)) == mv::kCheckpointCycles + 3);
        assert(play.checkpointsHold(C(mv::kCheckpointCycles + 3), [] { return uint64_t{0x11}; }));
        assert(!play.checkpointsHold(C(2 * mv::kCheckpointCycles + 9), [] { return uint64_t{0x99}; }));
        assert(play.verdict() == mv::Session::Verdict::Diverged && play.state() == mv::Session::State::Idle);
        assert(play.divergedBetween().first == mv::kCheckpointCycles + 3 &&
               play.divergedBetween().second == 2 * mv::kCheckpointCycles + 9);
        std::printf("[6b] checkpoints: due, recorded, compared, divergence bracketed\n");
    }

    // ---- 6c: a long replay says WHERE it diverged ---------------------------------------
    {
        auto recOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& rec = *recOwned;
        startProgram(rec);
        std::string err;
        assert(rec.startInputMovieRecording(err));
        rec.runCyclesSync(1'200'000);
        rec.queueKey('K');
        rec.deliverQueuedKeys();
        rec.runCyclesSync(2'000'000);
        std::vector<uint8_t> bytes;
        assert(rec.stopInputMovie(&bytes));
        mv::Movie m;
        assert(mv::parse(bytes.data(), bytes.size(), m, err));
        std::printf("[6c] %zu checkpoints over %llu cycles\n", m.checkpoints.size(),
                    static_cast<unsigned long long>(m.endCycle));
        assert(m.checkpoints.size() == 3);

        const auto replay = [](const std::vector<uint8_t>& movie, uint64_t cycles) {
            auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            std::string e;
            assert(emu->playInputMovie(movie, e));
            emu->runCyclesSync(cycles);
            auto s = std::make_unique<EmulationSnapshot>();
            emu->copySnapshot(*s);
            return s;
        };
        assert(replay(bytes, m.endCycle + 5000)->movieVerdict == 1 && "checkpoints hold on a faithful replay");

        // The same movie with its SECOND checkpoint falsified: the verdict falls
        // there, a third of the way in, and names the bracket.
        mv::Movie bad = m;
        bad.checkpoints[1].hash ^= 1;
        const auto s = replay(mv::serialize(bad), m.checkpoints[1].cycle + 5000);
        std::printf("     %s\n", s->movieNote.c_str());
        assert(s->movieVerdict == 2 && s->movieState == 0 && "closed long before the end");
        assert(s->movieNote.find("between cycle " + std::to_string(m.checkpoints[0].cycle) +
                                 " and cycle " + std::to_string(m.checkpoints[1].cycle)) != std::string::npos);
    }

    // ---- 6d: the machine changed under the movie ---------------------------------------
    {
        const auto status = [](EmulationController& emu) {
            auto s = std::make_unique<EmulationSnapshot>();
            emu.copySnapshot(*s);
            return s;
        };
        // A recording goes THROUGH a change: when the CPU resumes, the movie
        // takes the machine as it stands, and the replay restores it there.
        // `inHash`: the end hash covers the 64 KB and the registers, so taking the
        // change out of the movie shows there. An idle card plugged in does not.
        struct Change { const char* name; bool inHash; bool light; void (*apply)(EmulationController&); };
        const Change changes[] = {
            {"memory edit", true, true, [](EmulationController& e) { e.writeMemory(0x0300, 0xEA); }},
            {"card change", false, false, [](EmulationController& e) { e.setCardEnabled(pom1::CardId::Sid, true); }},
            {"jump",        true, false, [](EmulationController& e) { e.jumpTo(0x0280); }},
            // Several changes with no cycle between them are ONE machine to carry.
            {"edits + jump", true, false, [](EmulationController& e) {
                 e.writeMemory(0x0300, 0xEA);
                 e.writeMemoryBatch({{uint16_t{0x0301}, uint8_t{0x60}}, {uint16_t{0x0013}, uint8_t{0}}});
                 e.jumpTo(0x0280);
             }},
        };
        for (const Change& change : changes) {
            auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            EmulationController& emu = *emuOwned;
            startProgram(emu);
            std::string err;
            assert(emu.startInputMovieRecording(err));
            emu.runCyclesSync(30000);
            emu.queueKey('Z');
            emu.deliverQueuedKeys();
            emu.runCyclesSync(30000);
            change.apply(emu);
            const auto s = status(emu);
            assert(s->movieState == 1 && !s->movieCutPending && "still recording");
            emu.runCyclesSync(30000);
            emu.queueKey('Y');
            emu.deliverQueuedKeys();
            emu.runCyclesSync(30000);
            std::vector<uint8_t> bytes;
            assert(emu.stopInputMovie(&bytes));
            mv::Movie m;
            assert(mv::parse(bytes.data(), bytes.size(), m, err) && m.keys.size() == 2);
            assert(m.resets.size() == 1 && !m.resets[0].machine.empty());
            // An edit is carried as its bytes; anything else as the machine it left.
            assert(mv::isEdits(m.resets[0].machine) == change.light);
            // (a few KB packed where the raw machine is ~115 KB — SnapshotPack.h).
            assert(change.light ? m.resets[0].machine.size() == 4 + 3
                                : pom1::snappack::isPacked(m.resets[0].machine) && m.resets[0].machine.size() > 500);
            const auto replay = [&status](const std::vector<uint8_t>& movie, uint64_t cycles) {
                auto e = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
                std::string why;
                assert(e->playInputMovie(movie, why));
                e->runCyclesSync(cycles);
                return status(*e)->movieVerdict;
            };
            const unsigned faithful = replay(bytes, m.endCycle + 5000);
            mv::Movie without = m;
            without.resets.clear();
            std::printf("[6d] %-12s -> carried at cycle %llu in %zu bytes, replay verdict %u\n", change.name,
                        static_cast<unsigned long long>(m.resets[0].cycle), m.resets[0].machine.size(), faithful);
            assert(faithful == 1 && "the replay went through the change");
            assert(replay(mv::serialize(without), m.endCycle + 5000) == (change.inHash ? 2u : 1u) &&
                   "and without it the same keys do not reach the same machine");
        }

        // A change made as the very last thing is in the movie too.
        {
            auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            startProgram(*emu);
            std::string err;
            assert(emu->startInputMovieRecording(err));
            emu->runCyclesSync(30000);
            emu->writeMemory(0x0300, 0xEA);
            std::vector<uint8_t> bytes;
            assert(emu->stopInputMovie(&bytes));
            mv::Movie m;
            assert(mv::parse(bytes.data(), bytes.size(), m, err));
            assert(m.resets.size() == 1 && m.resets[0].cycle == m.endCycle);
            auto e = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            assert(e->playInputMovie(bytes, err));
            e->runCyclesSync(m.endCycle + 5000);
            assert(status(*e)->movieVerdict == 1);
        }

        // The RESET key is not such a change: it is INPUT. The recording goes
        // through it, and the replay presses it on the same cycle.
        {
            auto recOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            EmulationController& rec = *recOwned;
            startProgram(rec);
            std::string err;
            assert(rec.startInputMovieRecording(err));
            rec.runCyclesSync(30000);
            rec.queueKey('A');
            rec.deliverQueuedKeys();
            rec.runCyclesSync(20000);
            rec.softReset();                              // the red key, mid-run
            assert(status(rec)->movieState == 1 && !status(rec)->movieCutPending && "still recording");
            rec.runCyclesSync(25000);
            rec.queueKey('B');
            rec.deliverQueuedKeys();
            rec.runCyclesSync(25000);
            std::vector<uint8_t> bytes;
            assert(rec.stopInputMovie(&bytes));
            mv::Movie m;
            assert(mv::parse(bytes.data(), bytes.size(), m, err));
            assert(m.resets.size() == 1 && m.keys.size() == 2);

            const auto verdict = [&status](const std::vector<uint8_t>& movie, uint64_t cycles) {
                auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
                std::string e;
                assert(emu->playInputMovie(movie, e));
                emu->runCyclesSync(cycles);
                return status(*emu)->movieVerdict;
            };
            assert(verdict(bytes, m.endCycle + 5000) == 1 && "the replay pressed RESET on its cycle");
            mv::Movie without = m;
            without.resets.clear();
            assert(verdict(mv::serialize(without), m.endCycle + 5000) == 2 &&
                   "the same movie with the reset taken out does NOT reach the same machine");
            std::printf("[6d] RESET key  -> recorded at cycle %llu, replayed; without it the replay diverges\n",
                        static_cast<unsigned long long>(m.resets[0].cycle));
        }

        // Nor is a HARD reset any more — but it is not reproducible either: with
        // RAM noise on, the power cycle fills RAM from the host's random source.
        // The movie carries the machine it left, and the replay restores it.
        {
            auto recOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            EmulationController& rec = *recOwned;
            rec.setSystemRamNoiseOnReset(true);
            startProgram(rec);
            std::string err;
            assert(rec.startInputMovieRecording(err));
            rec.runCyclesSync(30000);
            rec.queueKey('A');
            rec.deliverQueuedKeys();
            rec.runCyclesSync(20000);
            rec.queueKey('Z');
            rec.deliverQueuedKeys();                      // typed, then wiped: same cycle as the reset
            rec.hardReset(false);
            assert(status(rec)->movieState == 1 && !status(rec)->movieCutPending && "still recording");
            rec.runCyclesSync(40000);                     // the Monitor, on noise-filled RAM
            rec.queueKey('B');
            rec.deliverQueuedKeys();
            rec.softReset();                              // and the red key after a power cycle
            rec.runCyclesSync(40000);
            std::vector<uint8_t> bytes;
            assert(rec.stopInputMovie(&bytes));
            mv::Movie m;
            assert(mv::parse(bytes.data(), bytes.size(), m, err));
            assert(m.resets.size() == 2 && m.keys.size() == 3);
            assert(!m.resets[0].machine.empty() && m.resets[0].keysBefore == 2 && "Z came before it");
            assert(m.resets[1].machine.empty() && m.resets[1].keysBefore == 3);
            assert(m.resets[0].cycle == m.keys[1].cycle && "a key and the power cycle share a cycle");

            const auto verdict = [&status](const std::vector<uint8_t>& movie, uint64_t cycles) {
                auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
                std::string e;
                assert(emu->playInputMovie(movie, e));
                emu->runCyclesSync(cycles);
                return status(*emu);
            };
            assert(verdict(bytes, m.endCycle + 5000)->movieVerdict == 1 &&
                   "the replay came out of the power cycle on the recorded machine");
            // Pressed again instead of restored, the hard reset lands elsewhere.
            mv::Movie pressed = m;
            pressed.resets[0].machine.clear();
            assert(verdict(mv::serialize(pressed), m.endCycle + 5000)->movieVerdict == 2);
            // The key typed before it, replayed AFTER it, is a key the machine kept.
            mv::Movie late = m;
            late.resets[0].keysBefore = 1;
            assert(verdict(mv::serialize(late), m.endCycle + 5000)->movieVerdict == 2 &&
                   "the order of a key and a power cycle on one cycle is part of the movie");
            // A snapshot the loader refuses stops the replay, with no verdict.
            mv::Movie broken = m;
            broken.resets[0].machine.resize(40);
            const auto b = verdict(mv::serialize(broken), m.endCycle + 5000);
            assert(b->movieState == 0 && b->movieVerdict == 0);
            assert(b->movieNote.find("could not be restored") != std::string::npos);
            std::printf("[6d] hard reset -> recorded at cycle %llu with a %zu-byte machine, replayed\n",
                        static_cast<unsigned long long>(m.resets[0].cycle), m.resets[0].machine.size());
        }

        // A REPLAY hit by the same thing stops without a verdict: interrupted, not wrong.
        auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& emu = *emuOwned;
        startProgram(emu);
        std::string err;
        assert(emu.startInputMovieRecording(err));
        emu.runCyclesSync(60000);
        std::vector<uint8_t> movie;
        assert(emu.stopInputMovie(&movie));
        assert(emu.playInputMovie(movie, err));
        emu.runCyclesSync(20000);
        emu.hardReset(false);
        const auto s = status(emu);
        assert(s->movieState == 0 && s->movieVerdict == 0 && !s->movieCutPending);
        assert(s->movieNote.find("replay stopped") != std::string::npos);
    }

    // ---- 6d2: a FILE loaded under the movie -------------------------------------------
    // The four entry points that put a file into the machine each go through
    // movieMachineChanged; the table above only edits memory by hand. Each load
    // here leaves a byte the recording did not have ($0500), so taking the
    // change out of the movie shows in the end hash.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() /
            ("pom1_input_movie_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code ec;
        fs::create_directories(dir, ec);
        assert(!ec);
        static std::string binPath, hexPath, ramPath, snapPath;       // the lambdas below capture nothing
        binPath = pom1::utf8(dir / "program.bin");
        hexPath = pom1::utf8(dir / "program.txt");
        ramPath = pom1::utf8(dir / "patch.bin");
        snapPath = pom1::utf8(dir / "machine.pom1snap");
        {
            // The key logger again, padded up to $0500, and a marker there.
            std::vector<uint8_t> image(0x0500 - 0x0280 + 1, 0);
            std::memcpy(image.data(), kProgram, sizeof kProgram);
            image.back() = 0xB1;
            std::ofstream bin(dir / "program.bin", std::ios::binary);
            bin.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
            std::ofstream hex(dir / "program.txt");
            hex << "0280:";
            for (uint8_t b : kProgram) { char t[8]; std::snprintf(t, sizeof t, " %02X", b); hex << t; }
            hex << "\n0500: B2\n";
            const uint8_t patch[] = {0xB3, 0xB3};
            std::ofstream ram(dir / "patch.bin", std::ios::binary);
            ram.write(reinterpret_cast<const char*>(patch), sizeof patch);
            // A machine saved earlier: the same program, another marker.
            auto saved = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            startProgram(*saved);
            saved->writeMemory(0x0500, 0xB4);
            saved->runCyclesSync(1000);
            std::string err;
            assert(saved->saveSnapshot(snapPath, err));
        }
        const auto status = [](EmulationController& emu) {
            auto st = std::make_unique<EmulationSnapshot>();
            emu.copySnapshot(*st);
            return st;
        };
        struct Load { const char* name; uint8_t marker; bool (*apply)(EmulationController&, std::string&); };
        const Load loads[] = {
            {"binary load", 0xB1, [](EmulationController& e, std::string& err) { return e.loadBinary(binPath, 0x0280, err); }},
            {"hex dump load", 0xB2, [](EmulationController& e, std::string& err) {
                 uint16_t start = 0;
                 return e.loadHexDump(hexPath, start, err) && start == 0x0280;
             }},
            {"load into RAM", 0xB3, [](EmulationController& e, std::string& err) {
                 return e.loadBinaryToRam(ramPath, 0x0500, err, false);
             }},
            {"snapshot load", 0xB4, [](EmulationController& e, std::string& err) { return e.loadSnapshot(snapPath, err); }},
        };
        for (const Load& load : loads) {
            auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            EmulationController& emu = *emuOwned;
            startProgram(emu);
            std::string err;
            assert(emu.startInputMovieRecording(err));
            emu.runCyclesSync(30000);
            emu.queueKey('Z');
            emu.deliverQueuedKeys();
            emu.runCyclesSync(30000);
            const bool loaded = load.apply(emu, err);
            if (!loaded) std::printf("[6d2] %s: %s\n", load.name, err.c_str());
            assert(loaded);
            assert(status(emu)->movieState == 1 && !status(emu)->movieCutPending && "still recording");
            emu.runCyclesSync(30000);
            emu.queueKey('Y');
            emu.deliverQueuedKeys();
            emu.runCyclesSync(30000);
            assert(status(emu)->memory[0x0500] == load.marker && "the file is in the machine");
            std::vector<uint8_t> bytes;
            assert(emu.stopInputMovie(&bytes));
            mv::Movie m;
            assert(mv::parse(bytes.data(), bytes.size(), m, err));
            assert(m.resets.size() == 1 && !m.resets[0].machine.empty() && "one machine carried");
            const auto replay = [&status](const std::vector<uint8_t>& movie, uint64_t cycles, uint8_t& marker) {
                auto e = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
                std::string why;
                assert(e->playInputMovie(movie, why));
                e->runCyclesSync(cycles);
                const auto st = status(*e);
                marker = st->memory[0x0500];
                return st->movieVerdict;
            };
            uint8_t marker = 0;
            const unsigned faithful = replay(bytes, m.endCycle + 5000, marker);
            std::printf("[6d2] %-13s -> carried at cycle %llu (%zu keys), replay verdict %u\n", load.name,
                        static_cast<unsigned long long>(m.resets[0].cycle), m.keys.size(), faithful);
            assert(faithful == 1 && marker == load.marker && "the replay has the file's bytes without the file");
            mv::Movie without = m;
            without.resets.clear();
            assert(replay(mv::serialize(without), m.endCycle + 5000, marker) == 2u && marker != load.marker &&
                   "and without the carried machine the replay diverges");
        }
        fs::remove_all(dir, ec);
    }

    // ---- 6d3: a movie with no room left ------------------------------------------------
    // Every separated change that is not a memory edit costs a machine snapshot
    // (here: a card plugged or pulled, with an edit beside it). Past the file format's
    // limit the recording is CLOSED before the change that does not fit — kept,
    // replayable, and the note says why — instead of growing into a file
    // parse() would refuse.
    {
        const auto status = [](EmulationController& emu) {
            auto st = std::make_unique<EmulationSnapshot>();
            emu.copySnapshot(*st);
            return st;
        };
        auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& emu = *emuOwned;
        startProgram(emu);
        // A machine whose RAM does not pack: 44 KB of noise, as a program that
        // decrunched a picture leaves it. (A machine full of zeros packs to a
        // few KB, and a movie then holds thousands of them.)
        {
            std::vector<std::pair<uint16_t, uint8_t>> noise;
            uint32_t r = 0xC0FFEE11u;
            for (uint32_t a = 0x1000; a < 0xC000; ++a) {
                r ^= r << 13; r ^= r >> 17; r ^= r << 5;
                noise.emplace_back(static_cast<uint16_t>(a), static_cast<uint8_t>(r >> 9));
            }
            emu.writeMemoryBatch(noise);
        }
        std::string err;
        assert(emu.startInputMovieRecording(err));
        emu.runCyclesSync(20000);
        emu.queueKey('K');
        emu.deliverQueuedKeys();
        emu.runCyclesSync(20000);
        int carried = 0;
        bool closed = false;
        for (; carried < 2000 && !closed; ++carried) {
            emu.writeMemory(0x0500, static_cast<uint8_t>(carried));
            emu.setCardEnabled(pom1::CardId::Sid, (carried & 1) == 0);   // a change only a snapshot carries
            const auto st = status(emu);
            closed = st->movieState != 1 || st->movieCutPending;
            if (!closed) emu.runCyclesSync(500);
        }
        --carried;                                   // the last edit is the one that did not fit
        const auto st = status(emu);
        assert(closed && st->movieCutPending && st->movieState == 0 && "closed by the machine, waiting to be collected");
        assert(st->movieNote.find("the movie is full") != std::string::npos);
        assert(st->movieNote.find("a memory edit") != std::string::npos && "the note says what found it full");
        assert(status(emu)->memory[0x0500] == static_cast<uint8_t>(carried));
        assert(st->memory[0x0500] == static_cast<uint8_t>(carried) && "the edit itself still happened");
        std::vector<uint8_t> bytes;
        assert(emu.stopInputMovie(&bytes) && "the closed recording is collected like any other");
        assert(bytes.size() <= mv::kMaxMovieBytes && "a file parse() accepts");
        mv::Movie m;
        assert(mv::parse(bytes.data(), bytes.size(), m, err));
        assert(m.keys.size() == 1 && m.resets.size() == static_cast<std::size_t>(carried));
        assert(carried > 50 && "the limit is tens of megabytes, not a handful of edits");
        // Nothing is left pending: the machine runs on, and a new recording starts clean.
        emu.runCyclesSync(5000);
        assert(status(emu)->movieState == 0 && !status(emu)->movieCutPending);
        assert(emu.startInputMovieRecording(err) && emu.stopInputMovie(nullptr));
        auto e = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        assert(e->playInputMovie(bytes, err));
        e->runCyclesSync(m.endCycle + 5000);
        const auto end = status(*e);
        std::printf("[6d3] full after %d carried machines, %.1f MB; replay verdict %u\n", carried,
                    static_cast<double>(bytes.size()) / (1024.0 * 1024.0), end->movieVerdict);
        assert(end->movieVerdict == 1 && end->memory[0x0500] == static_cast<uint8_t>(carried - 1) &&
               "the replay ends where the recording was closed: before the edit that did not fit");
    }

    // ---- 6d4: memory edits are carried as bytes (format v4) ----------------------------
    {
        // Pure: the blob.
        const std::vector<mv::Edit> list = {{uint16_t{0x0300}, uint8_t{0xEA}}, {uint16_t{0xFFFF}, uint8_t{0x00}}};
        const std::vector<uint8_t> blob = mv::packEdits(list);
        std::vector<mv::Edit> back;
        assert(blob.size() == 4 + 6 && mv::isEdits(blob) && mv::unpackEdits(blob, back) && back == list);
        assert(!mv::isEdits({}) && !mv::isEdits({'P', 'O', 'M', '1', 'S', 'N', 'A', 'P'}));
        std::vector<uint8_t> odd = blob;
        odd.pop_back();
        assert(!mv::unpackEdits(odd, back) && "not a whole number of edits");
        assert(!mv::unpackEdits({'E', 'D', 'I', 'T'}, back) && "an edit event with no edit");
        {
            mv::Movie m;
            m.snapshot = {1, 2, 3};
            m.resets = {{10, 0xFF00, blob, 0}};
            m.endCycle = 50;
            std::vector<uint8_t> file = mv::serialize(m);
            mv::Movie r;
            std::string e;
            assert(mv::parse(file.data(), file.size(), r, e) && r.resets == m.resets);
            m.resets[0].machine = odd;
            file = mv::serialize(m);
            assert(!mv::parse(file.data(), file.size(), r, e) && e.find("damaged memory edits") != std::string::npos);
            // A v3 reader never knew them: a v3 file that holds one is refused.
            m.resets[0].machine = blob;
            file = mv::serialize(m);
            file[8] = 3;
            assert(!mv::parse(file.data(), file.size(), r, e));
        }

        const auto status = [](EmulationController& emu) {
            auto st = std::make_unique<EmulationSnapshot>();
            emu.copySnapshot(*st);
            return st;
        };
        const auto replay = [&status](const std::vector<uint8_t>& movie, uint64_t cycles) {
            auto e = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            std::string why;
            assert(e->playInputMovie(movie, why));
            e->runCyclesSync(cycles);
            return status(*e);
        };
        // A painting session: three thousand strokes, each separated from the next
        // by CPU cycles. As snapshots this closed the movie after ~270.
        {
            auto emuOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            EmulationController& emu = *emuOwned;
            startProgram(emu);
            std::string err;
            assert(emu.startInputMovieRecording(err));
            for (int stroke = 0; stroke < 3000; ++stroke) {
                emu.writeMemoryBatch({{static_cast<uint16_t>(0x2000 + stroke), static_cast<uint8_t>(stroke * 7)},
                                      {static_cast<uint16_t>(0x3000 + stroke), static_cast<uint8_t>(stroke)}});
                emu.runCyclesSync(300);
                if (stroke == 1500) { emu.queueKey('P'); emu.deliverQueuedKeys(); }
            }
            assert(status(emu)->movieState == 1 && !status(emu)->movieCutPending && "still recording");
            std::vector<uint8_t> bytes;
            assert(emu.stopInputMovie(&bytes));
            mv::Movie m;
            assert(mv::parse(bytes.data(), bytes.size(), m, err) && m.resets.size() == 3000 && m.keys.size() == 1);
            for (const mv::ResetEvent& r : m.resets) assert(mv::isEdits(r.machine) && r.machine.size() == 10);
            const auto end = replay(bytes, m.endCycle + 5000);
            std::printf("[6d4] 3000 strokes: %zu KB (was 268 strokes for 30 MB); replay verdict %u\n",
                        bytes.size() / 1024, end->movieVerdict);
            assert(bytes.size() < 400 * 1024 && end->movieVerdict == 1);
            assert(end->memory[0x2000 + 2999] == static_cast<uint8_t>(2999 * 7) && end->memory[0x3000 + 77] == 77);
            // One stroke's value changed in the file: the replay says so.
            mv::Movie tampered = m;
            tampered.resets[10].machine[6] ^= 0x55;
            assert(replay(mv::serialize(tampered), m.endCycle + 5000)->movieVerdict == 2);
            // And one stroke dropped.
            mv::Movie fewer = m;
            fewer.resets.erase(fewer.resets.begin() + 20);
            assert(replay(mv::serialize(fewer), m.endCycle + 5000)->movieVerdict == 2);
        }
        // Edits on a cycle where the machine also changed otherwise, or where a
        // key came between them and the CPU: a snapshot, which can say the order.
        {
            auto emu = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
            startProgram(*emu);
            std::string err;
            assert(emu->startInputMovieRecording(err));
            emu->runCyclesSync(20000);
            emu->writeMemory(0x0500, 0x11);
            emu->queueKey('Q');
            emu->deliverQueuedKeys();                 // between the edit and the next cycle
            emu->runCyclesSync(20000);
            emu->writeMemory(0x0501, 0x22);           // an edit alone
            emu->runCyclesSync(20000);
            std::vector<uint8_t> bytes;
            assert(emu->stopInputMovie(&bytes));
            mv::Movie m;
            assert(mv::parse(bytes.data(), bytes.size(), m, err) && m.resets.size() == 2);
            assert(!mv::isEdits(m.resets[0].machine) && mv::isEdits(m.resets[1].machine));
            const auto end = replay(bytes, m.endCycle + 5000);
            assert(end->movieVerdict == 1 && end->memory[0x0500] == 0x11 && end->memory[0x0501] == 0x22);
            std::printf("[6d4] an edit with a key on its heels is a snapshot; alone, %zu bytes\n",
                        m.resets[1].machine.size());
        }
    }

    // ---- 6e: a machine with a clock ----------------------------------------------------
    // The A1-IO RTC read the HOST's clock: a movie replayed another day, or in
    // another time zone, read another time. The movie now carries the clock's
    // reading at its start and both ends pin the card to it.
    {
        auto recOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& rec = *recOwned;
        rec.setCardEnabled(pom1::CardId::A1IoRtc, true);
        startProgram(rec);
        std::string err;
        assert(rec.startInputMovieRecording(err));
        rec.runCyclesSync(50000);
        std::vector<uint8_t> bytes;
        assert(rec.stopInputMovie(&bytes));
        mv::Movie m;
        assert(mv::parse(bytes.data(), bytes.size(), m, err));
        assert(m.clockStart != 0 && "the movie carries the clock it started on");

        auto bare = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        startProgram(*bare);
        assert(bare->startInputMovieRecording(err));
        std::vector<uint8_t> noClock;
        assert(bare->stopInputMovie(&noClock) && mv::parse(noClock.data(), noClock.size(), m, err));
        assert(m.clockStart == 0 && "no RTC, no clock");
        std::printf("[6e] a movie of an RTC machine carries its clock\n");
    }

    // ---- 7: a movie on a GEN2 machine (the --movie-frames fixture) --------------------
    std::vector<uint8_t> gen2Movie;
    {
        auto detOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& det = *detOwned;
        det.setCardEnabled(pom1::CardId::Gen2, true);
        startProgram(det);
        std::string err;
        assert(det.startInputMovieRecording(err));
        det.runCyclesSync(40000);
        det.queueKey('G');
        det.deliverQueuedKeys();
        det.runCyclesSync(60000);
        assert(det.stopInputMovie(&gen2Movie));
        assert(snap(det).gen2Enabled);
        auto replayOwned = std::make_unique<EmulationController>(nullptr, false, nullptr, Mode::Deterministic);
        EmulationController& replay = *replayOwned;
        assert(replay.playInputMovie(gen2Movie, err));
        replay.runCyclesSync(110000);
        const Status s = snap(replay);
        std::printf("[7] GEN2 machine movie: verdict %u, card %s\n", s.movieVerdict,
                    s.gen2Enabled ? "plugged" : "MISSING");
        assert(s.movieVerdict == 1 && s.gen2Enabled && "the snapshot brings the card back");
    }

    if (!fixtures.empty()) {
        const auto write = [&fixtures](const char* name, const std::vector<uint8_t>& bytes) {
            const std::string path = fixtures + "/" + name;
            FILE* f = pom1::fopenUtf8(path, "wb");
            assert(f && "fixture directory must exist");
            const std::size_t written = std::fwrite(bytes.data(), 1, bytes.size(), f);
            std::fclose(f);
            assert(written == bytes.size());
        };
        mv::Movie tampered;
        std::string e;
        assert(mv::parse(rerecorded.data(), rerecorded.size(), tampered, e));
        tampered.endHash ^= 1;
        write("rerecorded.p1m", rerecorded);
        write("tampered.p1m", mv::serialize(tampered));
        write("gen2.p1m", gen2Movie);
        std::printf("fixtures written to %s\n", fixtures.c_str());
    }

    std::printf("input_movie_smoke: OK\n");
    return 0;
}
