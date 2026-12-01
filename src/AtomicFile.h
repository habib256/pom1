// Pom1 Apple 1 Emulator
// Copyright (C) 2026 VERHILLE Arnaud
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//
// Reduced from POM2's src/AtomicFileReplace.h, same author, same licence.

// AtomicFile — the one way POM1 replaces a file the user owns.
//
// A disk image, a ROM, a snapshot, a movie: each is the user's ONLY copy, and
// each used to be written by truncating it in place. A full disk, a crash or a
// yanked USB stick in the middle left a short file where a good one had been —
// and, for the 1541, an `00, OK` to the program that had asked for the SAVE.
//
//   std::string error;
//   if (!pom1::writeFileAtomic(path, bytes.data(), bytes.size(), error)) ...
//
// The bytes go to a sibling temporary whose name is unique to this process and
// this call (two POM1 on one image used to truncate each other's
// `<name>.tmp`), the stream is CLOSED and then checked — a buffered write
// reports ENOSPC at the close, not at the write — the data is flushed, and one
// rename publishes it. On any failure the temporary is removed and the
// original is untouched.
//
// No <windows.h> here: this header is included by device sources, and that
// header's macros (`near`, `ERROR`, …) are not theirs to absorb. The CRT's
// `_commit` and std::filesystem::rename (MoveFileExW with REPLACE_EXISTING
// under MSVC) are enough.
#ifndef POM1_ATOMIC_FILE_H
#define POM1_ATOMIC_FILE_H

