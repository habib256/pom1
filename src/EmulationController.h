#ifndef EMULATIONCONTROLLER_H
#define EMULATIONCONTROLLER_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "CpuClock.h"
#include "InputMovie.h"
#include "MachineCoordinator.h"
#include "Gen2VideoScanner.h"
#include "LockOrder.h"
#include "POM1Build.h"
#if !POM1_IS_WASM
#include <chrono>
#include <thread>
#endif

#include "EmulationSnapshot.h"
#include "KeyboardController.h"
#include "M6502.h"
#include "Memory.h"
#include "TerminalTiming.h"
#include "RewindBuffer.h"
#include "SnapshotPublisher.h"
#include "TapeExport.h"
// The core controller depends on the display ABSTRACTION, never on
// Screen_ImGui — including the latter pulled imgui.h into every consumer of
// this header and made the emulation core depend on the UI toolkit, which the
// rest of the architecture is careful not to do. Likewise the drop-diagnostics
// POD instead of the whole TMS9918 chip model.
#include "DisplayDevice.h"
#include "Tms9918Diagnostics.h"
#include "RealtimeDiagnostics.h"
namespace pom1::debug { struct Command; struct State; struct Report; }
namespace pom1 { class DebugCoordinator; class MovieCoordinator; }
#if POM1_REALTIME_DIAGNOSTICS
#include <chrono>
#endif

// Mutex ordering: stateMutex > keyboard's internal keyMutex > publisher's
// internal snapshotMutex. publisher.publish() is invoked while holding
// stateMutex; it then takes snapshotMutex internally. keyboard.drainTo() is
// also invoked under stateMutex; KeyboardController takes its own keyMutex
// via swap-out before calling setKeyPressed() with keyMutex released.
// Never acquire stateMutex while holding a nested mutex, or the emulation
// thread can deadlock.

/// std::mutex wrapper that exposes a waiter count. In MAX speed the
/// emulation thread reacquires stateMutex within nanoseconds of releasing
/// it; most schedulers then re-grant it to the same thread even when the
/// UI thread has been waiting. `waiters > 0` signals "someone else is
/// trying to get in" — the emulation loop checks this after each slice
/// and yields when true, so the UI can make progress on stateMutex-heavy
/// frames. Acts like std::mutex otherwise: BasicLockable, usable with
/// std::lock_guard<PriorityMutex>.
namespace pom1 { class IAudioService; }   // AudioService.h — the audio seam

class PriorityMutex {
public:
    void lock() {
#if POM1_REALTIME_DIAGNOSTICS
        const auto waitStart = std::chrono::steady_clock::now();
#endif
#if POM1_LOCK_ORDER_CHECKS
        // stateMutex is the OUTERMOST lock — see LockOrder.h. Reaching for it
        // while already holding keyMutex or snapshotMutex is precisely the
        // inversion the comment above warns about, and precisely what the
        // comment could not prevent.
        pom1::lockorder::willAcquire(pom1::LockRank::State);
#endif
        waiters_.fetch_add(1, std::memory_order_relaxed);
        mtx_.lock();
#if POM1_REALTIME_DIAGNOSTICS
        const auto acquired = std::chrono::steady_clock::now();
        pom1::updateAtomicMaximum(maxWaitNs_, static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(acquired - waitStart).count()));
        acquisitions_.fetch_add(1, std::memory_order_relaxed);
        acquiredAt_ = acquired;
#endif
        waiters_.fetch_sub(1, std::memory_order_relaxed);
#if POM1_LOCK_ORDER_CHECKS
        pom1::lockorder::didAcquire(pom1::LockRank::State);
#endif
    }
    void unlock() {
#if POM1_REALTIME_DIAGNOSTICS
        pom1::updateAtomicMaximum(maxHoldNs_, static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - acquiredAt_).count()));
#endif
#if POM1_LOCK_ORDER_CHECKS
        pom1::lockorder::willRelease(pom1::LockRank::State);
#endif
        mtx_.unlock();
    }
    bool hasWaiters() const {
        return waiters_.load(std::memory_order_relaxed) > 0;
    }
    /// Step aside for a queued waiter — the emulation thread calls this right
    /// after releasing the mutex in MAX speed. A bare `std::this_thread::yield()`
    /// stood here and does NOTHING on an idle multi-core host: the waiter is not
    /// runnable-and-competing for our CPU, it is BLOCKED in `futex_wait`, so
    /// yielding a core that is already free changes no scheduling decision, and
    /// glibc's `std::mutex` is not FIFO — we re-take it through the uncontended
    /// atomic fast path before the kernel has woken anyone. That starved the
    /// waiter for tens of SECONDS on Linux (`measured_cpu_rate_smoke` blew a 30 s
    /// budget while max HOLD stayed in the microseconds: nobody held the lock too
    /// long, the waiter was never let in). Sleeping is the point — it puts this
    /// thread OFF the mutex long enough for a woken waiter to win. Measured over
    /// `concurrent_frontends_smoke`'s topology swaps: 1/27/5 before, 22/60/46/23/35
    /// after. Only entered when someone is queued, so uncontended MAX pays nothing.
#if !POM1_IS_WASM
    void yieldToWaiters() {
        for (int round = 0; round < kBackoffRounds && hasWaiters(); ++round)
            std::this_thread::sleep_for(std::chrono::microseconds(kBackoffMicros));
    }
