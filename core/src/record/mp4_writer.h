// In-process MP4 muxing with libavformat, instead of OBS's obs-ffmpeg-mux
// helper process.
#pragma once

#include "media/packet.h"

#include <cstdint>
#include <memory>
#include <string>

namespace shard {

class Mp4Writer {
public:
  enum class Mode {
    // Whole clip from memory: regular MP4, faststart not required, with an edit
    // list hiding decode-only (negative timestamp) video preroll.
    Clip,
    // Live recording: frag_keyframe+empty_moov, playable after a crash.
    Fragmented,
  };

  static std::unique_ptr<Mp4Writer> create();
  virtual ~Mp4Writer() = default;

  // `originUs` (media clock) becomes presentation time zero. Audio stream
  // titles come from format.audio[i].title. The path is UTF-8.
  virtual bool open(const std::string& path, const MediaFormat& format, Mode mode, int64_t originUs,
                    std::string& error) = 0;
  // Packets of all streams in any interleaving; per stream in dts order.
  virtual bool write(const EncodedPacket& packet, std::string& error) = 0;
  // Writes the trailer and closes the file.
  virtual bool finish(std::string& error) = 0;
};

} // namespace shard
