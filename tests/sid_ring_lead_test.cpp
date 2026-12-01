// sid_ring_lead -- the A1-SID's sample ring over a long listen, simulated: a
// producer clocking the real chip one millisecond at a time, a consumer pulling
// 256-frame callbacks, with the two things a real machine adds -- an audio
// device whose crystal disagrees with the host clock, and an emulation thread
// that is sometimes late. No device, no wall clock.
//
// What it measured BEFORE src/SidRingLead.h (30 s, 44.1 kHz, same scenarios):
//
//   exact clocks, no jitter        ring 220..380 samples
//   exact clocks, 10 ms stalls     465 silent samples played, ring 0..802
//   exact clocks, 30 ms stalls     1351 silent samples played, ring 0..1688
//   device 0.3 % fast              3967 silent samples -- a hole in almost
//                                  every callback, for as long as it plays
//   device 0.3 % slow              ring climbing 130 samples a second, 4332
//                                  after 30 s and on its way to 16384
//
// and what it holds now: nothing silent once the ring is primed, whatever the
// drift and for stalls up to half the lead; a level that settles near the
// target; a long stall heard as ONE gap; and a backlog that is cut back.

#include "CpuClock.h"
#include "SID.h"
#include "SidRingLead.h"

#include <cassert>
#include <cstdio>
#include <vector>

namespace {

constexpr int kRate = 44100;
constexpr int kCallback = 256;
constexpr int kHoleRun = 8;

struct Listen {
    long silentAfterStart = 0;   // silent samples played after sound first started
    int  gaps = 0;               // runs of silent callbacks after sound first started
    size_t maxLevel = 0;
    size_t endLevel = 0;
};

// consumerOffset: the device's clock against the host's (+0.003 = pulls 0.3 %
// faster). Every `stallEveryMs` the producer is `stallMs` late and then hands
// over the whole backlog at once. `burstAtMs` adds one such stall of `burstMs`.
// Ten seconds of listening per scenario: at 0.3 % of drift that is 30 ms of
// slip, half the 60 ms lead, so a ring that did not steer would visibly empty
// or fill. It was thirty — 16 s of wall clock, the slowest test of the suite,
// and eight minutes under ThreadSanitizer, past its timeout.
constexpr double kListenSeconds = 10.0;

Listen listen(double seconds, double consumerOffset, int stallEveryMs, int stallMs,
              long burstAtMs = -1, int burstMs = 0)
{
    pom1::SID sid(kRate);
    sid.writeRegister(24, 0x0F);
    sid.writeRegister(1, 0x1C);
    sid.writeRegister(5, 0x00);
    sid.writeRegister(6, 0xF0);
    sid.writeRegister(4, 0x21);   // a sustained sawtooth: never an exact zero for long

    std::vector<float> buf(kCallback);
    Listen r;
    const double cyclesPerMs = POM1_CPU_CLOCK_HZ / 1000.0;
    const double callbackMs = kCallback * 1000.0 / (kRate * (1.0 + consumerOffset));
    double owed = 0.0, carry = 0.0, nextCallback = callbackMs;
    bool started = false, inGap = false;
    const long totalMs = static_cast<long>(seconds * 1000.0);
    for (long ms = 0; ms < totalMs; ++ms) {
        owed += cyclesPerMs;
        const bool stalled = (stallMs > 0 && (ms % stallEveryMs) < stallMs) ||
                             (burstAtMs >= 0 && ms >= burstAtMs && ms < burstAtMs + burstMs);
        if (!stalled) {
            carry += owed;
            owed = 0.0;
            const int c = static_cast<int>(carry);
            carry -= c;
            sid.advanceCycles(c);
        }
        while (nextCallback <= static_cast<double>(ms + 1)) {
            const size_t level = sid.queuedSamples();
            if (level > r.maxLevel) r.maxLevel = level;
            sid.fillAudioBuffer(buf.data(), kCallback);
            // A hole is a RUN of exact zeros: the waveform itself crosses zero
            // on single samples, an empty or unprimed ring reads zero for good.
            int silent = 0, run = 0;
            for (float v : buf) {
                run = (v == 0.0f) ? run + 1 : 0;
                if (run == kHoleRun) silent += kHoleRun;
                else if (run > kHoleRun) ++silent;
            }
            if (silent < kCallback) started = true;
            if (started) {
                r.silentAfterStart += silent;
                const bool gap = silent > kCallback / 2;
                if (gap && !inGap) ++r.gaps;
                inGap = gap;
            }
            nextCallback += callbackMs;
        }
    }
    r.endLevel = sid.queuedSamples();
    return r;
}

void report(const char* name, const Listen& r)
{
    std::printf("  %-34s %6ld silent after start, %d gap(s), ring peaks %zu, ends %zu\n",
                name, r.silentAfterStart, r.gaps, r.maxLevel, r.endLevel);
}

}  // namespace