#include "Utf8Path.h"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#ifdef _WIN32
#  include <io.h>        // _commit, _fileno
#  include <process.h>   // _getpid
#else
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace pom1 {

/// The suffix every temporary carries; `.gitignore` knows it.
inline constexpr const char* kTempSiblingSuffix = ".pom1tmp";

/// A rename does not follow links: renaming over a symlinked target REPLACES
/// the link with a regular file. Nobody symlinks a path to have it replaced,
/// so write to what it points at — and put the temporary next to THAT, or the
/// rename crosses a filesystem and fails forever.
inline std::filesystem::path resolveReplaceTarget(const std::filesystem::path& to)
{
    std::error_code ec;
    if (!std::filesystem::is_symlink(std::filesystem::symlink_status(to, ec)) || ec)
        return to;
    const std::filesystem::path real = std::filesystem::weakly_canonical(to, ec);
    return (ec || real.empty()) ? to : real;
}

/// A sibling temporary path unique to this process and this call.
inline std::filesystem::path tempSiblingPath(const std::filesystem::path& target)
{
    static std::atomic<unsigned long long> counter{0};
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(::_getpid());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    // Appended to the path itself, never through its narrow string (Utf8Path.h).
    std::filesystem::path temporary = resolveReplaceTarget(target);
    temporary += "." + std::to_string(pid) + "-" +
                 std::to_string(counter.fetch_add(1) + 1) + kTempSiblingSuffix;
    return temporary;
}

/// Push a file's contents to stable storage. False only on a REAL I/O failure;
/// a filesystem that cannot honour the request (network mounts, Emscripten's
/// MEMFS) reports success — failing a save over a missing guarantee would be
/// worse than saving without it.
inline bool syncFileContents(const std::filesystem::path& p, std::error_code& ec)
{
    ec.clear();
#if defined(__EMSCRIPTEN__)
    (void)p;
    return true;
#elif defined(_WIN32)
    // "r+b": _commit needs a handle open for writing. A file we cannot reopen
    // that way (read-only attribute, sharing) is a guarantee we cannot give,
    // not a failed write.
    std::FILE* f = ::_wfsopen(p.c_str(), L"r+b", _SH_DENYNO);
    if (!f) return true;
    const int rc = ::_commit(::_fileno(f));
    const int saved = errno;
    std::fclose(f);
    if (rc == 0 || saved == EBADF || saved == EINVAL) return true;
    ec = std::error_code(saved, std::generic_category());
    return false;
#else
    const int fd = ::open(p.c_str(), O_RDONLY);
    if (fd < 0) {
        ec = std::error_code(errno, std::generic_category());
        return false;
    }
    int rc;
    do { rc = ::fsync(fd); } while (rc != 0 && errno == EINTR);
    const int saved = (rc == 0) ? 0 : errno;
    ::close(fd);
    if (rc == 0) return true;
    if (saved == EINVAL || saved == ENOTSUP || saved == EOPNOTSUPP ||
        saved == EBADF || saved == EROFS)
        return true;
    ec = std::error_code(saved, std::generic_category());
    return false;
#endif
}

/// Flush the directory entry a freshly renamed file lives in. Best-effort:
/// plenty of filesystems refuse fsync on a directory, and none of those
/// refusals make the data flush any less valid.
inline void syncParentDirectory(const std::filesystem::path& p) noexcept
{
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
    (void)p;
#else
    const std::filesystem::path dir =
        p.has_parent_path() ? p.parent_path() : std::filesystem::path(".");
    const int fd = ::open(dir.c_str(), O_RDONLY);
    if (fd < 0) return;
    int rc;
    do { rc = ::fsync(fd); } while (rc != 0 && errno == EINTR);
    (void)rc;
    ::close(fd);
#endif
}

/// Publish `from` over `to`: flush, carry the original's permissions across,
/// rename, flush the directory. `from` is left in place on failure.
inline bool replaceFileAtomic(const std::filesystem::path& from,
                              const std::filesystem::path& to, std::error_code& ec)
{
    if (!syncFileContents(from, ec)) return false;
    const std::filesystem::path dest = resolveReplaceTarget(to);
    std::error_code permEc;
    const auto perms = std::filesystem::status(dest, permEc).permissions();
    if (!permEc && perms != std::filesystem::perms::unknown) {
        std::error_code ignored;
        std::filesystem::permissions(from, perms, ignored);
    }
    std::filesystem::rename(from, dest, ec);
    if (ec) return false;
    syncParentDirectory(dest);
    return true;
}

/// Replace (or create) `path` with `length` bytes, all or nothing.
inline bool writeFileAtomic(const std::filesystem::path& path, const void* bytes,
                            std::size_t length, std::error_code& ec)
{
    ec.clear();
    const std::filesystem::path tmp = tempSiblingPath(path);
    std::error_code ignored;
    // The name is ours by construction: anything already there is debris, or a
    // link planted to redirect the write. remove() takes the link, not its target.
    std::filesystem::remove(tmp, ignored);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            ec = std::make_error_code(std::errc::io_error);
            return false;
        }
        if (length > 0)
            f.write(static_cast<const char*>(bytes), static_cast<std::streamsize>(length));
        f.close();                       // the buffered tail is written HERE
        if (f.fail()) {
            ec = std::make_error_code(std::errc::io_error);
            std::filesystem::remove(tmp, ignored);
            return false;
        }
    }
    if (!replaceFileAtomic(tmp, path, ec)) {
        std::filesystem::remove(tmp, ignored);
        return false;
    }
    return true;
}

/// `path` if nothing is there, else `stem_2.ext`, `stem_3.ext`, … — for a file
/// POM1 names itself (a movie take stamped to the second): a second take in
/// the same second must not replace the first.
inline std::filesystem::path freshSiblingPath(const std::filesystem::path& path)
{
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::symlink_status(path, ec))) return path;
    for (int n = 2; n < 10000; ++n) {
        std::filesystem::path candidate = path.parent_path() / path.stem();
        candidate += "_" + std::to_string(n);
        candidate += path.extension();
        if (!std::filesystem::exists(std::filesystem::symlink_status(candidate, ec)))
            return candidate;
    }
    return path;
}

/// The same on a UTF-8 path, with a message a status line can show.
inline bool writeFileAtomic(const std::string& utf8Path, const void* bytes,
                            std::size_t length, std::string& error)
{
    std::error_code ec;
    if (writeFileAtomic(fsPath(utf8Path), bytes, length, ec)) return true;
    error = "Cannot write " + utf8Path + ": " + ec.message();
    return false;
}

}  // namespace pom1

#endif  // POM1_ATOMIC_FILE_H
