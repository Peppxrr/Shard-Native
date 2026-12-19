// Cutting a clip out of a replay snapshot: frame-exact bounds, decode-only
// preroll and the merged packet order for the muxer. Pure logic.
#pragma once

#include "replay/packet_store.h"

#include <cstdint>
#include <functional>
#include <optional>

namespace shard {

struct ClipPlan {
  // Video frames [startTick, endTick) at `fps` ticks per second are presented.
  int64_t startTick = 0;
  int64_t endTick = 0;
  int fps = 0;
  // The same bounds in microseconds on the media clock; startUs is the
  // muxer's origin, so earlier packets become decode-only preroll.
  int64_t startUs = 0;
  int64_t endUs = 0;
  double seconds() const { return static_cast<double>(endTick - startTick) / fps; }

  PacketQueue::View video;
  std::vector<PacketQueue::View> audio;
  int64_t firstFramePts = 0; // frame on screen at startTick
  int64_t lastFramePts = 0;  // last frame in presentation order

  size_t packets() const;
  // Visits every packet of the clip in dts order across streams, with the
  // first and last frame fitted to the bounds. Stops when `visit` returns
  // false, and returns its last result.
  bool forEachPacket(const std::function<bool(const EncodedPacket&)>& visit) const;
};

// The clip ending at `endUs` and lasting `durationSec` (0 = everything
// buffered). `endUs` must not be after the newest video. A clip longer than
// the history starts at the oldest keyframe. Nothing when no frame fits.
std::optional<ClipPlan> planClip(PacketStore::Snapshot snapshot, int64_t endUs, int durationSec);

} // namespace shard