#endif
    void copyRealtimeDiagnostics(pom1::RealtimeDiagnostics& out) const {
#if POM1_REALTIME_DIAGNOSTICS
        out.stateLockAcquisitions = acquisitions_.load(std::memory_order_relaxed);
        out.maxStateWaitNs = maxWaitNs_.load(std::memory_order_relaxed);
        out.maxStateHoldNs = maxHoldNs_.load(std::memory_order_relaxed);
#else
        (void)out;
#endif
    }
private:
    static constexpr int kBackoffRounds = 64;
    static constexpr int kBackoffMicros = 50;
    std::mutex mtx_;
    std::atomic<int> waiters_{0};
#if POM1_REALTIME_DIAGNOSTICS
    std::atomic<uint64_t> acquisitions_{0};
    std::atomic<uint64_t> maxWaitNs_{0};
    std::atomic<uint64_t> maxHoldNs_{0};
    std::chrono::steady_clock::time_point acquiredAt_{};
#endif
};

class EmulationController
{
public:
    /// How the CPU advances.
    ///   Live          -- the emulation thread runs it against the wall clock:
    ///                    the GUI, `--cmd-port`, an idle headless machine.
    ///   Deterministic -- ONLY the synchronous calls run it (runCyclesSync and
    ///                    its kin); the thread never executes a cycle, whatever
    ///                    a verb asks. A machine built this way reaches the same
    ///                    state after the same calls on any host, at any load:
    ///                    no cycle runs that nobody counted. See runHeadless.
    enum class ExecutionMode { Live, Deterministic };

    /// `audio` is the machine's audio seam: main_imgui.cpp owns the real
    /// AudioDevice and passes it here, so the shipped app's Memory never builds
    /// one. With nothing injected Memory owns a device built from
    /// `initializeAudioHardware`, which defaults to FALSE like Memory's — both
    /// frontends pass it explicitly, so only a test takes the default, and the
    /// suite used to open a real OS sound device 161 times.
    explicit EmulationController(DisplayDevice* screen,
                                 bool initializeAudioHardware = false,
                                 pom1::IAudioService* audio = nullptr,
                                 ExecutionMode mode = ExecutionMode::Live);
    ~EmulationController();

    void copySnapshot(EmulationSnapshot& out) const;
    /// Host audio endpoint. It deliberately bypasses stateMutex: registered
    /// sources publish through lock-free rings and AudioDevice owns their
    /// lifetime fence. Tests disable hardware and drive this synthetically.
    void mixAudio(float* output, int frameCount);
    pom1::RealtimeDiagnostics getRealtimeDiagnostics() const;

    void setExecutionSpeedCyclesPerFrame(int cyclesPerFrame);
    int getExecutionSpeedCyclesPerFrame() const;

    /// Cycles per second the emulated 6502 actually sustained over the last
    /// ~0.5 s, wall-clock. 0 while the CPU is stopped. This is a MEASUREMENT,
    /// not the target of the speed selector — see measuredCpuHz_. Lock-free.
    double getMeasuredCpuHz() const;

    void startCpu();
    void stopCpu();
    void softReset();
    // The authentic Apple-1 red RESET key: a warm reset (RAM preserved) that
    // ALWAYS vectors through the hardware RESET vector to the Woz Monitor
    // ($FF00), regardless of any preferred soft-reset vector a loaded/run
    // program installed. softReset() honours preferredSoftResetVector (so "run
    // on reset" works); the physical red key never did — it always returned to
    // the monitor '\' prompt. This is what the virtual keyboard's RESET uses.
    void warmResetToMonitor();
    // animateBoot=true replays the cosmetic power-on scenario (garbage → black →
    // welcome, ~3 s of NE555-paced blinks). DevBench presets pass false so a
    // compile-and-run reset lands on a cleared screen immediately instead of
    // burning three seconds on the startup theatre.
    void hardReset(bool animateBoot = true);
    void stepCpu(uint64_t count = 1);   // exactly `count` instructions, CPU left stopped
    // Deterministic capture helper: pause the emulation thread, then run the CPU
    // for exactly `cycles` cycles synchronously (no real-time pacing) and publish
    // a snapshot. Lets the headless graphics-regression dump capture a frame at a
    // host-independent point in emulated time. Leaves the CPU stopped.
    void runCyclesSync(uint64_t cycles);

    // Cold-start a resident ROM routine synchronously: set PC=`entry` and run up
    // to `maxCycles` on the calling thread (the async emulation loop is paused),
    // leaving the emulation paused with RAM + zero page intact. Unlike
    // hardReset(), it does NOT clear memory — the routine's own initialisation is
    // what populates zero page. Used by the BASIC tokenizer (Pom1BenchHost) to
    // bring the in-ROM Applesoft interpreter to its `]` prompt (zero page set up)
    // before a compiled program image is loaded + launched.
    void runFromSync(uint16_t entry, uint64_t maxCycles);

    // Resume the LIVE (async) emulation at `entry`: set PC=`entry` and start the
    // emulation thread running there, RAM/zero-page left intact (no reset). The
    // counterpart of runFromSync for handing control to a resident ROM routine that
    // should keep running interactively — e.g. the Integer BASIC tokeniser writes a
    // program image + pp, then runFromAsync($EFEC) enters the ROM's RUN handler.
    void runFromAsync(uint16_t entry);

    // Debug: toggle the M6502 BRK trace (CPU state + stack + recent
    // control-flow transfers, logged at WARN on every BRK). Off by default.
    void setCpuBrkTraceEnabled(bool enabled);
    bool isCpuBrkTraceEnabled() const;
    // Debug: dump the CPU's PC ring buffer to the log on demand.
    void dumpCpuPcTrace(const char* tag);

