// Frame-accurate reading of one file's video stream, shared by playback,
// previews and export. Single-threaded; the caller drives it in small steps so
// it can react to newer requests between them.
#pragma once

#include "ff.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace shard::media {

struct VideoReaderOptions {
  ff::BufferRef device; // empty: software decoding
  bool sampled = false; // hardware frames are drawn by the renderer
  int heldFrames = 0;   // frames the caller keeps beyond the decoder's own
  int threads = 0;      // software decoding; 0 = one per core
  bool draft = false;   // small stills: skip the deblocking filter
};

class VideoReader {
public:
  enum class Result {
    Frame,   // the next frame to show
    Skipped, // a frame before the seek target, on the way there
    Again,   // progress was made, no frame yet
    End,
    Error,
  };

  bool open(const std::string& path, VideoReaderOptions options, std::string& error);

  // The next Frame is the one on screen at `seconds`: the last that starts at
  // or before it. Decodes on from the current position when no keyframe lies
  // in between, otherwise from the nearest earlier keyframe.
  bool seek(double seconds);

  // The next Frame is the keyframe found at `seconds` by keyframeBefore() or
  // keyframeAfter(). Costs one decoded picture.
  bool seekKeyframe(double seconds);

  // A bounded amount of work. `frame` is set for Frame and Skipped.
  Result step(ff::FramePtr& frame);

  // Runs step() until something other than Again or Skipped comes out.
  template <class Cancelled>
  Result next(ff::FramePtr& frame, const Cancelled& cancelled)
  {
    for (;;) {
      const Result result = step(frame);
      if (result != Result::Again && result != Result::Skipped)
        return result;
      if (cancelled())
        return Result::Error;
    }
  }

  double seconds(int64_t pts) const;
  double seconds(const AVFrame& frame) const { return seconds(frame.pts); }
  // Nominal duration of one frame.
  double frameDuration() const { return frameDuration_; }
  AVRational frameRate() const { return frameRate_; }
  double duration() const { return duration_; }
  // Nearest keyframe at or before / at or after `seconds` in the container's
  // index, in decoding time; negative when there is none.
  double keyframeBefore(double seconds) const;
  double keyframeAfter(double seconds) const;

  const AVStream* stream() const { return stream_; }
  const AVCodecContext* decoder() const { return decoder_.get(); }
  bool hardware() const { return hardware_; }
  std::string decoderName() const; // "h264 d3d11va"
  const std::string& error() const { return error_; }
  uint64_t framesDecoded() const { return framesDecoded_; }
  uint64_t demuxerSeeks() const { return demuxerSeeks_; }

private:
  bool openDecoder(bool hardware, std::string& error);
  static AVPixelFormat chooseFormat(AVCodecContext* context, const AVPixelFormat* formats);
  bool setUpPool(AVCodecContext* context, AVPixelFormat format);
  bool readPacket();
  void readPast(int64_t pts);
  bool reposition(int64_t pts);
  void restartDecoder();
  bool seekTo(int64_t pts);
  bool fallBackToSoftware(const std::string& reason);
  int64_t toPts(double seconds) const;

  VideoReaderOptions options_;
  ff::InputPtr input_;
  ff::CodecPtr decoder_;
  AVStream* stream_ = nullptr;
  int64_t start_ = 0; // pts of second 0
  double frameDuration_ = 1.0 / 30;
  AVRational frameRate_{30, 1};
  double duration_ = 0;

  bool hardware_ = false;
  bool poolRefused_ = false;
  int consecutiveErrors_ = 0;
  std::string error_;

  std::deque<ff::PacketPtr> queue_; // read ahead of the decoder
  std::vector<int64_t> inDecoder_;  // pts sent but not returned yet
  bool demuxEnd_ = false;
  bool draining_ = false;
  bool positioned_ = false; // decoding may continue from here
  int64_t firstPts_ = AV_NOPTS_VALUE; // of the run since the last reposition
  int64_t lastReadDts_ = AV_NOPTS_VALUE;
  int64_t lastPts_ = AV_NOPTS_VALUE; // newest frame that came out
  int64_t target_ = AV_NOPTS_VALUE;  // frames before it are skipped

  uint64_t framesDecoded_ = 0;
  uint64_t demuxerSeeks_ = 0;
};

} // namespace shard::media
