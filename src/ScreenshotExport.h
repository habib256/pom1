// Pom1 Apple 1 Emulator
// Copyright (C) 2000-2026 Verhille Arnaud
//
// ScreenshotExport — a picture the user asked for: where it goes and what is
// in it. Pure (the first half) plus one function that writes the file.
//
// Three rules, each from a defect an emulator's screenshot key usually has:
//   * NUMBERED, never overwritten, and numbered past the HIGHEST existing
//     file — filling a hole left by a deleted picture puts today's capture in
//     the middle of last week's;
//   * the EMULATED image, before the CRT shader, the window chrome and the
//     interface zoom: 280 x 192, scaled by a whole factor so every dot stays a
//     square of pixels;
//   * written WHOLE or not at all (AtomicFile.h), through a UTF-8 path.

#ifndef POM1_SCREENSHOT_EXPORT_H
#define POM1_SCREENSHOT_EXPORT_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace pom1::screenshot {

/// The number in "<prefix>NNN.png" (three digits or more), or -1 when `name`
/// is not one of ours.
inline int numberOf(std::string_view name, std::string_view prefix)
{
    constexpr std::string_view ext = ".png";
    if (name.size() < prefix.size() + 3 + ext.size()) return -1;
    if (name.substr(0, prefix.size()) != prefix || name.substr(name.size() - ext.size()) != ext) return -1;
    const std::string_view digits = name.substr(prefix.size(), name.size() - prefix.size() - ext.size());
    int n = 0;
    for (char c : digits) {
        if (c < '0' || c > '9' || n > 99999999) return -1;
        n = n * 10 + (c - '0');
    }
    return n;
}

/// The name of the next picture given the files already there: one past the
/// highest number, 001 in an empty folder.
inline std::string nextName(const std::vector<std::string>& existing, std::string_view prefix)
{
    int most = 0;
    for (const std::string& name : existing) most = std::max(most, numberOf(name, prefix));
    char number[16];
    std::snprintf(number, sizeof number, "%03d", most + 1);
    return std::string(prefix) + number + ".png";
}

/// `src` (w x h, row-major) with every pixel made a k x k square, alpha forced
/// opaque. k is clamped to 1..8.
inline std::vector<uint32_t> scaled(const uint32_t* src, int w, int h, int k)
{
    k = k < 1 ? 1 : k > 8 ? 8 : k;
    std::vector<uint32_t> out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) *
                              static_cast<std::size_t>(k) * static_cast<std::size_t>(k));
    const std::size_t stride = static_cast<std::size_t>(w) * static_cast<std::size_t>(k);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t px = src[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)] | 0xFF000000u;
            for (int dy = 0; dy < k; ++dy)
                for (int dx = 0; dx < k; ++dx)
                    out[(static_cast<std::size_t>(y) * static_cast<std::size_t>(k) + static_cast<std::size_t>(dy)) * stride +
                        static_cast<std::size_t>(x) * static_cast<std::size_t>(k) + static_cast<std::size_t>(dx)] = px;
        }
    return out;
}

} // namespace pom1::screenshot

// ── The file ────────────────────────────────────────────────────────────────
// Not pure: it lists a folder and writes a PNG. Kept in this header (inline)
// so a window that saves a picture adds no source file to the build.
// stb_image_write's implementation lives in main_imgui.cpp, so this half is
// for the app only: a test that includes this header for the pure half above
// defines POM1_SCREENSHOT_EXPORT_PURE first.

#ifndef POM1_SCREENSHOT_EXPORT_PURE

#include "AtomicFile.h"
#include "Utf8Path.h"
#include "third_party/stb/stb_image_write.h"   // decl only

#include <filesystem>

namespace pom1::screenshot {

/// Save `rgba` (0xAABBGGRR, w x h, row 0 at the top) as the next numbered
/// picture of `folder`. On success `path` is what was written.
inline bool saveNumbered(const std::string& folder, std::string_view prefix, const uint32_t* rgba,
                         int w, int h, std::string& path, std::string& error)
{
    std::error_code ec;
    std::filesystem::create_directories(pom1::fsPath(folder), ec);
    std::vector<std::string> existing;
    for (const auto& entry : std::filesystem::directory_iterator(pom1::fsPath(folder), ec))
        existing.push_back(pom1::utf8(entry.path().filename()));
    std::vector<unsigned char> png;
    const auto sink = [](void* context, void* bytes, int size) {
        auto& out = *static_cast<std::vector<unsigned char>*>(context);
        const auto* from = static_cast<const unsigned char*>(bytes);
        out.insert(out.end(), from, from + size);
    };
    if (!stbi_write_png_to_func(sink, &png, w, h, 4, rgba, w * 4) || png.empty()) {
        error = "could not encode the picture";
        return false;
    }
    path = folder + "/" + nextName(existing, prefix);
    return pom1::writeFileAtomic(path, png.data(), png.size(), error);
}

} // namespace pom1::screenshot

#endif // POM1_SCREENSHOT_EXPORT_PURE

#endif // POM1_SCREENSHOT_EXPORT_H