    // The debugger (DebugSession.h): breakpoints with owners and conditions,
    // Step Over / Step Out / Run-to on the EMULATION thread, value conditions on
    // watchpoints, profile and history. One structured command in, one state
    // out — a new debugger feature is a Verb, not a method here.
    void              debugCommand(const pom1::debug::Command& command);
    pom1::debug::State debugState() const;
    /// Copies out what `report` asks for (its `want` flags); drains the trace.
    void debugReport(pom1::debug::Report& report);
    bool     isCpuBreakpointTripped() const;

    // Memory watchpoints — halt after an instruction reads/writes `address`.
    // See Memory::setWatchpoint. The emulation thread parks on a trip just like
    // a breakpoint; the UI reads isCpuWatchpointTripped()/getCpuWatch*().
    void     setCpuWatchpoint(uint16_t address, bool onRead, bool onWrite);
    void     clearCpuWatchpoint(uint16_t address);
    void     clearAllCpuWatchpoints();
    int      cpuWatchpointCount() const;
    uint8_t  cpuWatchpointFlags(uint16_t address) const;
    // Up to `maxEntries` armed watchpoints as (address, flags) pairs, gathered
    // under a single stateMutex hold (the UI must not probe per-address).
    std::vector<std::pair<uint16_t, uint8_t>> listCpuWatchpoints(int maxEntries) const;
    bool     isCpuWatchpointTripped() const;
    uint16_t getCpuWatchAddress() const;
    bool     getCpuWatchIsWrite() const;

    void queueKey(char key);
    /// True while keystrokes queued via queueKey() are still pending delivery to
    /// the CPU (either not yet drained into Memory, or buffered awaiting a read).
    /// Locks stateMutex for a consistent snapshot — call from the UI thread.
    /// NOTE: currently unused (the DevBench keyboard-injection poller that consumed
    /// it was retired when tokenisation replaced injection); kept as queueKey()'s
    /// companion query for any future drain-detection caller.
    bool hasPendingInjectedInput();
    /// Deliver any keystrokes queued via queueKey() straight into Memory ($D010
    /// strobe) NOW, under stateMutex. The async emulation thread drains the queue
    /// on every slice, but the headless deterministic path (runCyclesSync) does
    /// not — so cycle-scheduled injection (`--paste-at-cycle`) must call this
    /// after queueing, otherwise the key sits in the queue and the CPU never sees
    /// it. Delivers each queued key in turn (the last one wins on $D010, so call
    /// once per key that must be observed by a distinct read).
    void deliverQueuedKeys();

    // ── Input movies (issue #40; format and state machine in InputMovie.h) ──
    /// Start recording from the machine as it is now: a snapshot, then every
    /// key the machine receives, dated to the cycle. During a replay, takes it
    /// over instead: the keys played so far start a new recording (a branch).
    /// While recording, a rewind seek sends the movie back with the machine
    /// (re-recording): see Session::rewindTo in InputMovie.h.
    bool startInputMovieRecording(std::string& error);
    /// Stop recording (the movie lands in `recorded`) or stop a replay.
    bool stopInputMovie(std::vector<uint8_t>* recorded);
    /// Restore the movie's snapshot and replay its keys on their cycles; at the
    /// end cycle the machine's state is checked against the recording's.
    bool playInputMovie(const std::vector<uint8_t>& movie, std::string& error);
    void writeMemory(uint16_t address, uint8_t value);
    /// Apply many (address,value) writes as ONE locked, single-publish
    /// transaction. Lets the HGR Paint editor commit bulk edits (fill, clear,
    /// paste, undo/redo, image import) without one stateMutex acquire + snapshot
    /// publish per byte (which contends with the CPU thread and hitches the UI).
    void writeMemoryBatch(const std::vector<std::pair<uint16_t, uint8_t>>& writes);

    /// TMS9918 Paint editor seam — the chip's 16 KB VRAM lives behind the
    /// $CC00/$CC01 ports, not the 6502 bus, so this forwards to TMS9918's
    /// out-of-band editor pokes (which bypass the silicon-strict drain). Takes
    /// stateMutex, rebuilds the live framebuffer once, and publishes a single
    /// snapshot. `addr` is VRAM-relative (& 0x3FFF). A lone poke is committed as
    /// a batch of one by the paint host (see PaintCardBatcher).
    void writeTms9918VramBatch(const std::vector<std::pair<uint16_t, uint8_t>>& writes);
    /// Program all 8 mode registers onto the live chip (canonical paint layout).
    void applyTms9918Registers(const uint8_t regs[8]);

    /// SID tracker preview seam — apply out-of-band SID register writes to the
    /// live chip (voice preview: note-on / note-off / silence). Takes stateMutex
    /// so the writes stay coherent with the running CPU thread; `reg` is
    /// chip-relative (0..28). No snapshot publish — SID state is real-time audio,
    /// not part of the page-dirty snapshot.
    void pokeSidRegisters(const std::vector<std::pair<uint8_t, uint8_t>>& writes);

    /// SID tracker live-preview keep-alive. The SID chip is normally clocked only
    /// by cpu->run(); with the CPU stopped/paused, a poked note never fills the
    /// audio ring and preview is silent. While the tracker window is open it calls
    /// setSidLivePreview(true) so the emulation slice keeps clocking the SID even
    /// when the CPU is parked (mirrors real hardware — the SID oscillators run
    /// independently of the 6502). Cleared when the window closes/collapses.
    void setSidLivePreview(bool on) { sidLivePreview_.store(on, std::memory_order_relaxed); }

