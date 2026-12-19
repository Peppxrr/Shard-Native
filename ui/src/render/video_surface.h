// The picture a <shard-video> element shows. Owned by whoever runs the player
// and shared with the element; UI thread only.
#pragma once

#include "shard/media/player.h"

#include <cstdint>
#include <utility>

namespace shard::ui {

class VideoSurface {
public:
  // Keeps the frame's decoder surface alive until the next set() or clear().
  void set(media::VideoFrame frame)
  {
    if (frame.serial == frame_.serial && frame.blank == frame_.blank && has_)
      return;
    frame_ = std::move(frame);
    has_ = true;
    ++version_;
  }
  // Show nothing (black) and let go of the decoder surface.
  void clear()
  {
    if (!has_)
      return;
    frame_ = {};
    has_ = false;
    ++version_;
  }

  bool empty() const { return !has_; }
  const media::VideoFrame& frame() const { return frame_; }
  // Changes whenever the picture does, so an unchanged page is not redrawn.
  uint64_t version() const { return version_; }

private:
  media::VideoFrame frame_;
  bool has_ = false;
  uint64_t version_ = 1;
};

} // namespace shard::ui
