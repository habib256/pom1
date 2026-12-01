// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// wav_recorder_smoke — WavRecorder.h: the file, the ring, the sample clock, and
// a take recorded through the real AudioDevice::mixSources with no OS device.

#include "AudioDevice.h"
#include "FileBytes.h"
#include "Utf8Args.h"
#include "WavRecorder.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Constant : AudioSource {
    float level = 0.5f;
    void fillAudioBuffer(float* out, int n) override { for (int i = 0; i < n; ++i) out[i] = level; }
};

std::vector<uint8_t> slurp(const fs::path& p)
{
    std::vector<uint8_t> bytes;
    std::string error;
    const bool ok = pom1::readFileBounded(pom1::utf8(p), 1 << 24, "test wav", bytes, error);
    if (!ok) std::fprintf(stderr, "  read: %s\n", error.c_str());
    assert(ok);
    return bytes;
}

int siblings(const fs::path& dir)
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(dir)) { (void)e; ++n; }
    return n;
}

int16_t sampleAt(const std::vector<uint8_t>& wav, std::size_t frame)
{
    return static_cast<int16_t>(wav[44 + frame * 2] | (wav[45 + frame * 2] << 8));
}

} // namespace

int main(int argc, char** argv)
{
    pom1::Utf8Args utf8Args(argc, argv);
    using namespace pom1;
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    // A non-ASCII directory: the writer crosses the OS boundary through Utf8Path.
    const fs::path dir = fs::temp_directory_path() / fsPath("pom1_wav_\xC3\xA9_" + std::to_string(nonce));
    fs::create_directories(dir);

    // ---- 1: the file --------------------------------------------------------
    {
        const fs::path target = dir / fsPath("take.wav");
        WavFileWriter w;
        std::string error;
        assert(w.open(target, 44100, 1, error));
        assert(!fs::exists(target) && "nothing under the user's name before close()");
        const float samples[] = {0.0f, 1.0f, -1.0f, 0.5f, 2.0f, -3.0f};
        w.write(samples, 6);
        assert(w.close(error));
        assert(siblings(dir) == 1 && "published, and no temporary left behind");

        const std::vector<uint8_t> bytes = slurp(target);
        uint8_t header[44];
        buildWavHeader(header, 44100, 1, 6);
        assert(bytes.size() == 44 + 12 && std::memcmp(bytes.data(), header, 44) == 0);
        assert(std::memcmp(bytes.data(), "RIFF", 4) == 0 && std::memcmp(bytes.data() + 8, "WAVEfmt ", 8) == 0);
        assert(sampleAt(bytes, 0) == 0 && sampleAt(bytes, 1) == 32767 && sampleAt(bytes, 2) == -32767);
        assert(sampleAt(bytes, 4) == 32767 && sampleAt(bytes, 5) == -32767 && "clamped, never wrapped");

        // A second take over the first replaces it whole; a discarded one leaves it.
        assert(w.open(target, 44100, 1, error));
        w.write(samples, 2);
        w.discard();
        assert(slurp(target).size() == 44 + 12 && siblings(dir) == 1);
        std::printf("[1] wav file: header, clamp, publish on close, discard\n");
    }

    // ---- 2: the ring ----------------------------------------------------------
    {
        AudioCaptureRing ring(8);
        const float a[6] = {1, 2, 3, 4, 5, 6};
        ring.push(a, 6);
        ring.push(a, 6);                         // only 2 fit: 4 dropped, counted
        assert(ring.droppedSamples() == 4);
        const fs::path target = dir / fsPath("ring.wav");
        WavFileWriter w;
        std::string error;
        assert(w.open(target, 8000, 1, error));
        assert(ring.drainTo(w) == 8);
        ring.push(a, 6);                         // wraps the buffer end
        assert(ring.drainTo(w) == 6 && w.framesWritten() == 14);
        ring.push(a, 3);
        ring.discard();
        assert(ring.drainTo(w) == 0);
        assert(w.close(error));
        std::printf("[2] capture ring: wrap, drop-and-count, discard\n");
    }

    // ---- 3: cycles to samples, exactly ----------------------------------------
    {
        const double clock = 1022727.0;
        CycleSampleClock sliced(44100, clock), whole(44100, clock);
        uint64_t total = 0;
        for (int frame = 0; frame < 600; ++frame) total += sliced.advance(17062);
        assert(total == whole.advance(17062ull * 600) && "the slicing does not change the count");
        assert(total == static_cast<uint64_t>(17062.0L * 600 * 44100 / clock));
        std::printf("[3] sample clock: %llu samples for 600 frames, whatever the slicing\n",
                    static_cast<unsigned long long>(total));
    }

    // ---- 4: a take through the device -------------------------------------------
    {
        const fs::path target = dir / fsPath("device.wav");
        AudioDevice device(/*initializeHardware=*/false);
        Constant source;
        device.addSource(&source);
        std::string error;
        std::vector<float> out(512);
        device.mixSources(out.data(), 512);      // before the take: not recorded
        assert(device.startRecording(utf8(target), error));
        assert(!device.startRecording(utf8(target), error) && "one take at a time");
        for (int i = 0; i < 10; ++i) {
            device.mixSources(out.data(), 512);
            device.maintain(static_cast<double>(i) * 0.01);
        }
        device.setMasterVolume(0.5f);            // what is recorded is what is PLAYED
        for (int i = 0; i < 10; ++i) device.mixSources(out.data(), 512);
        assert(device.stopRecording(error));
        assert(!device.isRecording() && device.recordingDroppedSamples() == 0);
        device.removeSource(&source);

        const std::vector<uint8_t> bytes = slurp(target);
        assert(bytes.size() == 44 + 20 * 512 * 2);
        assert(sampleAt(bytes, 100) == 16384 && "0.5 at unity gain");
        assert(sampleAt(bytes, 20 * 512 - 1) == 8192 && "0.25 after the master volume");
        std::printf("[4] device take: %zu frames, post-master\n", (bytes.size() - 44) / 2);
    }

    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("wav_recorder_smoke: OK\n");
    return 0;
}
