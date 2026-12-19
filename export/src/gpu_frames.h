// Pictures that stay on the GPU between decoder and encoder: scaling, black
// filler and sharing them with the encoder. Implemented in windows/; Linux has
// no path without a detour through system memory yet.
#pragma once

#include "encoders.h"
#include "ff.h"

#include <memory>
#include <string>

namespace shard::exporter {

class GpuFrames {
public:
  // Null with `error` when this encoder cannot take pictures from `device`.
  static std::unique_ptr<GpuFrames> create(const ff::BufferRef& device, const std::string& encoder, Size size,
                                           std::string& error);
  virtual ~GpuFrames() = default;

  // What scale() and black() return, for opening the encoder.
  virtual AVPixelFormat format() const = 0;
  virtual const ff::BufferRef& pool() const = 0;
  // Whether the encoder also takes decoder pictures of the right size as they are.
  virtual bool takesDecoderFrames() const = 0;

  virtual ff::FramePtr scale(const AVFrame& source, std::string& error) = 0;
  virtual ff::FramePtr black(std::string& error) = 0;
};

} // namespace shard::exporter