    /// Beeper SFX editor live preview — synthesise a 1-bit square wave into the
    /// cassette pulse-audio queue (no CPU, no $C030). `pulses` is a
    /// (cpu-cycles, speaker-level) segment list from sfxbeep::sfxToPulses. Takes
    /// stateMutex; forwards to CassetteDevice::previewBeep. No snapshot publish.
    void previewBeepSfx(const std::vector<std::pair<uint32_t, bool>>& pulses);
    /// Beeper preview Stop — silence any queued preview pulses. Takes stateMutex.
    void stopBeepPreview();
    /// Eject a loaded audio-STREAM tape (mp3/ogg/wav) — no-op for a program tape
    /// or empty deck. A stream tape owns the audio callback (the 1-bit pulse
    /// preview is silent while it plays), so the beeper editor ejects it on open.
    /// Returns true if a stream tape was actually ejected. Takes stateMutex.
    bool ejectAudioStreamTape();
    /// Copy the live chip's 16 KB VRAM out (for the editor / file save).
    void readTms9918Vram(uint8_t* out16k);
    /// Copy the live chip's active 256×192 framebuffer (what the card actually
    /// renders) out — the paint editor displays this directly.
    void readTms9918Framebuffer(uint32_t* out);

    bool loadHexDump(const std::string& path, uint16_t& startAddress, std::string& error,
                     int* bytesLoaded = nullptr,
                     std::vector<std::pair<uint16_t,uint16_t>>* zones = nullptr,
                     bool startCpu = true);
    bool loadBinary(const std::string& path, uint16_t startAddress, std::string& error,
                    int* bytesLoaded = nullptr, bool startCpu = true);

    /// Monotonic stamp of "what program is in memory". Bumped by every
    /// operation that replaces it — a binary load, a hard reset, a snapshot
    /// restore. Callers that derived something from a program they loaded
    /// (the DevBench's source line table, whose addresses only mean anything
    /// for THAT image) compare the stamp they saw at load time against this
    /// one, and stop trusting their data when it differs. Same shape as
    /// rewindGeneration_ below, for the same reason: cheap, monotonic, and
    /// impossible to get a false "unchanged" out of.
    uint64_t programGeneration() const
    {
        return programGeneration_.load(std::memory_order_relaxed);
    }
    /// Load a binary blob into RAM at `address`. `pauseCpu` (default true) stops
    /// the CPU and leaves it paused — DevBench's Run path relies on this (the
    /// program load must be the final memory op). Pass false to load under the
    /// state lock while the CPU keeps running (e.g. HGR Paint dropping an image
    /// into the framebuffer must NOT freeze the emulator).
    bool loadBinaryToRam(const std::string& path, uint16_t address, std::string& error,
                         bool pauseCpu = true);
    /// Load a binary into RAM at `address` WITHOUT resetting/stopping the CPU
    /// (write-protect briefly lifted, like the ROM reloaders). Used by the BASIC
    /// injector to drop a sketch-built interpreter (e.g. roms/applesoft-gen2.rom) in
    /// place while the WOZ Monitor keeps running so a cold-start command can boot it.
    bool loadInterpreterRom(const std::string& path, uint16_t address, std::string& error);
    bool saveMemoryRange(const std::string& path, uint16_t startAddress, uint16_t endAddress, bool binaryFormat, std::string& error);

    /// Snapshot save/load — see Memory::saveSnapshot for the format and the
    /// list of state currently captured. Both calls take stateMutex; the CPU
    /// is paused for the duration so the snapshot is internally consistent.
    /// loadSnapshot does NOT restart the CPU on its own — caller decides.
    bool saveSnapshot(const std::string& path, std::string& error) const;
    bool loadSnapshot(const std::string& path, std::string& error);

    // ── State rewind (microM8-style timeline) ─────────────────────────────
    // A bounded, delta-encoded ring of in-memory snapshots captured a few
    // times per second while the CPU runs. The UI exposes a scrub slider;
    // seeking pauses the CPU and restores the chosen frame. Resuming "here"
    // discards the rewound-past future and continues recording. All access
    // is funnelled through stateMutex — RewindBuffer has no locking of its
    // own (see RewindBuffer.h).
    struct RewindStatus {
        bool        enabled    = false;
        bool        previewing = false;   // paused on a rewound frame
        std::size_t frameCount = 0;
        std::size_t currentPos = 0;       // 0 = oldest, frameCount-1 = live
        std::size_t storedBytes = 0;
    };
    void setRewindEnabled(bool enabled);
    bool isRewindEnabled() const { return rewindEnabled_.load(); }

    /// ROM files served from the compiled-in fallback because the file was not
    /// found (see Memory::romFallbacksUsed). Read once at boot by the UI to
    /// tell the user their `roms/` directory is not where POM1 is looking.
    std::vector<std::string> romFallbacksUsed() const;
    void setRewindMemoryBudgetMB(int megabytes);
    RewindStatus getRewindStatus() const;
    void rewindSeekTo(std::size_t pos);       // preview: pause + restore frame
    void rewindResumeHere(std::size_t pos);   // restore + drop future + run
    void rewindResumeLive();                  // jump to newest frame + run

