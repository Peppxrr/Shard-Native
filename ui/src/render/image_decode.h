// Decoding image files with the FFmpeg libraries the app ships anyway. Safe to
// call from worker threads.
#pragma once

#include "render/renderer.h"

#include <cstddef>
#include <string>

namespace shard::ui {

enum class ImageFit {
  Cover,   // at least as large as the box on both sides
  Contain, // as large as fits into the box
};

// PNG, JPEG, WebP and the first picture of a GIF, as premultiplied RGBA. With a
// box the picture is scaled down to it, never up; a JPEG is already decoded at
// a fraction of its size then.
bool decodeImage(const void* data, size_t size, PixelImage& out, int boxWidth = 0, int boxHeight = 0, ImageFit fit = ImageFit::Cover);

// Opaque pictures only.
bool encodePng(const std::string& path, const PixelImage& image);

} // namespace shard::ui