int main()
{
    using namespace pom1::sidlead;
    const size_t target = targetSamples(kRate);
    const size_t snap = static_cast<size_t>(kSnapLeads * static_cast<double>(target));

    // ── the rules, pure ───────────────────────────────────────────────────
    static_assert(targetSamples(44100) == 2646, "60 ms at 44.1 kHz");
    static_assert(renderCorrection(2646.0, 2646) == 1.0, "on target: no correction");
    static_assert(renderCorrection(0.0, 2646) == 1.0 + kMaxCorrection, "empty: render more");
    static_assert(renderCorrection(1e9, 2646) == 1.0 - kMaxCorrection, "overfull: render less");
    static_assert(!primed(false, 2645, 2646) && primed(false, 2646, 2646), "PRIME at the target");
    static_assert(primed(true, 1, 2646) && !primed(true, 0, 2646), "primed until it runs dry");
    static_assert(samplesToSkip(3 * 2646, 2646) == 0, "within the bound");
    static_assert(samplesToSkip(3 * 2646 + 1, 2646) == 2 * 2646 + 1, "past it: back to one lead");
    volatile double level = 2646.0;   // and at run time, for the coverage tool
    assert(renderCorrection(level, 2646) == 1.0);
    level = 2646.0 * (1.0 - kFullCorrectionAt / 2.0);
    assert(renderCorrection(level, 2646) > 1.0 && renderCorrection(level, 2646) < 1.0 + kMaxCorrection);
    volatile size_t deep = 3 * 2646 + 1;
    assert(samplesToSkip(deep, 2646) == 2 * 2646 + 1);
    volatile bool was = false;
    assert(!primed(was, 100, 2646));

    // ── kListenSeconds of listening ─────────────────────────────────────────────────────
    const Listen steady = listen(kListenSeconds, 0.0, 500, 0);
    const Listen stall10 = listen(kListenSeconds, 0.0, 500, 10);
    const Listen stall30 = listen(kListenSeconds, 0.0, 500, 30);
    const Listen fast = listen(kListenSeconds, 0.003, 500, 0);
    const Listen slow = listen(kListenSeconds, -0.003, 500, 0);
    const Listen slowStall = listen(kListenSeconds, -0.003, 500, 10);
    report("exact clocks, no jitter", steady);
    report("exact clocks, 10 ms stalls", stall10);
    report("exact clocks, 30 ms stalls", stall30);
    report("device 0.3 % fast", fast);
    report("device 0.3 % slow", slow);
    report("device 0.3 % slow, 10 ms stalls", slowStall);

    // PRIME + the lead: once it plays, a stall of up to half the lead is not heard.
    for (const Listen* r : {&steady, &stall10, &stall30, &fast, &slow, &slowStall}) {
        assert(r->silentAfterStart == 0);
        assert(r->gaps == 0);
        assert(r->maxLevel <= snap + kCallback);
    }
    // STEER: two crystals 0.3 % apart settle near the target, either way.
    assert(fast.endLevel > target / 2 && fast.endLevel < target + target / 2);
    assert(slow.endLevel > target / 2 && slow.endLevel < target + target / 2);
    assert(steady.endLevel > target / 2 && steady.endLevel < target + target / 2);

    // ── a stall longer than the lead, then the backlog in one burst ───────
    // ONE gap (the ring primes again instead of stuttering), and the 400 ms
    // that arrive at once do not become 400 ms of latency.
    const Listen burst = listen(10.0, 0.0, 500, 0, /*burstAtMs=*/4000, /*burstMs=*/400);
    report("one 400 ms stall", burst);
    assert(burst.gaps == 1);
    assert(burst.endLevel < target + target / 2);

    std::puts("sid_ring_lead: OK");
    return 0;
}
