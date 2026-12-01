// measured_cpu_rate_test.cpp -- pin EmulationController::getMeasuredCpuHz().
//
// The status bar used to display `executionSpeed * 60`, which is the TARGET the
// pacer aims for, not what the host delivered: a machine running at half speed
// read exactly like one running on time, and MAX speed showed no number at all.
//
// The measurement's one subtle requirement is WHERE the wall-clock is charged.
// runEmulationSlice returns early whenever the cycle budget isn't full yet --
// the normal case at x1, where the host is orders of magnitude faster than an
// Apple-1 and the loop spends most of its time asleep. Accumulating elapsed
// time only in the slices that actually ran the CPU would measure the bursts
// and report tens of MHz as the sustained rate. This test would catch that:
// x1 must read ~1 MHz, not ~50.
//
// The bands are deliberately loose -- this is a wall-clock measurement on a
// possibly-loaded machine. They only have to separate "measured" from "target"
// and from the burst-rate bug, both of which are an order of magnitude away.

#include "TMS9918.h"      // IWYU pragma: keep
#include "WiFiModem.h"    // IWYU pragma: keep
#include "TerminalCard.h" // IWYU pragma: keep
#include "A1IO_RTC.h"     // IWYU pragma: keep
#include "PR40Printer.h"  // IWYU pragma: keep
#include "AudioService.h"
#include "CpuClock.h"
#include "EmulationController.h"
#include "EmulationSnapshot.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>
#include <chrono>
#include <memory>
#include <cstdio>
#include <thread>

namespace {

// An audio service that IS available and drains its sources in real time, as
// the OS callback would -- with no device. Without a consumer the live-audio
// queue only ever fills, which is not the situation being tested.
class PumpedAudio final : public pom1::IAudioService
{
public:
    ~PumpedAudio() override { stop(); }
    void addSource(AudioSource* s) override { std::lock_guard<std::mutex> l(m_); sources_.push_back(s); }
    void removeSource(AudioSource* s) override
    {
        std::lock_guard<std::mutex> l(m_);
        sources_.erase(std::remove(sources_.begin(), sources_.end(), s), sources_.end());
    }
    bool isAvailable() const override { return true; }
    uint32_t getActualSampleRate() const override { return 44100; }
    void mixSources(float* out, int frames) override
    {
        std::lock_guard<std::mutex> l(m_);
        for (AudioSource* s : sources_) {
            s->fillAudioBuffer(out, frames);
            for (int i = 0; i < frames; ++i)
                if (out[i] > 0.01f || out[i] < -0.01f) audible_.fetch_add(1);
        }
        if (!sources_.empty()) pulled_.fetch_add(static_cast<uint64_t>(frames));
    }
    void copyRealtimeDiagnostics(pom1::RealtimeDiagnostics& out) const override { out = {}; }

    void start()
    {
        running_.store(true);
        pump_ = std::thread([this] {
            float buf[512];
            auto last = std::chrono::steady_clock::now();
            double owed = 0.0;
            while (running_.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                const auto now = std::chrono::steady_clock::now();
                owed += std::chrono::duration<double>(now - last).count() * 44100.0;
                last = now;
                while (owed >= 1.0) {
                    const int n = owed > 512.0 ? 512 : static_cast<int>(owed);
                    mixSources(buf, n);
                    owed -= n;
                }
            }
        });
    }
    void stop()
    {
        running_.store(false);
        if (pump_.joinable()) pump_.join();
    }
    uint64_t framesPulled() const { return pulled_.load(); }
    uint64_t framesAudible() const { return audible_.load(); }

private:
    std::mutex m_;
    std::vector<AudioSource*> sources_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> pulled_{0};
    std::atomic<uint64_t> audible_{0};
    std::thread pump_;
};

double measureFor(EmulationController& emu, int cyclesPerFrame, double seconds)
{
    emu.setExecutionSpeedCyclesPerFrame(cyclesPerFrame);
    emu.startCpu();
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    return emu.getMeasuredCpuHz();
}

} // namespace

