#ifndef ANIE_FORMAT_H
#define ANIE_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace anie {

// Renders a thumbnail from an AnimeEffects .anie project.
//
// The .anie format has no preview image. It embeds the original PSD/ORA layer
// bitmaps and an object tree describing their initial visibility, transforms,
// ordering and compositing. This function renders that frame without Qt,
// OpenGL, the project loader, or external image files.
//
// `maxSize` is the longest edge of the returned image, matching the
// IThumbnailProvider contract. The result is top-down, premultiplied BGRA with
// transparency, directly usable as a 32-bit HBITMAP.
//
// Returns false when the file is not a readable ANIMFX project. A valid
// project without embedded artwork yields a blank transparent image and returns
// true.
bool RenderThumbnail(
    const std::uint8_t* data,
    std::size_t size,
    int maxSize,
    std::vector<std::uint8_t>& bgra,
    int& outWidth,
    int& outHeight
) noexcept;

// Reads a file into memory. Refuses files larger than 512 MiB.
bool ReadFileBytes(const wchar_t* path, std::vector<std::uint8_t>& out) noexcept;

} // namespace anie

#endif // ANIE_FORMAT_H
