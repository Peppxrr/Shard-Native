// Exports without re-encoding the video: whole groups of pictures are copied,
// and only the pictures between a cut and the next keyframe are encoded anew
// to fit in. Fast and without quality loss, but the size is what it is.
#pragma once

#include "encoders.h"
#include "h264_units.h"
#include "mp4_output.h"
#include "shard/media/timeline.h"
#include "video_reader.h"

#include <climits>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace shard::exporter {

struct SpliceJob {
  std::string input;
  std::vector<media::TimelinePiece> pieces; // from 0, without gaps
  bool allowEncoding = true; // false: copy everything or fail
};

// One stretch of the output taken from consecutive source pictures.
struct SplicePart {
  bool copy = false;
  // Source times in the stream's time base: pictures in [first, end).
  int64_t first = 0;
  int64_t end = 0;
  int64_t shift = 0; // added to get output times
  int64_t start = 0; // output time of the first picture
  int64_t delay = 0; // copies: how far their decoding times run ahead
};

class Splicer {
public:
  // Works out the parts. False with the reason in `error` when the source or
  // the cuts do not allow it.
  bool plan(const SpliceJob& job, std::string& error);

  int64_t estimatedBytes() const { return estimatedBytes_; } // of the video
  bool copiesOnly() const;
  size_t parts() const { return parts_.size(); }

  // `progress` gets output seconds and returns false to stop, which leaves
  // `error` empty.
  bool write(const std::string& output, AudioTrack* audio, const std::function<bool(double)>& progress,
             std::string& error);

  // Decodes the pictures around every joint and compares them with the source.
  bool verify(const std::string& output, std::string& error) const;

private:
  using Progress = std::function<bool(double)>;
  struct Key {
    int64_t pts = 0;
    int64_t dts = 0;
    bool clean = false; // decoding can start here and needs nothing before it
  };
  bool planPiece(const media::TimelinePiece& piece, std::string& error);
  bool readKey(int64_t entryTime, Key& key);
  bool openEncoder(VideoEncoder& encoder, std::string& error) const;
  bool copyPart(const SplicePart& part, Mp4Output& output, const Progress& progress, bool& stopped,
                std::string& error);
  bool encodePart(const SplicePart& part, Mp4Output& output, const Progress& progress, bool& stopped,
                  std::string& error);
  bool writePacket(AVPacket& packet, Mp4Output& output, std::string& error);
  double seconds(int64_t units) const { return static_cast<double>(units) * av_q2d(stream_->time_base); }

  SpliceJob job_;
  ff::InputPtr input_;
  AVStream* stream_ = nullptr;
  int64_t start_ = 0;         // pts of source second 0
  int64_t frameDuration_ = 1; // in the stream's time base
  std::vector<SplicePart> parts_;
  int64_t estimatedBytes_ = 0;
  int64_t delay_ = 0; // decoding runs this far ahead of display
  int64_t lastDts_ = INT64_MIN;
  media::VideoReader reader_;
  h264::Configuration configuration_; // the source's
  int parameterSetId_ = 0;            // a free one for the encoded pictures
  std::vector<uint8_t> sourceHeaders_; // SPS and PPS, as units of a packet
  std::vector<uint8_t> encodedHeaders_;
};

// Whether two files show the same picture, apart from size and quality.
bool picturesMatch(const std::string& source, double sourceSec, const std::string& output, double outputSec,
                   std::string& error);

} // namespace shard::exporter
