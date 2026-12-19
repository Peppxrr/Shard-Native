// Platform-neutral texture descriptions passed from capture sources to the
// compositor.
#pragma once

#include <cstdint>

namespace shard::gpu {

// How a source's pixel values map to light. The compositor converts every
// source to the Rec.709 SDR canvas.
enum class ColorSpace : uint8_t {
  Srgb,   // 8-bit or 10-bit sRGB-encoded SDR
  Scrgb,  // linear FP16, 1.0 = 80 nits
  Hdr10Pq // Rec.2020 primaries, SMPTE 2084 (PQ)
};

// Non-owning handle valid on the render thread only.
// Windows: ID3D11ShaderResourceView*. Linux: GL texture name.
struct TextureView {
  void* handle = nullptr;
  explicit operator bool() const { return handle != nullptr; }
};

} // namespace shard::gpu
