// Shader parameters of one drawn quad: where a layer lands on the canvas, which
// part of the texture it shows and how its colours are read. Shared by the
// Direct3D and OpenGL compositors, so both place and convert pictures alike.
#pragma once

#include "compositor/color_levels.h"
#include "compositor/compositor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>

namespace shard {

// Direct3D conventions: clip space y points up, texture v points down. The
// field order is the constant buffer of compose.hlsl.
struct DrawConstants {
  float dst[4];      // clip space: left, top, right, bottom
  float uv[4];       // source uv at those corners
  float uvBounds[4]; // sampling never leaves the crop
  float outTexel[2]; // source uv covered by one output pixel
  uint32_t mode;     // 0 sRGB, 1 scRGB, 2 HDR10 PQ
  uint32_t taps;
  float levels;
  float pad[3];
};
static_assert(sizeof(DrawConstants) == 80);

inline bool coversCanvas(const CaptureRect& rect, CaptureSize canvas)
{
  constexpr float kTolerance = 0.5f;
  return rect.x <= kTolerance && rect.y <= kTolerance &&
         rect.x + rect.width >= static_cast<float>(canvas.width) - kTolerance &&
         rect.y + rect.height >= static_cast<float>(canvas.height) - kTolerance;
}

inline DrawConstants fullCopy(CaptureSize output)
{
  DrawConstants c{};
  const float dst[4] = {-1, 1, 1, -1}, uv[4] = {0, 0, 1, 1};
  std::memcpy(c.dst, dst, sizeof(dst));
  std::memcpy(c.uv, uv, sizeof(uv));
  std::memcpy(c.uvBounds, uv, sizeof(uv));
  c.outTexel[0] = 1.0f / static_cast<float>(output.width);
  c.outTexel[1] = 1.0f / static_cast<float>(output.height);
  c.taps = 1;
  return c;
}

inline DrawConstants constantsFor(const DrawLayer& layer, CaptureSize canvas, CaptureSize output, bool fillOutput)
{
  const SourceFrame& frame = layer.frame;
  DrawConstants c{};
  if (fillOutput) {
    const float dst[4] = {-1, 1, 1, -1};
    std::memcpy(c.dst, dst, sizeof(dst));
  } else {
    const float w = static_cast<float>(canvas.width), h = static_cast<float>(canvas.height);
    c.dst[0] = layer.rect.x / w * 2 - 1;
    c.dst[1] = 1 - layer.rect.y / h * 2;
    c.dst[2] = (layer.rect.x + layer.rect.width) / w * 2 - 1;
    c.dst[3] = 1 - (layer.rect.y + layer.rect.height) / h * 2;
  }
  const float width = static_cast<float>(frame.width), height = static_cast<float>(frame.height);
  const float left = static_cast<float>(layer.crop.left), top = static_cast<float>(layer.crop.top);
  const float right = width - static_cast<float>(layer.crop.right);
  const float bottom = height - static_cast<float>(layer.crop.bottom);
  float v0 = top / height, v1 = bottom / height;
  c.uv[0] = left / width;
  c.uv[2] = right / width;
  if (frame.flipY) {
    v0 = 1 - v0;
    v1 = 1 - v1;
  }
  c.uv[1] = v0;
  c.uv[3] = v1;
  c.uvBounds[0] = (left + 0.5f) / width;
  c.uvBounds[2] = (right - 0.5f) / width;
  c.uvBounds[1] = std::min(v0, v1) + 0.5f / height;
  c.uvBounds[3] = std::max(v0, v1) - 0.5f / height;
  const float outWidth =
      std::max(1.0f, layer.rect.width * static_cast<float>(output.width) / static_cast<float>(canvas.width));
  const float outHeight =
      std::max(1.0f, layer.rect.height * static_cast<float>(output.height) / static_cast<float>(canvas.height));
  c.outTexel[0] = (c.uv[2] - c.uv[0]) / outWidth;
  c.outTexel[1] = (v1 - v0) / outHeight;
  const float shrink = std::max((right - left) / outWidth, (bottom - top) / outHeight);
  c.taps = shrink <= 2.01f ? 1u : std::min(4u, static_cast<uint32_t>(std::ceil(shrink / 2)));
  switch (frame.colorSpace) {
    case gpu::ColorSpace::Scrgb:
      c.mode = 1;
      c.levels = kScrgbToCanvas;
      break;
    case gpu::ColorSpace::Hdr10Pq:
      c.mode = 2;
      c.levels = kPqToCanvas;
      break;
    default: break;
  }
  return c;
}

// The mouse pointer of a layer; nullopt when the crop leaves nothing of it.
inline std::optional<DrawConstants> cursorConstants(const DrawLayer& layer, CaptureSize canvas)
{
  const CursorOverlay& cursor = layer.frame.cursor;
  const float visibleWidth =
      static_cast<float>(layer.frame.width) - static_cast<float>(layer.crop.left + layer.crop.right);
  const float visibleHeight =
      static_cast<float>(layer.frame.height) - static_cast<float>(layer.crop.top + layer.crop.bottom);
  if (visibleWidth <= 0 || visibleHeight <= 0)
    return std::nullopt;
  const float sx = layer.rect.width / visibleWidth, sy = layer.rect.height / visibleHeight;
  const float x = layer.rect.x + (static_cast<float>(cursor.x) - static_cast<float>(layer.crop.left)) * sx;
  const float y = layer.rect.y + (static_cast<float>(cursor.y) - static_cast<float>(layer.crop.top)) * sy;
  const float w = static_cast<float>(canvas.width), h = static_cast<float>(canvas.height);
  DrawConstants c{};
  c.dst[0] = x / w * 2 - 1;
  c.dst[1] = 1 - y / h * 2;
  c.dst[2] = (x + static_cast<float>(cursor.width) * sx) / w * 2 - 1;
  c.dst[3] = 1 - (y + static_cast<float>(cursor.height) * sy) / h * 2;
  c.uv[2] = c.uv[3] = c.uvBounds[2] = c.uvBounds[3] = 1;
  c.taps = 1;
  return c;
}

} // namespace shard
