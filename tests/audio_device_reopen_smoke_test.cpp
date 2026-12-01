// audio_device_reopen_smoke -- AudioDevice::maintain end to end, on
// miniaudio's NULL backend (POM1_AUDIO_BACKEND=null): a real callback thread
// on a timer and no sound, so it runs on a box with no audio at all.
//
//   1. a re-open keeps the registered sources and the sample rate;
//   2. a learned rung is applied, a stale one is not;
//   3. when the output is gone, maintain() pulls the sources itself in real
//      time. They were told audio is available and keep queueing; with nobody
//      pulling, the cassette's live queue fills and the pacing loop's
//      audio-lead brake holds the emulation at 0 Hz -- an unplugged headset
//      froze the machine;
//   4. the output is re-opened when one is back.
#include "AudioDevice.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

struct CountingSource final : AudioSource {
    std::atomic<long> frames{0};
    void fillAudioBuffer(float* out, int n) override
    {
        for (int i = 0; i < n; ++i) out[i] = 0.0f;
        frames.fetch_add(n);
    }
};

void setBackend(const char* name)
{
#ifdef _WIN32
    _putenv_s("POM1_AUDIO_BACKEND", name);
#else
    setenv("POM1_AUDIO_BACKEND", name, 1);
#endif
}

double now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Call maintain() like a UI loop does, for `seconds`; stops early when `until` holds.
template <class Pred>
void runLoop(AudioDevice& dev, double seconds, Pred until)
{
    const double end = now() + seconds;
    while (now() < end && !until()) {
        dev.maintain(now());
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

}  // namespace

int main()
{
    setBackend("null");
    AudioDevice dev(/*initializeHardware=*/true);
    if (!dev.isAvailable()) {
        std::puts("audio_device_reopen_smoke: SKIP (miniaudio's null backend did not open)");
        return 77;
    }
    const uint32_t rate = dev.getActualSampleRate();
    CountingSource source;
    dev.addSource(&source);

    // 0. The device pulls the source.
    runLoop(dev, 0.3, [] { return false; });
    const long first = source.frames.load();
    std::printf("  opened: %u Hz, %u frames x 3, %ld frames pulled in 0.3 s, %llu late callbacks\n",
                rate, dev.periodFrames(), first, static_cast<unsigned long long>(dev.lateCallbacks()));
    assert(first > 0 && dev.dataCallbacks() > 0);
    assert(dev.periodFrames() == 256 || dev.periodFrames() == 1024);

    // 1. A re-open keeps the source and the rate.
    assert(dev.reopen());
    assert(dev.isAvailable() && dev.getActualSampleRate() == rate);
    const long beforeReopenRun = source.frames.load();
    runLoop(dev, 0.3, [] { return false; });
    assert(source.frames.load() > beforeReopenRun);

    // 2. The ladder's memory.
    dev.restoreLearnedPeriod(300);            // not a rung
    assert(dev.periodFrames() != 300);
    dev.restoreLearnedPeriod(2048);
    assert(dev.isAvailable() && dev.periodFrames() == 2048 && dev.learnedPeriodFrames() == 2048);
    dev.restoreLearnedPeriod(512);            // below the current rung: nothing to raise
    assert(dev.periodFrames() == 2048);

    // 3. The output goes away: the sources are still pulled, in real time.
    setBackend("none");
    assert(!dev.reopen());
    assert(!dev.isAvailable());
    const long beforeSilent = source.frames.load();
    const double t0 = now();
    runLoop(dev, 0.5, [] { return false; });
    const double silentSeconds = now() - t0;
    const long silent = source.frames.load() - beforeSilent;
    std::printf("  no output: %ld frames pulled by maintain() in %.2f s (%.0f %% of real time)\n",
                silent, silentSeconds, 100.0 * silent / (silentSeconds * rate));
    assert(silent > static_cast<long>(0.6 * silentSeconds * rate));
    assert(silent < static_cast<long>(1.4 * silentSeconds * rate));

    // 4. An output is back: the watch re-opens it (after its retry delay).
    setBackend("null");
    runLoop(dev, 6.0, [&] { return dev.isAvailable(); });
    assert(dev.isAvailable());
    const long beforeBack = source.frames.load();
    runLoop(dev, 0.3, [] { return false; });
    assert(source.frames.load() > beforeBack);
    assert(dev.getActualSampleRate() == rate);

    dev.removeSource(&source);
    std::puts("audio_device_reopen_smoke: OK");
    return 0;
}
