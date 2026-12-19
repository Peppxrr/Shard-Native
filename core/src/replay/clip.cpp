#include "replay/clip.h"

#include "replay_timing.h"

#include <algorithm>
#include <utility>

namespace shard {

size_t ClipPlan::packets() const
{
  size_t count = static_cast<size_t>(video.end() - video.begin());
  for (const auto& track : audio)
    count += static_cast<size_t>(track.end() - track.begin());
  return count;
}

bool ClipPlan::forEachPacket(const std::function<bool(const EncodedPacket&)>& visit) const
{
  std::vector<uint64_t> next;
  next.push_back(video.begin());
  for (const auto& track : audio)
    next.push_back(track.begin());
  const auto stream = [&](size_t i) -> const PacketQueue::View& { return i ? audio[i - 1] : video; };
  for (;;) {
    const EncodedPacket* earliest = nullptr;
    size_t from = 0;
    for (size_t i = 0; i < next.size(); ++i) {
      if (next[i] == stream(i).end())
        continue;
      const EncodedPacket& candidate = stream(i).at(next[i]);
      if (!earliest || candidate.dtsUs < earliest->dtsUs) {
        earliest = &candidate;
        from = i;
      }
    }
    if (!earliest)
      return true;
    ++next[from];
    EncodedPacket packet = *earliest;
    if (from == 0) {
      // The encoder skipped the frame at startTick: the one before it is still
      // on screen there. Presented from startTick it fills the gap, and since
      // no other frame lies between, only its pts changes.
      if (packet.pts == firstFramePts && packet.pts < startTick)
        packet.pts = startTick;
      if (packet.pts == lastFramePts || (packet.pts == startTick && firstFramePts == lastFramePts))
        packet.duration = static_cast<int32_t>(endTick - packet.pts);
    } else if (next[from] == stream(from).end()) {
      // Trim the last audio packet to the clip's end.
      const int64_t end = replayRescale(endTick, fps, packet.timebaseDen);
      packet.duration = static_cast<int32_t>(std::clamp<int64_t>(end - packet.pts, 1, packet.duration));
    }
    if (!visit(packet))
      return false;
  }
}

std::optional<ClipPlan> planClip(PacketStore::Snapshot snapshot, int64_t endUs, int durationSec)
{
  if (snapshot.keyframes.empty() || snapshot.video.empty())
    return std::nullopt;
  ClipPlan plan;
  plan.fps = snapshot.video.at(snapshot.video.begin()).timebaseDen;
  // Both ends sit on the frame grid, so a clip of N seconds has exactly
  // N * fps frame slots and video and audio share the same zero.
  plan.endTick = replayRescale(endUs, 1000000, plan.fps);
  plan.startTick = durationSec > 0 ? plan.endTick - static_cast<int64_t>(durationSec) * plan.fps : INT64_MIN;

  // Video starts at the newest keyframe presented at or before the start
  // (decode-only preroll; the MP4 edit list hides it) or, when the history is
  // shorter than requested, at the oldest one.
  const auto after = std::upper_bound(snapshot.keyframes.begin(), snapshot.keyframes.end(), plan.startTick,
                                      [](int64_t tick, const PacketStore::Keyframe& key) { return tick < key.pts; });
  const PacketStore::Keyframe key = after == snapshot.keyframes.begin() ? *after : *std::prev(after);
  plan.startTick = std::max(plan.startTick, key.pts);
  if (plan.startTick >= plan.endTick)
    return std::nullopt;

  // Decode order can put a future reference frame before earlier B-frames.
  // End at the last complete reference group inside the interval; dropping
  // only that future frame would leave undecodable B-frames. The last frame
  // shown then lasts until the clip's end.
  uint64_t end = key.position;
  int64_t first = INT64_MIN;
  int64_t last = INT64_MIN;
  for (; end < snapshot.video.end(); ++end) {
    const int64_t pts = snapshot.video.at(end).pts;
    if (pts >= plan.endTick)
      break;
    last = std::max(last, pts);
    if (pts <= plan.startTick)
      first = std::max(first, pts);
  }
  if (end == key.position)
    return std::nullopt;
  plan.firstFramePts = first;
  plan.lastFramePts = last;
  plan.startUs = replayRescale(plan.startTick, plan.fps, 1000000);
  plan.endUs = replayRescale(plan.endTick, plan.fps, 1000000);
  plan.video = std::move(snapshot.video);
  plan.video.narrow(key.position, end);

  // Audio covers the video preroll too, so players that ignore edit lists
  // still keep the streams together, plus the packet before the start, which
  // an AAC decoder needs to reconstruct the first audible one.
  for (auto& track : snapshot.audio) {
    if (!track.empty()) {
      const int32_t rate = track.at(track.begin()).timebaseDen;
      const int64_t packetLength = track.at(track.begin()).duration;
      const int64_t startSample = replayRescale(plan.startTick, plan.fps, rate);
      const int64_t endSample = replayRescale(plan.endTick, plan.fps, rate);
      const int64_t from = std::min(replayRescale(key.dtsUs, 1000000, rate), startSample - packetLength);
      const auto firstWhere = [&](auto&& reached) {
        uint64_t low = track.begin();
        uint64_t high = track.end();
        while (low < high) {
          const uint64_t middle = low + (high - low) / 2;
          if (reached(track.at(middle)))
            high = middle;
          else
            low = middle + 1;
        }
        return low;
      };
      const uint64_t begin = firstWhere([&](const EncodedPacket& p) { return p.pts + p.duration > from; });
      const uint64_t stop = firstWhere([&](const EncodedPacket& p) { return p.pts >= endSample; });
      track.narrow(begin, stop);
    }
    plan.audio.push_back(std::move(track));
  }
  return plan;
}

} // namespace shard
