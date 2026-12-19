// Video encoders an export can use, with the old app's quality settings.
#pragma once

#include "ff.h"
#include "shard/export/protocol.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace shard::exporter {

namespace ff = media::ff;

// Looks up an export.encoder value; null for unknown ones.
const ExportEncoderInfo* findEncoder(const std::string& id);

// Encodes one small frame: drivers list encoders their GPU does not have.
bool encoderWorks(const std::string& id);

// Everything that works here, the GPU of the main display first.
std::vector<ExportEncoderInfo> detectEncoders();

// What "auto" tries in this order, ending with libx264.
std::vector<std::string> automaticEncoders();

struct VideoFormat {
  int width = 0;
  int height = 0;
  AVRational frameRate{60, 1};
  AVRational timeBase{1, 60};
  AVColorRange range = AVCOL_RANGE_UNSPECIFIED;
  AVColorSpace space = AVCOL_SPC_UNSPECIFIED;
  AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
  AVColorTransferCharacteristic transfer = AVCOL_TRC_UNSPECIFIED;
  AVChromaLocation chroma = AVCHROMA_LOC_UNSPECIFIED;
};

class VideoEncoder {
public:
  // `quality`: constant quality that never exceeds the bitrate by much;
  // otherwise the bitrate is the goal. `frames` is the pool of GPU pictures.
  // `extra` adds or replaces encoder options.
  bool open(const std::string& id, const VideoFormat& format, AVPixelFormat pixels, int bitrateKbps, bool quality,
            const ff::BufferRef& frames, const std::vector<std::pair<std::string, std::string>>& extra,
            std::string& error);
  // Null ends the stream. `packet` is called for everything that is ready; it
  // returns false to stop.
  bool encode(const AVFrame* frame, const std::function<bool(AVPacket&)>& packet, std::string& error);
  const AVCodecContext* context() const { return context_.get(); }

private:
  ff::CodecPtr context_;
};

// Fits inside the wanted height, never enlarges, and keeps both sides even.
struct Size {
  int width = 0;
  int height = 0;
  bool operator==(const Size&) const = default;
};
Size pickResolution(const std::string& mode, Size source);

} // namespace shard::exporter
