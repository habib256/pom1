// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program; if not, write to the Free Software
// Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

#ifndef AUDIODEVICE_H
#define AUDIODEVICE_H

#include "POM1Build.h"

#include <cstdint>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include "AudioBufferLadder.h"
#include "AudioDeviceWatch.h"
#include "AudioMix.h"
#include "AudioService.h"        // AudioSource + the pom1::IAudioService seam
#include "WavRecorder.h"
#include "RealtimeDiagnostics.h"

#if !POM1_IS_WASM
struct ma_device;
struct ma_context;
#endif

/// Central audio device that owns the hardware output (miniaudio on desktop,
/// Web Audio on WASM) and mixes registered AudioSource instances. The one
/// implementation of pom1::IAudioService that talks to real hardware — whoever
/// builds the machine constructs it and hands it over; the core never does.
class AudioDevice final : public pom1::IAudioService
{
public:
    static constexpr uint32_t kSampleRate = 44100;

    explicit AudioDevice(bool initializeHardware = true, int preferredLatencyMs = 0);
    ~AudioDevice() override;

    void addSource(AudioSource* source) override;
    void removeSource(AudioSource* source) override;

    bool isAvailable() const override { return audioAvailable; }

    /// Returns the actual sample rate negotiated with the OS audio device
    /// (miniaudio may pick a different native rate than `kSampleRate` if
    /// the hardware doesn't support 44.1 kHz natively, e.g. macOS Apple
    /// Silicon often runs the built-in output at 48 kHz). Sources that
    /// generate cycle-synchronous audio (SID) must use this rate so their
    /// production matches what the OS consumes — otherwise music tempo
    /// drifts by the rate ratio. WASM always returns kSampleRate.
    uint32_t getActualSampleRate() const override { return actualSampleRate; }

    // Master stage (AudioMix.h). Written by the UI thread, read by the audio
    // callback: two atomics, and the callback ramps toward what it reads.
    void  setMasterMuted(bool muted) override { masterMuted_.store(muted, std::memory_order_relaxed); }
    bool  masterMuted() const override { return masterMuted_.load(std::memory_order_relaxed); }
    void  setMasterVolume(float v) override { masterVolume_.store(pom1::clampMasterVolume(v), std::memory_order_relaxed); }
    float masterVolume() const override { return masterVolume_.load(std::memory_order_relaxed); }
    // Record what is played — post-master, post-clamp — to a 16-bit mono WAV
    // (WavRecorder.h). The audio thread only pushes into a ring; the file is
    // written by whoever calls maintain(), and published on stopRecording().
    bool startRecording(const std::string& utf8Path, std::string& error);
    bool stopRecording(std::string& error);
    bool isRecording() const { return writer_.isOpen(); }
    uint64_t recordedFrames() const { return writer_.framesWritten(); }
    uint64_t recordingDroppedSamples() const { return captureRing_ ? captureRing_->droppedSamples() : 0; }

    /// Post-clamp peak of what was last played, with a short release.
    float outputPeak() const { return mixState_.peak.load(std::memory_order_relaxed); }

    /// Called from the audio callback — mixes all sources into output.
    void mixSources(float* output, int frameCount) override;
    void copyRealtimeDiagnostics(pom1::RealtimeDiagnostics& out) const override;

    /// Once per UI frame (or per idle tick of a headless run), with any
    /// monotonic clock. Three duties, none of which the audio thread can do:
    ///   * climb a rung of the buffer ladder when the device was caught
    ///     underrunning (AudioBufferLadder.h);
    ///   * re-open the device when it stopped, or stopped asking for audio
    ///     (AudioDeviceWatch.h);
    ///   * while a device that WAS open is gone, pull the sources itself, in
    ///     real time, and throw the samples away. The sources were told audio
    ///     is available and keep queueing; with nobody pulling, the cassette's
    ///     live queue fills and the pacing loop's audio-lead brake holds the
    ///     whole machine at 0 Hz — an unplugged headset froze the emulator.
    /// No-op for an offline mixer (constructed without hardware) and on WASM.
    void maintain(double nowSec);

    /// Re-open the device on the current rung, keeping every registered
    /// source and the sample rate the sources were configured for. False when
    /// no device could be opened; the service is then unavailable until a
    /// later attempt succeeds.
    bool reopen();

    /// The buffer ladder's memory across launches (`ini/audio.settings`).
    void restoreLearnedPeriod(int frames);
    uint32_t learnedPeriodFrames() const { return ladder_.learned(); }
    uint32_t periodFrames() const { return periodFrames_; }
    uint64_t lateCallbacks() const { return lateCallbacks_.load(std::memory_order_relaxed); }
    uint64_t dataCallbacks() const { return dataCallbacks_.load(std::memory_order_relaxed); }