    void setWriteInRom(bool enabled);
    bool getWriteInRom() const;
    void setTerminalSpeed(int charsPerSecond);
    void setPresetRamKB(int kb);
    int getPresetRamKB() const;
    void setSiliconStrictMode(bool enabled);
    bool isSiliconStrictMode() const;
    // NMOS decimal-mode ADC/SBC flag bug (original Apple-1 6502) vs the 65C02
    // "corrected" flags. Selectable in the Silicon window (strict = bug,
    // fantasy = corrected). Forwards to M6502::setDecimalBugNMOS.
    void setCpuDecimalBugNMOS(bool enabled);
    bool isCpuDecimalBugNMOS() const;
    // Silicon fidelity profile knobs. Each takes effect on the next
    // hardReset (or Memory::resetMemory). Defaults are OFF — historic
    // POM1 behaviour (MSX1 bistable VRAM, zero-init RAM) is preserved.
    /// Apple-1 display busy model ($D012 PB7) — see src/TerminalTiming.h.
    /// A silicon-fidelity knob like the four around it, but OFF by default and
    /// not part of the Silicon Strict master bundle: the phase-locked model is
    /// reasoned from Woz's shift-register terminal, not measured on one.
    void setDisplayFieldSync(bool enabled);
    bool isDisplayFieldSync() const;
    void setVramNoiseOnReset(bool enabled);
    bool isVramNoiseOnReset() const;
    void setTmsFrameFlagHostile(bool enabled);
    bool isTmsFrameFlagHostile() const;
    void setSystemRamNoiseOnReset(bool enabled);
    bool isSystemRamNoiseOnReset() const;
    // Read-before-write trap (--ram-poison / --ram-trap): deterministic sentinel
    // RAM fill + logging of uninitialised RAM reads. Diagnostic harness for the
    // TMS9918 silicon-divergence investigation (cause #2). Consumed at reset.
    void setRamPoison(bool enabled, uint8_t value = 0xA5);
    void setRamWriteTrap(bool enabled);
    // GEN2 HGR "Random power-on state" — one knob for soft-switch latch,
    // floating-bus noise, scanner phase and DRAM ($2000-$3FFF) at cold plug
    // / hard reset. Defaults to !fantasyPreset in applyMachineConfig.
    void setGen2RandomPowerOn(bool enabled);
    bool isGen2RandomPowerOn() const;
    // Individual sub-knobs for each cold-plug aspect (SILICON STRICT inspector
    // exposes each one separately; setGen2RandomPowerOn() above is the bundle).
    void setGen2RandomLatch(bool enabled);
    void setGen2RandomFloatingBus(bool enabled);
    void setGen2RandomScannerPhase(bool enabled);
    void setGen2RandomDramNoise(bool enabled);
    bool isGen2RandomLatch() const;
    bool isGen2RandomFloatingBus() const;
    bool isGen2RandomScannerPhase() const;
    bool isGen2RandomDramNoise() const;
    // GEN2 HGR live state (for the SILICON STRICT inspector readout).
    Gen2VideoScanner::DisplayState getGen2DisplayState() const;
    // Drive the GEN2 soft switches to show a given page/mode (HGR Paint editor's
    // HGR/HGR2/GR/GR2 selector). No-op when the GEN2 card is unplugged.
    void setGen2DisplayMode(bool grMode, bool page2);
    uint64_t getGen2ScannerCycle() const;
    uint64_t getGen2CyclesPerFrame() const;
    bool     isGen2InBlanking() const;          // HST0 = 1 outside the burst notch
    // Juke-Box EEPROM 28c256 write-cycle timing knobs (no-op when chip is
    // in Flash mode or card is unplugged). All take a lock on stateMutex.
    void setJukeBoxEepromWriteCycleCpu(int cycles);
    int  getJukeBoxEepromWriteCycleCpu() const;
    uint64_t getJukeBoxEepromWritesTotal() const;
    uint64_t getJukeBoxEepromWritesDropped() const;
    bool isJukeBoxEepromWriteBusy() const;
    int  getJukeBoxEepromWriteBusyCycles() const;
    void resetJukeBoxEepromCounters();

    // Apple-1 DRAM refresh stall — see M6502::setDramRefreshEnabled().
    void setDramRefreshEnabled(bool enabled);
    bool isDramRefreshEnabled() const;
    uint64_t getDramRefreshStallCount() const;
    void resetDramRefreshStallCount();
    // TMS9918 silicon-strict diagnostics — forwarders to TMS9918::dropDiagnostics
    // family. Returns 0 / no-ops when the card is unplugged. Used by the
    // Hardware menu's "Dump TMS9918 drop diagnostics" item.
    uint64_t tms9918DropCount() const;
    void resetTms9918DropCount();
    void dumpTms9918DropDiagnostics(std::FILE* out = nullptr, int topN = 16) const;
    // Returns a COPY of the live drop diagnostics for the UI inspector.
    // Locks stateMutex internally so the unordered_map snapshot is safe.
    pom1::Tms9918DropDiagnostics getTms9918DropDiagnostics() const;
    int getOutOfRangeAccessCount() const;
    void setOutOfRangeStrictMode(bool enable);
    bool isOutOfRangeStrictMode() const;
    bool reloadBasic(std::string& error);
    /// Microsoft BASIC 6502 at $E000 — evicts whatever interpreter held the
    /// window (Woz's Integer BASIC or Applesoft Lite CFFA1). See Memory::loadMsBasic.
    bool reloadMsBasic(std::string& error);
    /// EhBASIC 2.22 flashed into RAM at $5000-$7FFF. See Memory::loadEhBasic.
    bool reloadEhBasic(std::string& error);
    void unloadBasic();
    bool reloadApplesoftLite(std::string& error);
    bool reloadApplesoftLiteCFFA1(std::string& error);
    bool reloadApplesoftLiteSDCard(std::string& error);
    bool reloadWozMonitor(std::string& error);
    bool reloadKrusader(std::string& error);
    bool reloadAciRom(std::string& error);
    bool reloadExtendedAciRom(std::string& error);
    bool reloadSDCardRom(std::string& error);
    void clearMemory();

