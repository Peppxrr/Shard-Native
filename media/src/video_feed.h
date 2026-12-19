// Turns the video track of a plan into a run of pictures for the player:
// gaps as black, cuts prepared ahead by a second decoder, loops endlessly.
// Used by the player's video thread only.
#pragma once

#include "video_reader.h"

#include "shard/media/player.h"
#include "shard/media/timeline.h"

#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace shard::media {

// A picture and when it comes on screen. Times are run time: timeline time
// that keeps counting up across loops.
struct Picture {
  double time = 0;
  VideoFrame frame;
  bool served = false;
};

// A picture is shown from this much before its time on: container timestamps
// are rounded, so n / fps can lie just before frame n.
inline constexpr double kPictureSlackSec = 0.002;
// A gap starts later than that, so that a playhead parked exactly on a clip's
// end still shows its last picture.
inline constexpr double kGapDelaySec = kPictureSlackSec + 0.0005;

class VideoFeed {
public:
  enum class Result { Picture, Skipped, Again, End, Error };

  void setDevice(ff::BufferRef device) { device_ = std::move(device); }
  bool open(const std::string& path, MediaInfo& info, std::string& error);
  void close();
  bool isOpen() const { return open_; }

  // The track to show and the length of one pass over the timeline.
  void setTrack(std::vector<TimelinePiece> pieces, double length);

  // Continue with the picture on screen at `time`; `base` is the run time at
  // which the current pass over the timeline began.
  bool seek(double time, double base, double lead = 0);

  // A bounded amount of work. Picture fills `out`. Skipped pictures lie before
  // a seek target and can be fetched with lastSkipped().
  Result step(bool loop, Picture& out);
  bool lastSkipped(Picture& out);

  bool atEnd(bool loop) const { return ended_ && !loop; }

  // Run time of the next cut that needs another read position; negative: none.
  double nextJump(bool loop) const;
  bool jumpPrepared(bool loop) const;
  // Works towards showing the next cut without a pause.
  void prepareJump(bool loop);

  // A black picture, for a timeline without video.
  Picture blankAt(double time);

  double frameDuration() const { return frameDuration_; }
  // Pictures the player may queue ahead of and keep behind the playhead.
  // Fewer for large video, where each costs 12 MB or more of GPU memory.
  size_t picturesAhead() const { return large() ? 4 : 6; }
  size_t picturesBehind() const { return large() ? 2 : 4; }
  std::string decoderName() const { return reader_ ? reader_->decoderName() : ""; }
  bool hardware() const { return reader_ && reader_->hardware(); }
  uint64_t framesDecoded() const;
  const std::string& error() const { return error_; }

private:
  struct Place {
    size_t piece = 0;
    double base = 0;
    bool operator==(const Place&) const = default;
  };

  bool large() const { return static_cast<int64_t>(width_) * height_ > 2560 * 1600; }
  std::unique_ptr<VideoReader> newReader(std::string& error);
  bool next(Place& place, bool loop) const;
  bool jumpAfterHere(bool loop, Place& place) const;
  bool toPicture(ff::FramePtr frame, const Place& place, Picture& out);

  std::string path_;
  ff::BufferRef device_;
  bool open_ = false;
  bool hasVideo_ = false;
  int width_ = 0;
  int height_ = 0;
  double frameDuration_ = 1.0 / 60;
  std::vector<TimelinePiece> pieces_;
  double length_ = 0;

  Place here_;
  double from_ = 0;        // timeline time to start from inside the piece
  bool positioned_ = false; // reader_ was moved to from_
  bool ended_ = true;
  size_t emptyPieces_ = 0; // passed in a row without finding a picture

  std::unique_ptr<VideoReader> reader_;
  std::unique_ptr<VideoReader> nextReader_;
  bool preparing_ = false;
  Place prepared_;
  Place refused_; // preparing this cut failed; it seeks when it is reached
  bool refusedSet_ = false;
  std::deque<ff::FramePtr> preparedFrames_; // first pictures after the cut
  std::deque<ff::FramePtr> readyFrames_;    // the same, once the cut was reached
  ff::FramePtr skipped_;

  ff::SwsPtr converter_;
  uint64_t serial_ = 0;
  uint64_t retiredFrames_ = 0;
  std::string error_;
};

} // namespace shard::media
