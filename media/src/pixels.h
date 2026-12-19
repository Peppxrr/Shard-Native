// Software frame conversions shared by previews, playback and export.
#pragma once

#include "ff.h"

#include "shard/media/previews.h"

#include <filesystem>
#include <string>

namespace shard::media {

std::filesystem::path pathFromUtf8(const std::string& path);

// Video without colour tags: HD material is BT.709 by convention, SD BT.601.
AVColorSpace effectiveColorSpace(const AVFrame& frame);

// Converts `source` (software frame) to `format` at width x height.
// `context` is reused between calls. Null with `error` on failure.
ff::FramePtr convertFrame(ff::SwsPtr& context, const AVFrame& source, AVPixelFormat format, int width, int height,
                          std::string& error, unsigned flags = SWS_BICUBIC, int threads = 1);

// Downloads hardware frames; software frames are referenced as they are.
ff::FramePtr toSystemMemory(const AVFrame& frame, std::string& error);

// Scales to fit inside maxWidth x maxHeight, never enlarging.
bool frameToImage(ff::SwsPtr& context, const AVFrame& frame, int maxWidth, int maxHeight, Image& out,
                  std::string& error);

} // namespace shard::media
