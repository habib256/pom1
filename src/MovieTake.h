// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// MovieTake — put a finished input movie on disk, and say what happened.
//
// One function, because there are three ways a recording ends and they must
// not differ in what they leave behind: the user stops it, the machine closes
// it (a reset, a load… — MovieCoordinator.h), or POM1 quits while it runs. The
// last one used to lose the take: the window's destructor flushed --save-tape
// and nothing else.
//
// The file is whole or absent (AtomicFile.h) and never replaces an earlier
// take: the name is stamped to the second, and a second take in that second
// gets its own.

#ifndef POM1_MOVIE_TAKE_H
#define POM1_MOVIE_TAKE_H

#include "AtomicFile.h"
#include "Logger.h"
#include "Utf8Path.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace pom1::movie {

/// Write `bytes` as `<directory>/<filename>` (or `<stem>_2`, `_3`…). Returns
/// the sentence for the status bar, also logged; `note`, when there is one, is
/// why the recording ended, and comes first.
inline std::string saveTake(const std::vector<uint8_t>& bytes, const std::string& directory,
                            const std::string& filename, const std::string& note = {})
{
    const std::filesystem::path dir = fsPath(directory.empty() ? "." : directory);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string path = utf8(freshSiblingPath(dir / fsPath(filename)));
    std::string error;
    const bool saved = writeFileAtomic(path, bytes.data(), bytes.size(), error);
    const std::string message = (note.empty() ? std::string() : note + " - ") +
                                (saved ? "input movie saved: " + path : "error: " + error);
    if (saved) log().info("Movie", message);
    else       log().error("Movie", message);
    return message;
}

} // namespace pom1::movie

#endif // POM1_MOVIE_TAKE_H
