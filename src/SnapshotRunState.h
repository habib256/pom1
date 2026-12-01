// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// SnapshotRunState — was the machine running when the snapshot was taken?
//
// A snapshot taken while stopped on a breakpoint came back RUNNING: the file
// held the machine and not whether it was going. One optional section,
// `RUNSTATE`, at the very end of a snapshot FILE says so.
//
// It is the controller's, not Memory's: "running" is a property of the session,
// and the blobs the rewind timeline and the input movies take must not carry it
// (a rewind seek decides for itself, a movie always plays). Old readers skip an
// unknown section; a file without it loads as before, leaving the run state
// alone. Pure: bytes in, bytes out. Pinned by `snapshot_run_state_smoke`.

#ifndef POM1_SNAPSHOT_RUN_STATE_H
#define POM1_SNAPSHOT_RUN_STATE_H

#include "SnapshotIO.h"

#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace pom1 {

inline constexpr char kRunStateSection[] = "RUNSTATE";
/// name, u32 length (= 1), one byte.
inline constexpr std::size_t kRunStateBytes = kSectionNameLen + 4 + 1;

/// Append the section to a complete snapshot blob.
inline void appendRunState(std::vector<uint8_t>& blob, bool running)
{
    uint8_t section[kRunStateBytes] = {};
    std::memcpy(section, kRunStateSection, std::min(sizeof kRunStateSection - 1, kSectionNameLen));
    section[kSectionNameLen] = 1;                       // little-endian length
    section[kSectionNameLen + 4] = running ? 1 : 0;
    blob.insert(blob.end(), section, section + kRunStateBytes);
}

/// The run state a snapshot file carries, when it carries one. It is always
/// the last section, so the tail is all there is to look at.
inline std::optional<bool> readRunState(const std::vector<uint8_t>& blob)
{
    if (blob.size() < kRunStateBytes) return std::nullopt;
    const uint8_t* tail = blob.data() + blob.size() - kRunStateBytes;
    uint8_t expected[kSectionNameLen] = {};
    std::memcpy(expected, kRunStateSection, std::min(sizeof kRunStateSection - 1, kSectionNameLen));
    if (std::memcmp(tail, expected, kSectionNameLen) != 0) return std::nullopt;
    if (tail[kSectionNameLen] != 1 || tail[kSectionNameLen + 1] || tail[kSectionNameLen + 2] ||
        tail[kSectionNameLen + 3])
        return std::nullopt;
    return tail[kSectionNameLen + 4] != 0;
}

} // namespace pom1

#endif // POM1_SNAPSHOT_RUN_STATE_H
