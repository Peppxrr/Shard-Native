// Pictures shared between processes and devices as DMA-BUFs. No OS headers:
// the choice of formats is tested on every platform.
#pragma once

#include <cstdint>
#include <string>

namespace shard::gpu {

// DRM_FORMAT_* codes (drm_fourcc.h). The letters name the channels from the
// most significant bit of a little-endian pixel, so XRGB8888 is B, G, R, x in
// memory.
constexpr uint32_t fourcc(char a, char b, char c, char d)
{
  return static_cast<uint32_t>(static_cast<unsigned char>(a)) | static_cast<uint32_t>(static_cast<unsigned char>(b)) << 8 |
         static_cast<uint32_t>(static_cast<unsigned char>(c)) << 16 |
         static_cast<uint32_t>(static_cast<unsigned char>(d)) << 24;
}

constexpr uint32_t kDrmXrgb8888 = fourcc('X', 'R', '2', '4');
constexpr uint32_t kDrmArgb8888 = fourcc('A', 'R', '2', '4');
constexpr uint32_t kDrmXbgr8888 = fourcc('X', 'B', '2', '4');
constexpr uint32_t kDrmAbgr8888 = fourcc('A', 'B', '2', '4');
constexpr uint32_t kDrmXrgb2101010 = fourcc('X', 'R', '3', '0');
constexpr uint32_t kDrmArgb2101010 = fourcc('A', 'R', '3', '0');
constexpr uint32_t kDrmXbgr2101010 = fourcc('X', 'B', '3', '0');
constexpr uint32_t kDrmAbgr2101010 = fourcc('A', 'B', '3', '0');
constexpr uint32_t kDrmXbgr16161616 = fourcc('X', 'B', '4', '8');
constexpr uint32_t kDrmAbgr16161616 = fourcc('A', 'B', '4', '8');
constexpr uint32_t kDrmXbgr16161616F = fourcc('X', 'B', '4', 'H');
constexpr uint32_t kDrmAbgr16161616F = fourcc('A', 'B', '4', 'H');
constexpr uint32_t kDrmR8 = fourcc('R', '8', ' ', ' ');
constexpr uint32_t kDrmGr88 = fourcc('G', 'R', '8', '8');
constexpr uint32_t kDrmRg88 = fourcc('R', 'G', '8', '8');

constexpr uint64_t kModifierLinear = 0;                    // DRM_FORMAT_MOD_LINEAR
constexpr uint64_t kModifierInvalid = (1ull << 56) - 1;    // DRM_FORMAT_MOD_INVALID: the layout is implied

// Bytes per pixel of the formats above; 0 for any other.
constexpr uint32_t drmBytesPerPixel(uint32_t format)
{
  switch (format) {
  case kDrmXrgb8888:
  case kDrmArgb8888:
  case kDrmXbgr8888:
  case kDrmAbgr8888:
  case kDrmXrgb2101010:
  case kDrmArgb2101010:
  case kDrmXbgr2101010:
  case kDrmAbgr2101010:
    return 4;
  case kDrmXbgr16161616:
  case kDrmAbgr16161616:
  case kDrmXbgr16161616F:
  case kDrmAbgr16161616F:
    return 8;
  case kDrmGr88:
  case kDrmRg88:
    return 2;
  case kDrmR8:
    return 1;
  default:
    return 0;
  }
}

constexpr int kMaxDmaBufPlanes = 4;

// One picture. The file descriptors stay owned by whoever made the struct.
struct DmaBufImage {
  struct Plane {
    int fd = -1;
    uint32_t offset = 0;
    uint32_t stride = 0;
  };
  uint32_t width = 0, height = 0;
  uint32_t format = 0; // DRM fourcc
  uint64_t modifier = kModifierInvalid;
  int planeCount = 0;
  Plane planes[kMaxDmaBufPlanes];
};

// "XR24", for logs.
inline std::string fourccName(uint32_t format)
{
  std::string out;
  for (int shift = 0; shift < 32; shift += 8) {
    const char c = static_cast<char>(format >> shift & 0xff);
    out += c > ' ' && c < 127 ? c : ' ';
  }
  return out;
}

} // namespace shard::gpu
