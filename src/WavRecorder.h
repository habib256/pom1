// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// WavRecorder — the mixed audio bus, recorded to a WAV file.
//
// Ported from POM2's `src/WavRecorder.{h,cpp}` (same author), MONO: POM1's bus
// has one channel. Three pieces, because the bus is mixed on the REALTIME
// audio thread, where a file write (or a lock a writer could hold) is a
// dropout:
//
//   AudioCaptureRing  single-producer single-consumer ring, allocated once.
//                     `AudioDevice::mixSources` pushes the post-master,
//                     post-clamp samples it just produced — what the speakers
//                     get. A full ring drops samples and counts them; it never
//                     blocks or allocates.
//   WavFileWriter     16-bit PCM, streamed to a temporary SIBLING of the
//                     target and published under the real name only on
//                     `close()` (the header's sizes patched first), so a crash
//                     mid-take never leaves a truncated file under the user's
//                     name. If publishing fails, the take is KEPT under a new
//                     name — never over an earlier take — and the error says
//                     where.
//   CycleSampleClock  emulated cycles → output samples, carried exactly, so a
//                     headless export pulls the samples of each video frame
//                     and the file's length is the run's length to the sample
//                     (`--movie-wav`).
//
// The commit point is `pom1::replaceFileAtomic` (AtomicFile.h): flush, rename,
// flush the directory. Header-only on purpose: it rides in every binary that
// already compiles AudioDevice, with no second source list to keep in step.

#ifndef POM1_WAV_RECORDER_H
#define POM1_WAV_RECORDER_H

#include "AtomicFile.h"
#include "Utf8Path.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace pom1 {

/// The canonical 44-byte RIFF/WAVE header for 16-bit PCM — exposed so a test
/// can check a written file against it. A take past 4 GB saturates the sizes.
inline void buildWavHeader(uint8_t out[44], uint32_t rate, int channels, uint64_t frames)
{
    const uint64_t dataBytes64 = frames * static_cast<uint64_t>(channels) * 2u;
    const uint32_t dataBytes = dataBytes64 > 0xFFFFFFFFull - 36u ? 0xFFFFFFFFu - 36u
                                                                 : static_cast<uint32_t>(dataBytes64);
    const auto u32 = [&out](int at, uint32_t v) {
        for (int i = 0; i < 4; ++i) out[at + i] = static_cast<uint8_t>(v >> (8 * i));
    };
    const auto u16 = [&out](int at, uint32_t v) {
        out[at] = static_cast<uint8_t>(v); out[at + 1] = static_cast<uint8_t>(v >> 8);
    };
    const char* tags = "RIFF....WAVEfmt ";
    for (int i = 0; i < 16; ++i) out[i] = static_cast<uint8_t>(tags[i]);
    u32(4, 36u + dataBytes);
    u32(16, 16); u16(20, 1); u16(22, static_cast<uint32_t>(channels));
    u32(24, rate); u32(28, rate * static_cast<uint32_t>(channels) * 2u);
    u16(32, static_cast<uint32_t>(channels) * 2u); u16(34, 16);
    out[36] = 'd'; out[37] = 'a'; out[38] = 't'; out[39] = 'a';
    u32(40, dataBytes);
}

class WavFileWriter
{
public:
    WavFileWriter() = default;
    WavFileWriter(const WavFileWriter&) = delete;
    WavFileWriter& operator=(const WavFileWriter&) = delete;
    ~WavFileWriter() { discard(); }

    /// Start a 16-bit PCM file. False with `error` set on failure.
    bool open(const std::filesystem::path& path, uint32_t sampleRate, int channels,
              std::string& error)
    {
        discard();
        target_ = path;
        temp_ = tempSiblingPath(path);
        std::error_code ignored;
        std::filesystem::remove(temp_, ignored);
        file_ = fopenUtf8(utf8(temp_), "wb");
        if (!file_) { error = "cannot create " + utf8(temp_); return false; }
        rate_ = sampleRate; channels_ = channels; frames_ = 0; writeFailed_ = false;
        uint8_t header[44] = {};                 // patched on close()
        writeFailed_ = std::fwrite(header, 1, sizeof header, file_) != sizeof header;
        return true;
    }
    bool isOpen() const { return file_ != nullptr; }

