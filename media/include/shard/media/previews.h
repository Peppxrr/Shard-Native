// Stills and waveforms for the library and timeline.
// All calls block; run them on a worker. `cancelled` is polled.
#pragma once

#include "shard/media/types.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace shard::media {

struct Image {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> bgra; // width * height * 4, opaque
};

using CancelFn = std::function<bool()>;

// Nearest decodable frame to `sec`, fitted inside maxWidth x maxHeight.
bool extractFrame(const std::string& path, double sec, int maxWidth, int maxHeight, Image& out, std::string& error,
                  const CancelFn& cancelled = {});

// Several frames in one pass over the file (sorted times): library hover
// scrubbing and the editor's filmstrip. `onFrame` runs on the calling thread.
bool extractFrames(const std::string& path, const std::vector<double>& secs, int maxWidth, int maxHeight,
                   const std::function<void(size_t index, Image&&)>& onFrame, std::string& error,
                   const CancelFn& cancelled = {});

bool writeJpeg(const Image& image, const std::string& path, int quality, std::string& error);
bool readImage(const std::string& path, Image& out, std::string& error);

// Peak amplitude per bucket (0..1) for one audio stream.
bool extractWaveform(const std::string& path, int streamIndex, int buckets, std::vector<float>& peaks,
                     std::string& error, const CancelFn& cancelled = {});

} // namespace shard::media
