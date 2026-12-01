// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud

#include "SID.h"
#include "HostPacing.h"
#include "SidRingLead.h"
#include "Logger.h"
#include "SnapshotIO.h"

// Pull in the vendored libresidfp upstream class. The libresidfp include
// directory (PUBLIC on the libresidfp_static target) puts its own SID.h
// on the include path under the same name as ours; we go through the
// residfp aggregate header to disambiguate.
// /W0 for the vendored headers: `WaveformGenerator.h` shadows a class member
// with a constructor parameter (C4458), which is upstream's business, not ours.
// Same bracket as AudioDevice.cpp puts around stb_vorbis and miniaudio.
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "residfp/residfp_defs.h"
// The libresidfp upstream SID.h lives under the libresidfp_static target's
// PUBLIC include dir (third_party/libresidfp/src). Including it here by
// quoted name would re-include this file (same basename); use the relative
// path to disambiguate.
#include "third_party/libresidfp/src/SID.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cstring>

namespace pom1 {

namespace {
constexpr double kCpuClockHz = static_cast<double>(POM1_CPU_CLOCK_HZ);

reSIDfp::ChipModel toUpstream(SID::ChipModel m)
{
    return (m == SID::ChipModel::MOS6581) ? reSIDfp::MOS6581 : reSIDfp::CSG8580;
}
} // namespace

SID::SID(int outputSampleRate)
    : outputRate(outputSampleRate)
{
    rebuildChip(currentModel.load(std::memory_order_relaxed));
    pom1::log().debug("SID",
        std::string("libresidfp engine initialised (MOS6581 @ ") +
        std::to_string(outputRate) + " Hz)");
}

SID::~SID() = default;

void SID::rebuildChip(ChipModel m)
{
    // Caller must hold chipMutex (or guarantee no concurrent access — true
    // during construction). libresidfp's setChipModel can throw SIDError
    // if a filter model fails to initialise; we let it propagate (it would
    // indicate a corrupt vendored data table, i.e. a build problem).
    chip = std::make_unique<reSIDfp::SID>();
    chip->setChipModel(toUpstream(m));
    chip->setSamplingParameters(kCpuClockHz, reSIDfp::DECIMATE, renderRateLocked());
    chip->reset();
    currentModel.store(m, std::memory_order_relaxed);
}

double SID::renderRateLocked() const
{
    // The decimator needs a rate well under the chip clock: below about a
    // third of x1 the paced rate would exceed it, so it is capped and the ring
    // simply runs dry between samples, as it always did in slow motion.
    constexpr uint32_t kMaxRenderRate = 192000;
    const uint32_t paced = pom1::pacedRenderRate(static_cast<uint32_t>(outputRate), hostPacing_);
    // STEER (SidRingLead.h): a fraction of a percent towards the target lead.
    return static_cast<double>(paced < kMaxRenderRate ? paced : kMaxRenderRate) * leadCorrection_;
}

void SID::setHostPacing(double k)
{
    if (k == hostPacing_) return;   // hostPacing_ is written here only, on this thread
    flushPendingCycles();           // what was clocked so far belongs to the old pace
    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    hostPacing_ = k;
    chip->setSamplingParameters(kCpuClockHz, reSIDfp::DECIMATE, renderRateLocked());
}

void SID::resetChip()
{
    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    chip->reset();
    shadowRegs.fill(0);
}

void SID::reset()
{
    resetChip();
    // Drain the ring so a leftover tail of samples from the previous
    // program doesn't bleed into the next one. `ringTail` is owned by the
    // audio-callback consumer in SPSC, so this store is ONLY race-free
    // when the SID is not currently registered in AudioDevice::sources —
    // i.e. after `removeSource()` in setSIDEnabled(false), or before
    // `addSource()` on first enable. For hardReset paths where the SID
    // stays wired to the mixer, callers must use `resetChip()` instead
    // (the ring will drain naturally through the audio callback).
    const size_t h = ringHead.load(std::memory_order_relaxed);
    ringTail.store(h, std::memory_order_release);
}

void SID::writeRegister(uint8_t reg, uint8_t value)
{
    if (reg >= kNumRegisters) return;
    // Land the write at the RIGHT cycle. Everything the CPU has executed since
    // the last flush must reach the chip BEFORE this new register value, or a
    // note-on is heard up to kCatchUpCycles early — the one place where the
    // catch-up accumulator would be observable if it were not flushed here.
    flushPendingCycles();
    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    shadowRegs[reg] = value;
    chip->write(reg, value);
}

uint8_t SID::readRegister(uint8_t reg)
{
    if (reg >= kNumRegisters) return 0;
    // Same reasoning as writeRegister: OSC3/ENV3 read back the chip's state at
    // the current cycle, so the chip has to BE at the current cycle first.
    flushPendingCycles();
    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    return chip->read(reg);
}

void SID::advanceCycles(int cycles)
{
    if (cycles <= 0) return;

    // Called once per 6502 instruction — see kCatchUpCycles in SID.h for why
    // this accumulates instead of clocking the chip straight away.
    pendingCycles += cycles;
    if (pendingCycles < kCatchUpCycles) return;
    flushPendingCycles();
}

void SID::flushPendingCycles()
{
    const int cycles = pendingCycles;
    pendingCycles = 0;
    if (cycles <= 0) return;

    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    clockChipLocked(cycles);

    // STEER. The level is low-passed first: it saw-tooths by one callback's
    // worth, and that must not rebuild the resampler.
    const size_t target = pom1::sidlead::targetSamples(static_cast<uint32_t>(outputRate));
    levelSmoothed_ += (static_cast<double>(queuedSamples()) - levelSmoothed_) * (1.0 / 256.0);
    const double wanted = pom1::sidlead::renderCorrection(levelSmoothed_, target);
    if (wanted != leadCorrection_) {
        leadCorrection_ = wanted;
        chip->setSamplingParameters(kCpuClockHz, reSIDfp::DECIMATE, renderRateLocked());
    }
}

void SID::clockChipLocked(int cycles)
{
    short staging[kStagingShorts];
    int remaining = cycles;
    while (remaining > 0) {
        const int batch = std::min(remaining, kMaxCyclesPerBatch);
        const int produced = chip->clock(static_cast<unsigned int>(batch), staging);
        remaining -= batch;

        // A replay (Step Back) clocks the chip so its state follows the
        // machine, but what it renders was already heard once.
        if (discardOutput_) continue;
        for (int i = 0; i < produced; ++i) {
            const float sample = static_cast<float>(staging[i]) * (1.0f / 32768.0f);

            const size_t head = ringHead.load(std::memory_order_relaxed);
            const size_t next = (head + 1) % kRingCapacity;

            // Ring full: drop the newest sample. The producer must NEVER write
            // ringTail — it is consumer-owned in this SPSC ring. Advancing it
            // here raced fillAudioBuffer's own ringTail store and could skip or
            // corrupt samples. Overflow only happens if the audio callback
            // stalls, so dropping one fresh sample is inaudible.
            if (next == ringTail.load(std::memory_order_acquire)) {
#if POM1_REALTIME_DIAGNOSTICS
                ringOverflows.fetch_add(1, std::memory_order_relaxed);
#endif
                continue;
            }

            ringBuf[head] = sample;
            ringHead.store(next, std::memory_order_release);
        }
    }
}

void SID::fillAudioBuffer(float* output, int frameCount)
{
    if (!output || frameCount <= 0) return;

    // PRIME and BOUND (SidRingLead.h). Consumer-owned state, audio thread only;
    // the tail is this side's to move.
    const size_t target = pom1::sidlead::targetSamples(static_cast<uint32_t>(outputRate));
    size_t level = queuedSamples();
    if (const size_t skip = pom1::sidlead::samplesToSkip(level, target)) {
        ringTail.store((ringTail.load(std::memory_order_relaxed) + skip) % kRingCapacity,
                       std::memory_order_release);
        level -= skip;
    }
    consumerPrimed_ = pom1::sidlead::primed(consumerPrimed_, level, target);

    for (int i = 0; i < frameCount; ++i) {
        const size_t tail = ringTail.load(std::memory_order_relaxed);
        if (!consumerPrimed_ || tail == ringHead.load(std::memory_order_acquire)) {
            output[i] = 0.0f;
            consumerPrimed_ = false;   // ran dry mid-buffer: prime again
#if POM1_REALTIME_DIAGNOSTICS
            ringUnderruns.fetch_add(1, std::memory_order_relaxed);
#endif
        } else {
            output[i] = ringBuf[tail];
            ringTail.store((tail + 1) % kRingCapacity, std::memory_order_release);
        }
    }
}

void SID::copyRealtimeDiagnostics(RealtimeDiagnostics& out) const
{
#if POM1_REALTIME_DIAGNOSTICS
    out.sidUnderruns = ringUnderruns.load(std::memory_order_relaxed);
    out.sidOverflows = ringOverflows.load(std::memory_order_relaxed);
#else
    (void)out;
#endif
}

void SID::setChipModel(ChipModel m)
{
    if (m == currentModel.load(std::memory_order_relaxed)) return;
    // Clock the outgoing chip up to date before it is destroyed: those cycles
    // belong to the 6581 the program was playing, not to the 8580 replacing it.
    flushPendingCycles();
    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    rebuildChip(m);
    // Restore last-written register state so a music program in flight
    // doesn't go silent on chip swap.
    for (uint8_t r = 0; r < kNumRegisters; ++r) {
        chip->write(r, shadowRegs[r]);
    }
    pom1::log().info("SID", std::string("chip model -> ") +
                     (m == ChipModel::MOS6581 ? "MOS6581" : "CSG8580"));
}

void SID::copySnapshot(Snapshot& out) const
{
    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    out.regs = shadowRegs;
    out.chipModel = currentModel.load(std::memory_order_relaxed);
}

void SID::serialize(SnapshotWriter& w) const
{
    std::lock_guard<decltype(chipMutex)> lock(chipMutex);
    w.writeU8(static_cast<uint8_t>(currentModel.load(std::memory_order_relaxed)));
    w.writeBytes(shadowRegs.data(), shadowRegs.size());
}

void SID::deserialize(SnapshotReader& r)
{
    const uint8_t model = r.readU8();
    std::array<uint8_t, kNumRegisters> regs{};
    r.readBytes(regs.data(), regs.size());
    // Apply outside the chipMutex by going through the public setters —
    // setChipModel rebuilds the libresidfp filter chain (taking chipMutex
    // internally) and writeRegister re-pokes each register so the engine
    // restarts in a consistent functional state.
    // Clamp to a known-good default on a corrupt snapshot byte (ChipModel is
    // 0..1), mirroring IECCard/Drive1541::deserialize.
    setChipModel(model <= 1 ? static_cast<ChipModel>(model) : ChipModel::MOS6581);
    for (uint8_t i = 0; i < kNumRegisters; ++i) {
        writeRegister(i, regs[i]);
    }
}

} // namespace pom1