    /// `preferredLatencyMs` sizes the output buffer for that many milliseconds
    /// of cushion instead of the ~17 ms default (256 frames × 3 periods at
    /// 44.1 kHz).
    ///
    /// The default is deliberately tight — on a desktop it keeps key clicks and
    /// SID notes in step with the picture. It is *too* tight on a machine that
    /// cannot always refill the ring in time: on a Raspberry Pi kiosk the
    /// symptom is continuous crackle, and no amount of emulator tuning fixes it
    /// because the miss happens in the OS scheduler. 100-150 ms of cushion
    /// trades imperceptible extra delay for silence between the drop-outs.
    /// (Ported from NeoST's `--audio-latency`, same lesson on the same box.)
    ///
    /// It is a constructor argument because the device is now built by whoever
    /// owns it (main_imgui.cpp, right after the CLI is parsed) rather than deep
    /// inside Memory. It used to be a static set before construction — a global
    /// whose only purpose was to reach across that gap. Clamped to [20, 250] ms;
    /// 0 keeps the built-in default. No effect on WASM, where the browser owns
    /// the buffer size.

private:
    bool initAudio();
    void shutdownAudio();
    bool openDevice();     // on periodFrames_; sources untouched
    void closeDevice();    // sources untouched

    /// Per-source scratch, sized ONCE in the constructor. `mixSources` runs on
    /// the OS audio thread, where a heap allocation is a real-time hazard: it
    /// can take a lock in the allocator and blow the buffer deadline. A backend
    /// asking for more frames than this is mixed in chunks rather than growing
    /// the buffer, so the callback never allocates whatever the period size is.
    static constexpr int kMixScratchFrames = 8192;

    static constexpr std::size_t kMaxSources = 8;
    struct SourceSnapshot {
        std::array<AudioSource*, kMaxSources> entries{};
        std::size_t count = 0;
    };

    /// Producer-side serialization only. The real-time callback never takes
    /// this mutex: it pins one immutable snapshot with reader counters.
    mutable std::mutex sourcePublishMutex;
    std::array<SourceSnapshot, 2> sourceSnapshots{};
    std::atomic<unsigned> activeSourceSnapshot{0};
    std::array<std::atomic<unsigned>, 2> sourceReaders{{0, 0}};
    std::vector<float> tmpBuf;
    std::atomic<bool>  masterMuted_{false};
    std::atomic<float> masterVolume_{1.0f};
    pom1::MixBusState  mixState_;
    // Allocated on the first recording and never freed before the device: the
    // audio thread may still hold the pointer it read a moment ago.
    std::unique_ptr<pom1::AudioCaptureRing> captureRing_;
    std::atomic<pom1::AudioCaptureRing*>    capture_{nullptr};
    pom1::WavFileWriter                     writer_;
    bool audioAvailable = false;
    // Both are written when a device is (re)opened and read by the audio
    // callback, which the backend may already be running: atomics, or it is a
    // data race (found by the nightly ThreadSanitizer job).
    std::atomic<uint32_t> actualSampleRate{kSampleRate};
    int preferredLatencyMs_ = 0;   // 0 = miniaudio's default cushion

    // maintain()'s state. UI thread, except the atomics the callback writes.
    bool hostMode_ = false;                 // built with hardware: maintain() acts
    bool everOpened_ = false;               // sources were told audio is available
    std::atomic<uint32_t> periodFrames_{0}; // current rung (0 = not chosen yet)
    pom1::AudioBufferLadder ladder_;
    pom1::AudioDeviceWatch watch_;
    double lastMaintainSec_ = -1.0;
    double silentOwedFrames_ = 0.0;
    static constexpr double kSilentAfterSec = 0.25;   // no callback this long: pull the sources here
    uint64_t drainSeenCallbacks_ = 0;
    double drainLastProgressSec_ = 0.0;
    std::atomic<uint64_t> dataCallbacks_{0};
    std::atomic<uint64_t> lateCallbacks_{0};
    std::atomic<int64_t>  lastCallbackNs_{0};
    std::atomic<bool>     stoppedByBackend_{false};
    std::atomic<bool>     closing_{false};
    std::atomic_flag      pulling_ = ATOMIC_FLAG_INIT;   // one consumer at a time
#if POM1_REALTIME_DIAGNOSTICS
    std::atomic<uint64_t> callbackCount{0};
    std::atomic<uint64_t> maxCallbackNs{0};
#endif

#if !POM1_IS_WASM
    struct MaDeviceDeleter { void operator()(ma_device* d) const noexcept; };
    std::unique_ptr<ma_device, MaDeviceDeleter> device;
    static void audioDataCallback(ma_device* pDevice, void* pOutput,
                                  const void* pInput, uint32_t frameCount);
    static void audioNotificationCallback(const void* notification);
    struct MaContextDeleter { void operator()(ma_context* c) const noexcept; };
    std::unique_ptr<ma_context, MaContextDeleter> forcedContext_;   // POM1_AUDIO_BACKEND=null
#endif
};

#endif // AUDIODEVICE_H