int main()
{
    // The controller starts its emulation thread from the constructor and runs
    // immediately. No ROM is loaded: memory is zeros, so the 6502 executes BRK
    // forever -- which is fine, cycles are cycles. The measurement is about the
    // PACE, not about what is being executed.
    EmulationController emu(nullptr);

    // ---- x1: the pacer holds the CPU at the Apple-1's real clock ------------
    const double target1x = pom1CyclesPerSecond(POM1_CPU_CYCLES_PER_FRAME_1X_60HZ);   // 1 022 727 Hz
    const double hz1x = measureFor(emu, POM1_CPU_CYCLES_PER_FRAME_1X_60HZ, 1.5);
    std::printf("  x1  : target %.0f Hz, measured %.0f Hz\n", target1x, hz1x);
    if (hz1x <= 0.0) {
        std::fprintf(stderr, "  → no measurement at all (0 Hz) while the CPU was running\n");
        return 1;
    }
    if (hz1x > target1x * 1.5) {
        std::fprintf(stderr,
                     "  → x1 measured %.0f Hz, far above the %.0f Hz target. The window is "
                     "charging only the slices that ran the CPU, so it is reporting the "
                     "burst rate as the sustained one.\n", hz1x, target1x);
        return 1;
    }
    if (hz1x < target1x * 0.2) {
        std::fprintf(stderr,
                     "  → x1 measured %.0f Hz, less than a fifth of the %.0f Hz target. "
                     "Either the host is heavily loaded or cycles are being dropped from "
                     "the accumulator.\n", hz1x, target1x);
        return 1;
    }

    // ---- MAX: no pacing, so the reading must follow the host ----------------
    // This is the case the status bar could not express at all before (it just
    // said "Max"), and the one where the measurement is the only real number.
    const double hzMax = measureFor(emu, 1000000, 1.5);
    std::printf("  Max : measured %.2f MHz\n", hzMax / 1e6);
    if (hzMax <= target1x * 1.5) {
        std::fprintf(stderr,
                     "  → MAX speed measured %.0f Hz, no faster than x1. The reading is not "
                     "following the speed selector.\n", hzMax);
        return 1;
    }

    // ---- Live topology changes: no UI frame and no visible CPU pause --------
    // Alternate two mutually-exclusive cards while the emulation thread runs
    // at MAX. The controller quiesces the core inside its critical section,
    // then restores the prior run state. Each call must publish only the
    // completed topology: never both cards, never neither, and never a stopped
    // CPU snapshot.
    pom1::CardConfigurationRequest sidConfig;
    sidConfig.cards.add(pom1::CardId::Sid);
    pom1::CardConfigurationRequest jukeConfig;
    jukeConfig.cards.add(pom1::CardId::JukeBox);
    for (int i = 0; i < 32; ++i) {
        const bool wantSid = (i & 1) == 0;
        const pom1::CardConfigurationResult result =
            emu.applyCardConfiguration(wantSid ? sidConfig : jukeConfig);
        if (!result) {
            std::fprintf(stderr, "  → live card transaction %d failed: %s\n",
                         i, result.message.c_str());
            return 1;
        }
        EmulationSnapshot snapshot;
        emu.copySnapshot(snapshot);
        if (!snapshot.cpuRunning || snapshot.sidEnabled != wantSid ||
            snapshot.jukeBoxEnabled == wantSid) {
            std::fprintf(stderr,
                         "  → incoherent snapshot after live transaction %d "
                         "(running=%d sid=%d juke=%d)\n",
                         i, snapshot.cpuRunning, snapshot.sidEnabled,
                         snapshot.jukeBoxEnabled);
            return 1;
        }
    }
    pom1::CardConfigurationRequest noCards;
    if (!emu.applyCardConfiguration(noCards)) {
        std::fprintf(stderr, "  → failed to detach live topology after stress\n");
        return 1;
    }

    // ---- Cold machine transaction: reset + topology, still one facade call --
    pom1::CardConfigurationRequest coldSidConfig;
    coldSidConfig.cards.add(pom1::CardId::Sid);
    coldSidConfig.coldReset = true;
    coldSidConfig.animateBoot = false;
    coldSidConfig.systemRomProfile =
        pom1::CardConfigurationRequest::SystemRomProfile::MonitorOnly;
    coldSidConfig.presetRamKB = 8;
    coldSidConfig.siliconStrict = true;
    coldSidConfig.outOfRangeStrict = true;
    coldSidConfig.vramNoiseOnReset = false;
    coldSidConfig.systemRamNoiseOnReset = false;
    coldSidConfig.cpuDecimalBugNMOS = true;
    coldSidConfig.dramRefresh = true;
    coldSidConfig.gen2RandomPowerOn = false;
    if (!emu.applyCardConfiguration(coldSidConfig)) {
        std::fprintf(stderr, "  → cold machine transaction failed\n");
        return 1;
    }
    EmulationSnapshot coldSnapshot;
    emu.copySnapshot(coldSnapshot);
    if (!coldSnapshot.cpuRunning || !coldSnapshot.sidEnabled ||
        coldSnapshot.memory.size() != 65536 || coldSnapshot.memory[0xFF00] == 0) {
        std::fprintf(stderr,
                     "  → incoherent cold transaction "
                     "(running=%d sid=%d memory=%zu monitor=%02X)\n",
                     coldSnapshot.cpuRunning, coldSnapshot.sidEnabled,
                     coldSnapshot.memory.size(),
                     coldSnapshot.memory.size() == 65536
                         ? coldSnapshot.memory[0xFF00] : 0);
        return 1;
    }
    if (emu.getPresetRamKB() != 8 ||
        !emu.isSiliconStrictMode() || !emu.isOutOfRangeStrictMode() ||
        !emu.isCpuDecimalBugNMOS() || !emu.isDramRefreshEnabled() ||
        emu.isVramNoiseOnReset() || emu.isSystemRamNoiseOnReset() ||
        emu.isGen2RandomPowerOn()) {
        std::fprintf(stderr,
                     "  → cold transaction did not apply its machine settings\n");
        return 1;
    }

    // ---- Stopped CPU reads as stopped --------------------------------------
    // A stale rate left behind by the last running window would make a paused
    // machine look busy, and the status bar suppresses its "(real ...)" warning
    // on the strength of this being 0.
    emu.stopCpu();
    pom1::CardConfigurationRequest pausedSidConfig;
    pausedSidConfig.cards.add(pom1::CardId::Sid);
    if (!emu.applyCardConfiguration(pausedSidConfig)) {
        std::fprintf(stderr, "  → card transaction failed while CPU was stopped\n");
        return 1;
    }
    EmulationSnapshot pausedSnapshot;
    emu.copySnapshot(pausedSnapshot);
    if (pausedSnapshot.cpuRunning || !pausedSnapshot.sidEnabled) {
        std::fprintf(stderr,
                     "  → stopped-state transaction changed run state "
                     "(running=%d sid=%d)\n",
                     pausedSnapshot.cpuRunning, pausedSnapshot.sidEnabled);
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    const double hzStopped = emu.getMeasuredCpuHz();
    std::printf("  Stop: measured %.0f Hz\n", hzStopped);
    if (hzStopped != 0.0) {
        std::fprintf(stderr,
                     "  → a stopped CPU still reports %.0f Hz; the window is not being "
                     "refreshed while parked.\n", hzStopped);
        return 1;
    }

    // ---- x2 stays x2 while the cassette interface is making sound -----------
    // The live-audio queue is filled by CPU cycles and drained by the audio
    // callback in real time. Converted at the CRYSTAL's rate, x2 fills it twice
    // as fast as it drains, the pacing loop's audio-lead brake holds the
    // emulation thread, and the machine falls back to x1 for as long as the ACI
    // output toggles. Converted at the PACED rate (host pacing law, HostPacing.h)
    // the queue grows in real time and the brake never engages.
    {
        PumpedAudio audio;
        EmulationController live(nullptr, /*initializeAudioHardware=*/false, &audio);
        live.setCardEnabled(pom1::CardId::Aci, true);
        live.activateCassetteAudioSource();   // what a frontend does after its card transaction
        // 0300: LDA $C000 / JMP $0300 -- an ACI output edge every 7 cycles.
        live.stopCpu();
        const uint8_t program[] = {0xAD, 0x00, 0xC0, 0x4C, 0x00, 0x03};
        std::vector<std::pair<uint16_t, uint8_t>> writes;
        for (uint16_t i = 0; i < sizeof program; ++i)
            writes.emplace_back(static_cast<uint16_t>(0x0300 + i), program[i]);
        live.writeMemoryBatch(writes);
        live.setExecutionSpeedCyclesPerFrame(POM1_CPU_CYCLES_PER_FRAME_2X_60HZ);
        live.runFromAsync(0x0300);
        audio.start();
        auto snap = std::make_unique<EmulationSnapshot>();
        double maxQueued = 0.0;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));   // let it settle
        live.copySnapshot(*snap);
        const size_t edges0 = snap->cassetteRecordedTransitionCount;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 10; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            live.copySnapshot(*snap);
            if (snap->cassetteQueuedAudioSeconds > maxQueued) maxQueued = snap->cassetteQueuedAudioSeconds;
        }
        // The loop makes one ACI edge every 7 cycles: the edge count is a cycle
        // count nobody can argue with, independent of getMeasuredCpuHz().
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const double realHz = static_cast<double>(snap->cassetteRecordedTransitionCount - edges0) * 7.0 / wall;
        std::printf("  x2 + ACI sound: deepest live-audio queue %.1f ms, %.0f Hz by edge count\n",
                    maxQueued * 1000.0, realHz);
        const double hz2x = live.getMeasuredCpuHz();
        audio.stop();
        live.stopCpu();
        const double target2x = pom1CyclesPerSecond(POM1_CPU_CYCLES_PER_FRAME_2X_60HZ);
        std::printf("  x2 + ACI sound: target %.0f Hz, measured %.0f Hz, %llu frames pulled, %llu audible\n",
                    target2x, hz2x, static_cast<unsigned long long>(audio.framesPulled()),
                    static_cast<unsigned long long>(audio.framesAudible()));
        if (audio.framesPulled() == 0) {
            std::fprintf(stderr, "  → the cassette never registered with the audio service\n");
            return 1;
        }
        // The bound separates x2 from the defect's x1 (0.5 of the target), not
        // from a busy host: a loaded CI runner starves this test's own pump
        // thread and the brake then engages for real -- 0.80 of the target was
        // measured there, on a correct build.
        if (realHz < target2x * 0.65) {
            std::fprintf(stderr,
                         "  → x2 really ran at %.0f Hz with the ACI toggling, well under the "
                         "%.0f Hz target: the audio-lead brake is holding the machine at x1.\n",
                         realHz, target2x);
            return 1;
        }
        // And the status bar must say what the edge count says. It used to
        // charge no time to the brake, and read x2 while the machine ran at x1.
        if (hz2x > realHz * 1.25 || hz2x < realHz * 0.75) {
            std::fprintf(stderr,
                         "  → the measured rate (%.0f Hz) disagrees with the real one "
                         "(%.0f Hz by edge count).\n", hz2x, realHz);
            return 1;
        }
    }

    std::printf("measured_cpu_rate_smoke: OK (x1 %.0f Hz, Max %.2f MHz, "
                "32 live topology swaps, cold reset, paused topology swap, stopped 0 Hz)\n",
                hz1x, hzMax / 1e6);
    return 0;
}