    /// Interleaved float frames in [-1, 1]; clamped and rounded to 16 bits.
    void write(const float* interleaved, std::size_t frames)
    {
        if (!file_ || !interleaved || frames == 0) return;
        const std::size_t samples = frames * static_cast<std::size_t>(channels_);
        scratch_.resize(samples * 2);
        for (std::size_t i = 0; i < samples; ++i) {
            const float c = std::max(-1.0f, std::min(1.0f, interleaved[i]));
            const int v = static_cast<int>(c * 32767.0f + (c >= 0.0f ? 0.5f : -0.5f));
            scratch_[i * 2]     = static_cast<uint8_t>(v & 0xFF);
            scratch_[i * 2 + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        }
        if (std::fwrite(scratch_.data(), 1, scratch_.size(), file_) != scratch_.size())
            writeFailed_ = true;
        frames_ += frames;
    }

    /// Patch the header, close, and publish under the name given to open().
    /// False with `error` set; when the take could not be published it is
    /// kept under a fresh name, and `error` names the file.
    bool close(std::string& error)
    {
        if (!file_) { error = "no recording in progress"; return false; }
        uint8_t header[44];
        buildWavHeader(header, rate_, channels_, frames_);
        bool ok = !writeFailed_ && std::fseek(file_, 0, SEEK_SET) == 0 &&
                  std::fwrite(header, 1, sizeof header, file_) == sizeof header;
        ok = (std::fclose(file_) == 0) && ok;    // the buffered tail is written HERE
        file_ = nullptr;
        std::error_code ec;
        if (!ok) {
            std::filesystem::remove(temp_, ec);
            error = "write failed for " + utf8(target_) + " (disk full?)";
            return false;
        }
        if (replaceFileAtomic(temp_, target_, ec)) return true;
        // Could not publish: keep the take, never over an earlier one.
        std::filesystem::path kept = target_;
        kept += ".unsaved.wav";
        kept = freshSiblingPath(kept);
        std::error_code renameEc;
        std::filesystem::rename(temp_, kept, renameEc);
        error = "cannot write " + utf8(target_) + ": " + ec.message() + " - the take is in " +
                utf8(renameEc ? temp_ : kept);
        return false;
    }
    /// Drop the take: nothing appears under the target name.
    void discard()
    {
        if (!file_) return;
        std::fclose(file_);
        file_ = nullptr;
        std::error_code ignored;
        std::filesystem::remove(temp_, ignored);
    }

    uint64_t framesWritten() const { return frames_; }
    uint32_t sampleRate() const { return rate_; }
    const std::filesystem::path& target() const { return target_; }

private:
    std::FILE* file_ = nullptr;
    std::filesystem::path target_, temp_;
    uint32_t rate_ = 0;
    int      channels_ = 1;
    uint64_t frames_ = 0;
    bool     writeFailed_ = false;
    std::vector<uint8_t> scratch_;
};

/// Mono SPSC capture ring: the audio thread pushes, one other thread drains.
class AudioCaptureRing
{
public:
    /// `capacitySamples` of mono float, allocated here and only here.
    explicit AudioCaptureRing(std::size_t capacitySamples)
        : buf_(capacitySamples, 0.0f), capacity_(capacitySamples) {}

    /// Audio thread. Never blocks, never allocates.
    void push(const float* samples, int count) noexcept
    {
        if (!samples || count <= 0 || capacity_ == 0) return;
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t room = capacity_ - (head - tail);
        const std::size_t n = std::min<std::size_t>(static_cast<std::size_t>(count), room);
        for (std::size_t i = 0; i < n; ++i)
            buf_[(head + i) % capacity_] = samples[i];
        head_.store(head + n, std::memory_order_release);
        if (n < static_cast<std::size_t>(count))
            dropped_.fetch_add(static_cast<uint64_t>(count) - n, std::memory_order_relaxed);
    }

    /// Consumer thread: everything pushed so far, into the writer.
    std::size_t drainTo(WavFileWriter& writer)
    {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t head = head_.load(std::memory_order_acquire);
        std::size_t done = 0;
        while (tail + done < head) {
            const std::size_t at = (tail + done) % capacity_;
            const std::size_t run = std::min(head - (tail + done), capacity_ - at);
            writer.write(&buf_[at], run);
            done += run;
        }
        tail_.store(tail + done, std::memory_order_release);
        return done;
    }

    /// Consumer thread: forget what is pending (the start of a new take).
    void discard() { tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release); }

    uint64_t droppedSamples() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::vector<float> buf_;
    std::size_t capacity_;
    std::atomic<std::size_t> head_{0};        // samples written (producer)
    std::atomic<std::size_t> tail_{0};        // samples read (consumer)
    std::atomic<uint64_t> dropped_{0};
};

/// Emulated cycles → output samples, with the fraction carried from one call
/// to the next, so N calls produce exactly round-down(total × rate / clock)
/// samples whatever the slicing. A headless export asks it how many samples
/// one video frame owns.
class CycleSampleClock
{
public:
    CycleSampleClock(uint32_t sampleRate, double clockHz)
        : rate_(sampleRate), clockHz_(clockHz > 0.0 ? clockHz : 1.0) {}

    uint32_t advance(uint64_t cycles)
    {
        totalCycles_ += cycles;
        const uint64_t due = static_cast<uint64_t>(
            static_cast<long double>(totalCycles_) * rate_ / clockHz_);
        const uint64_t n = due - emitted_;
        emitted_ = due;
        return static_cast<uint32_t>(n);
    }

    uint64_t samplesEmitted() const { return emitted_; }

private:
    uint32_t rate_;
    double   clockHz_;
    uint64_t totalCycles_ = 0;
    uint64_t emitted_ = 0;
};

} // namespace pom1

#endif // POM1_WAV_RECORDER_H