    bool loadTape(const std::string& path, std::string& error);
    bool loadProgramTape(const std::string& path, std::string& error);
    bool saveTape(const std::string& path, std::string& error, pom1::TapeExportProfile profile = {});
    void rewindTape();
    void playTape();
    void stopTape();
    void pauseTape(bool paused);
    void seekTapeRelative(double deltaSeconds);
    void ejectTape();
    void clearTapeCapture();
    void setCassetteVolume(float volume);
    // Arm recording on the tape deck without waiting for the first CPU
    // $C000 toggle. Used by the cassette deck's REC key and the CLI
    // `--rec` verb.
    void armCassetteRecord();

    /// Atomically apply a complete card topology under one state lock. The CPU
    /// is quiesced for detach/configure/attach, its prior run state is restored,
    /// and only the completed topology (or completed rollback) is published.
    pom1::CardConfigurationResult applyCardConfiguration(
        const pom1::CardConfigurationRequest& request);
    pom1::CardSet getEnabledCards() const;
    void setCardEnabled(pom1::CardId card, bool enabled);

    // Apple Cassette Interface — unplug for the bare-4K preset.
    bool isACIEnabled() const;
    // Uncle Bernie's extended $C500 PROM page. Cascade-plugs the ACI (it is
    // physically the other half of the ACI's PROM pair) — see
    // Memory::setExtendedACIEnabled.
    bool isExtendedACIEnabled() const;

    // CassetteDevice audio source registration on the mixer. Separate
    // from the ACI plug because the audible playback belongs to the tape
    // deck, not the $C000/$C081 hooks. Registered after the synchronous card
    // transaction so the mixer never sees a half-configured deck.
    void activateCassetteAudioSource();
    void deactivateCassetteAudioSource();

    // P-LAB TMS9918 Graphic Card
    bool isTMS9918Enabled() const;

    // Uncle Bernie's GEN2 HGR Graphic Card. The rasteriser is owned by the
    // UI; this hook tells Memory whether the card is bus-attached — which
    // enables the $C250-$C257 soft-switch window + HST0 flag, advances the
    // cycle-accurate video scanner, and carves the HGR pages ($2000-$5FFF)
    // out of OOR strict mode.
    void setHgrFramebufferAttached(bool attached);
    bool isHgrFramebufferAttached() const;
    // GEN2 release card 50/60 Hz vertical-rate jumper (NTSC color either way).
    void setGen2FiftyHz(bool fiftyHz);
    bool isGen2FiftyHz() const;

    // P-LAB A1-SID Sound Card
    bool isSIDEnabled() const;
    bool isSIDSpecialEditionEnabled() const;
    void setSIDChipModel(pom1::SID::ChipModel m);

    // P-LAB microSD Storage Card
    bool isMicroSDEnabled() const;
    // P-LAB IEC daughterboard (microSD daughterboard)
    bool isIECCardEnabled() const;
    // UI thread-safe snapshot of IEC card state for the IEC Disk window.
    struct IECCardUIState {
        bool hasDisk = false;
        std::string diskPath;
        std::string label;
        std::string id;
        int blocksFree = 0;
        int totalBlocks = 0;
        struct Entry {
            std::string name;
            uint16_t blocks = 0;
            uint8_t type = 0;
        };
        std::vector<Entry> directory;
    };
    IECCardUIState getIECCardUIState() const;
    // Mount a .d64 disk image on the IEC card's virtual 1541. Replaces any
    // previously mounted disk. Returns true on success. Path may be absolute
    // or cwd-relative. Safe to call before/after setIECCardEnabled.
    bool mountIECDisk(const std::string& path);
    void unmountIECDisk();
    // Host filesystem root the microSD card maps onto. The desktop `Memory`
    // ctor probes `sdcard/`, `../sdcard`, `../../sdcard` and records the
    // first match; this getter returns that probed absolute path (empty
    // when no sdcard tree was found or on WASM). Used by the CLI
    // `--sd-mkdir` / `--sd-put` / `--sd-get` bypass verbs so host-side
    // fixture seeding operates on the same directory the emulator serves.
    std::string getMicroSDRootPath() const;

    // CFFA1 CompactFlash Interface
    bool isCFFA1Enabled() const;
    bool reloadCFFA1Rom(std::string& error);

    // P-LAB Apple-1 Juke-Box
    bool isJukeBoxEnabled() const;
    void setJukeBoxJumper(JukeBox::Jumper jumper);
    JukeBox::Jumper getJukeBoxJumper() const;
    void setJukeBoxChipMode(JukeBox::ChipMode mode);
    JukeBox::ChipMode getJukeBoxChipMode() const;
    void setJukeBoxWritable(bool writable);
    bool isJukeBoxWritable() const;
    bool reloadJukeBoxRom(std::string& error);
    void setJukeBoxBankRegister(uint8_t value);
    bool copyJukeBoxPage(uint8_t fromPage, uint8_t toPage, std::string& error);
    bool saveJukeBoxRom(const std::string& path, std::string& error);

