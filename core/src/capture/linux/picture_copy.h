// Copies a picture that belongs to somebody else into a texture of Shard's
// own, upright and cropped, so the memory can go back to its producer.
#pragma once

#include "capture/linux/desktop_stream.h"
#include "gpu/linux/egl_device.h"

#include <cstdint>
#include <string>

namespace shard::capture {

// Render thread; destroyed on any thread.
class PictureCopy {
public:
  explicit PictureCopy(gpu::EglDevice& device) : device_(device), gl_(device.gl()) {}
  ~PictureCopy();
  PictureCopy(const PictureCopy&) = delete;
  PictureCopy& operator=(const PictureCopy&) = delete;

  // Reads texture `from` as planned. False when the driver refused.
  bool copy(GLuint from, const FrameCopy& plan);
  // Uploads pixels of 4 bytes first.
  bool copy(const uint8_t* pixels, uint32_t stride, uint32_t drm, uint32_t width, uint32_t height,
            const FrameCopy& plan);

  GLuint texture() const { return picture_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

private:
  bool ensure(GLuint& texture, uint32_t& width, uint32_t& height, uint32_t wantedWidth, uint32_t wantedHeight);

  gpu::EglDevice& device_;
  const gpu::GlFunctions& gl_;
  GLuint program_ = 0;
  bool programFailed_ = false;
  GLuint picture_ = 0, upload_ = 0;
  uint32_t width_ = 0, height_ = 0;
  uint32_t uploadWidth_ = 0, uploadHeight_ = 0;
};

} // namespace shard::capture
