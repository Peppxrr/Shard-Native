// Re-encodes the video track of a plan at a constant frame rate:
// decode -> scale -> encode, each on its own thread.
#pragma once

#include "encoders.h"
#include "ff.h"
#include "shard/media/timeline.h"

#include <functional>
#include <string>
#include <vector>

namespace shard::exporter {

// From the fastest to the one that always works.
enum class RenderPath {
  Gpu,            // decoded, scaled and encoded without leaving the GPU
  HardwareDecode, // decoded on the GPU, the rest through system memory
  Software,       // decoded on the CPU
};
const char* pathName(RenderPath path); // "gpu" | "hwdecode" | "software"

struct RenderJob {
  std::string input;
  std::vector<media::TimelinePiece> pieces; // from 0 to the export's length
  AVRational frameRate{60, 1};
  int64_t frames = 0;
  Size size;
  std::string encoder;
  int bitrateKbps = 0;
  bool quality = true;
  RenderPath path = RenderPath::Software;
  ff::BufferRef device; // decoding device for the first two paths
};

struct RenderEvents {
  // The encoder's parameters are known. Comes before the first packet.
  std::function<bool(const AVCodecContext&, std::string& error)> opened;
  // Times in 1 / frameRate. False with an empty `error` stops early.
  std::function<bool(AVPacket&, std::string& error)> packet;
  std::function<bool()> cancelled;
};

enum class RenderResult {
  Done,
  Stopped, // cancelled, or `packet` had enough
  Failed,
  EncoderFailed, // the encoder itself does not work
};

RenderResult renderVideo(const RenderJob& job, const RenderEvents& events, std::string& error);

} // namespace shard::exporter