    // P-LAB CodeTank — fixed 16 kB ROM window at $4000-$7FFF, jumper picks
    // which 16 kB half of the 28c256 is wired in.
    bool isCodeTankEnabled() const;
    void setCodeTankJumper(CodeTank::Jumper jumper);
    CodeTank::Jumper getCodeTankJumper() const;
    bool loadCodeTankRom(const std::string& path, std::string& error);
    // Load a 32 kB CodeTank ROM straight from memory (no temp file) — host-agnostic,
    // used by the DevBench Applesoft-TMS9918 BASIC injection.
    bool loadCodeTankRomBuffer(const std::vector<uint8_t>& data, const std::string& label, std::string& error);

    // P-LAB Apple-1 Wi-Fi Modem
    bool isWiFiModemEnabled() const;
    void wifiModemDisconnect();
    void wifiModemReset();

    // P-LAB Apple-1 Terminal Card
    bool isTerminalCardEnabled() const;

    // Dev telemetry side channel ($C440-$C443). setTelemetryListenPort() must
    // precede setTelemetryEnabled(true) — enabling opens the TCP server on the
    // current port. See doc/TELEMETRY_SIDE_CHANNEL.md.
    void setTelemetryEnabled(bool enabled);
    void setTelemetryListenPort(uint16_t port);
    void setTelemetryLogFile(const std::string& path);
    /// Serial Monitor → game: push synthetic inbound bytes into the TELE_IN FIFO,
    /// as if a TCP harness had sent them. No-op when telemetry is disabled.
    void telemetryInject(const uint8_t* data, std::size_t len);
    /// Release one frame while the CPU is parked on a lock-step ACK wait (the
    /// in-app "Step frame" button). Equivalent to a harness sending the ACK byte.
    void telemetryReleaseFrame();
    /// UI flow control: arm/disarm lock-step from the panel (Pause / Run buttons),
    /// independent of the game's own TELE_CTRL writes. Arming pauses the game at
    /// its next emitted frame; disarming resumes free-running (and releases any
    /// current park). No-op when telemetry is disabled.
    void setTelemetryLockstep(bool on);
    /// Render-loop accessor. Returns null when the card is disabled. The
    /// returned reference is owned by Memory and outlives any single frame;
    /// callers must not retain it across hardReset() / preset switch.
    class TerminalCard* getTerminalCardIfEnabled();

    // P-LAB Apple-1 I/O Board & RTC
    bool isA1IO_RTCEnabled() const;

    // SWTPC PR-40 printer (Steve Jobs' Oct. 1976 Interface Age hack)
    bool isPR40Enabled() const;
    void setPR40SwitchMode(int mode);      // 0=Off 1=Mixed 2=PrintOnly
    int  getPR40SwitchMode() const;
    bool savePR40PaperRoll(const std::string& path, std::string& error) const;
    void clearPR40Paper();

    // SWTPC GT-6144 Graphic Terminal (1976) — write-only 64x96 framebuffer at $D00A.
    bool isGT6144Enabled() const;
    // Freeze the A1-IO RTC to a wall-clock instant (seconds since epoch).
    // Used by `--rtc-freeze` for deterministic scripted runs. No-op when the
    // card isn't plugged (the offset still latches on A1IO_RTC so subsequent
    // enables pick it up).
    void setRtcOverrideTime(std::time_t target);

    // Jump the CPU to an arbitrary address (stop, rewrite reset vector,
    // hardReset, start). Used by an interactive `--run addr` with no following
    // `--step`.
    void jumpTo(uint16_t address);

    // Same reset-vector + hardReset transition, but never starts the async CPU
    // thread. This is the deterministic entry point for `--run addr --step N`:
    // starting and then stopping would leave a scheduler-dependent window in
    // which an unbounded number of instructions could execute before step 1.
    void jumpToPaused(uint16_t address);

    /// Web (Emscripten) : pas de std::thread — avancer l’émulation depuis la boucle principale.
    void pumpEmulationMainThread(double deltaSeconds);

private:
    static constexpr uint16_t kDefaultResetVector = 0xFF00;

private:
    void resetToAddress(uint16_t address, bool startRunning);
    void emulationLoop();
    void runEmulationSlice(double elapsedSeconds);
    // Restore frame `pos` into Memory+CPU and republish. REQUIRES stateMutex held.
    void rewindRestoreFrame(std::size_t pos);

private:
    DisplayDevice* screen = nullptr;
    std::unique_ptr<Memory> memory;
    std::unique_ptr<M6502> cpu;

    // Declared before emulationThread so their destructors run AFTER the
    // thread is joined in ~EmulationController — the emulation slice reads
    // and writes both `keyboard` (via drainTo) and `publisher` (via publish).
    KeyboardController keyboard;
    SnapshotPublisher publisher;

    mutable PriorityMutex stateMutex;
    std::condition_variable wakeCv;
    std::mutex wakeMutex;

