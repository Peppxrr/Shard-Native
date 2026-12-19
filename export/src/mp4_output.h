// The finished file: one H.264/HEVC/AV1 video track and at most one sound
// track, with the index at the front so it plays while it loads.
#pragma once

#include "audio_track.h"
#include "ff.h"

#include <cstdint>
#include <string>

namespace shard::exporter {

class Mp4Output {
public:
  // `audio` may be null and has to outlive this object. `metadata` is copied
  // from the source file. Video packets carry times in `timeBase`.
  bool open(const std::string& path, const AVCodecParameters& video, AVRational timeBase, AVRational frameRate,
            AudioTrack* audio, const AVDictionary* metadata, std::string& error);
  // In decoding order. Sound up to the same time goes first.
  bool writeVideo(AVPacket& packet, std::string& error);
  // Writes the remaining sound and the index.
  bool finish(std::string& error);

  int64_t bytes() const { return bytes_; } // of media data so far
  int64_t videoPackets() const { return videoPackets_; }

private:
  struct Deleter {
    void operator()(AVFormatContext* context) const;
  };
  bool writeAudio(double untilSec, std::string& error);

  std::unique_ptr<AVFormatContext, Deleter> output_;
  AVStream* video_ = nullptr;
  AVStream* sound_ = nullptr;
  AudioTrack* audio_ = nullptr;
  AVRational videoTimeBase_{1, 60};
  size_t nextAudio_ = 0;
  int64_t bytes_ = 0;
  int64_t videoPackets_ = 0;
};

} // namespace shard::exporter