    uint16_t preferredSoftResetVector = kDefaultResetVector;

#if !POM1_IS_WASM
    std::thread emulationThread;
#endif
    std::atomic<bool> terminateRequested { false };
    std::atomic<bool> runRequested { false };
    // ExecutionMode::Deterministic: the emulation thread stays parked for the
    // controller's whole life, even while runRequested says "running".
    const bool deterministic_ = false;
    // Every cycle the CPU has run, on every path (under stateMutex): the clock
    // input movies date keys with.
    uint64_t emulatedCycles_ = 0;
    // Every key handed to the machine, on every path (under stateMutex). With
    // the cycle count, the timeline position a rewind frame is stamped with.
    uint64_t keysDelivered_ = 0;
    pom1::movie::Clock movieClock() const { return {emulatedCycles_, keysDelivered_}; }
    // A rewind frame taken at `stamp` was just restored (stateMutex held): the
    // timeline clock goes back with it, and a running movie follows.
    void followRewind(const std::vector<uint8_t>& frame, pom1::TimelineStamp stamp);
    std::unique_ptr<pom1::MovieCoordinator> movies_;
    // For the other TUs, where the coordinator is an incomplete type.
    void movieFollowRewind(const std::vector<uint8_t>& frame);
    void movieMachineChanged(const char* why);   // stateMutex held, BEFORE the change
    void applyMemoryEdits(const std::vector<std::pair<uint16_t, uint8_t>>& writes);   // stateMutex held; a movie replays them
    friend class pom1::MovieCoordinator;   // carries the movie machinery out (MovieCoordinator.h)
    // The CPU runs through here (stateMutex held): counts the cycles, and while
    // a movie plays, delivers its keys and stops exactly at the next one.
    int runCpuCounted(int budget);
    // Hands queued keys to the machine, noting them while a movie records and
    // dropping them while one plays (the movie is the keyboard then).
    void drainKeyboard();
    std::unique_ptr<pom1::DebugCoordinator> debug_;
    friend class pom1::DebugCoordinator;   // carries debugger decisions out (DebugCoordinator.h)
    std::atomic<int> executionSpeedCyclesPerFrame { POM1_CPU_CYCLES_PER_FRAME_1X_60HZ };
    /// Dernière vitesse utilisée pour le budget temps réel (réinitialise le budget si elle change).
    int cycleBudgetAnchorCpf = -1;
    /// Budget de cycles partagé entre le fil d’émulation (natif) et pumpEmulationMainThread (Web).
    double emulationCycleBudget = 0.0;

    // ── Measured CPU throughput ───────────────────────────────────────────
    // What the emulated 6502 ACTUALLY achieved, as opposed to the target the
    // speed selector asks for. The two diverge whenever the host cannot keep
    // up (a print-heavy program, a busy machine) and always at MAX speed,
    // where the "target" is a deliberately unreachable 60 MHz. The status bar
    // used to display the target only, so a machine running at half speed
    // looked exactly like one running on time.
    //
    // The accumulators belong to the emulation thread alone (runEmulationSlice
    // is the single writer, native thread or WASM pump — never both); only the
    // published rate crosses to the UI thread, via a relaxed atomic. Wall-clock
    // is accumulated BEFORE the "budget not full yet" early return, or the
    // measurement would cover only the bursts and report the peak rate as if it
    // were sustained.
    std::atomic<double> measuredCpuHz_ { 0.0 };
    double measuredCycleAccum_ = 0.0;
    double measuredTimeAccum_ = 0.0;
    void chargeMeasuredWindow(double elapsedSeconds);   // emulation thread only
    /// Averaging window. Long enough that slice jitter cancels, short enough
    /// that the reading follows a program's phases.
    static constexpr double kMeasuredWindowSec = 0.5;

    /// Wall-clock spent parked on a telemetry lock-step ACK wait (slice loop);
    /// reset when the CPU runs, trips kTelemetryStallTimeoutSec to auto-resume.
    double telemetryStallSeconds = 0.0;

    // ── State rewind ──────────────────────────────────────────────────────
    // rewindBuffer is touched only under rewindMutex (rank Rewind, taken
    // INSIDE stateMutex when both are needed). The slice used to serialise
    // AND delta-encode ~80 KB four times a second while holding stateMutex —
    // a periodic latency spike on every UI call that wanted the lock. Now the
    // slice only copies the state under stateMutex (saveSnapshotToBuffer),
    // releases it, and encodes the delta under rewindMutex alone.
    // rewindGeneration_ is bumped (under stateMutex) by every operation that
    // rewrites the timeline — enable/clear/truncate/resume — so a blob copied
    // before such an edit and encoded after it is dropped, never appended as
    // a stale "future" frame behind the new head. rewindCaptureAccum stays
    // under stateMutex. The other atomics mirror buffer status for lock-free
    // reads from the UI thread.
    static constexpr double kRewindCaptureIntervalSec = 0.25;  // ~4 frames/s
    mutable pom1::RankedMutex<pom1::LockRank::Rewind> rewindMutex;
    pom1::RewindBuffer rewindBuffer;
    double rewindCaptureAccum = 0.0;
    std::atomic<uint64_t>    rewindGeneration_{ 0 };
    // See programGeneration(). Bumped by loadBinary / loadBinaryToRam /
    // hardReset / loadSnapshotFromBuffer — every path that makes the bytes
    // at a given address belong to a different program.
    std::atomic<uint64_t>    programGeneration_{ 0 };
    // REQUIRES rewindMutex held: refresh the status atomics from the buffer.
    void publishRewindStatusLocked();
    std::atomic<bool>        rewindEnabled_   { false };
    std::atomic<bool>        rewindPreviewing_{ false };
    std::atomic<std::size_t> rewindFrameCount_{ 0 };
    std::atomic<std::size_t> rewindPos_       { 0 };
    std::atomic<std::size_t> rewindStoredBytes_{ 0 };
    std::atomic<bool>        sidLivePreview_  { false };
};

#endif // EMULATIONCONTROLLER_H
