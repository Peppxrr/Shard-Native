#include "replay/packet_store.h"

#include "replay/bitstream.h"
#include "replay_timing.h"

#include <algorithm>
#include <utility>

namespace shard {

namespace {

// Audio may run ahead of stalled video for as long as a save waits for the
// encoder to catch up; beyond that it can never be part of a clip.
constexpr int64_t kAudioLeadUs = 30000000;

int64_t cost(const EncodedPacket& packet)
{
  return static_cast<int64_t>(packet.buffer.size) + PacketStore::kPacketOverhead;
}

int64_t endUs(const EncodedPacket& packet)
{
  return packet.dtsUs + replayRescale(packet.duration, packet.timebaseDen, 1000000);
}

} // namespace

void PacketStore::reset(const std::string& videoCodec, size_t audioTracks, ReplayLimits limits)
{
  clear();
  codec_ = videoCodec;
  limits_ = limits;
  streams_.resize(1 + audioTracks);
}

std::vector<PacketQueue> PacketStore::clear()
{
  auto old = std::exchange(streams_, std::vector<PacketQueue>(1));
  keyframes_.clear();
  bytes_ = 0;
  latestUs_ = 0;
  return old;
}

void PacketStore::setLimits(ReplayLimits limits)
{
  limits_ = limits;
  trim(0);
}

bool PacketStore::empty() const
{
  return std::all_of(streams_.begin(), streams_.end(), [](const PacketQueue& queue) { return queue.empty(); });
}

int64_t PacketStore::firstUs() const
{
  std::optional<int64_t> first;
  for (const auto& queue : streams_)
    if (!queue.empty())
      first = first ? std::min(*first, queue.front().dtsUs) : queue.front().dtsUs;
  return first.value_or(0);
}

std::optional<int64_t> PacketStore::latestVideoUs() const
{
  if (video().empty())
    return std::nullopt;
  return video().back().dtsUs;
}

std::optional<int64_t> PacketStore::audioEndUs() const
{
  std::optional<int64_t> end;
  for (size_t i = 1; i < streams_.size(); ++i)
    if (!streams_[i].empty()) {
      const int64_t track = endUs(streams_[i].back());
      end = end ? std::min(*end, track) : track;
    }
  return end;
}

void PacketStore::push(const EncodedPacket& packet)
{
  const bool isVideo = packet.kind == EncodedPacket::Kind::Video;
  const size_t index = isVideo ? 0 : 1 + static_cast<size_t>(packet.track);
  if (index >= streams_.size() || packet.timebaseDen <= 0)
    return;
  PacketQueue& queue = streams_[index];
  // Positions are searched by time, so a stream must never step back.
  if (!queue.empty() && packet.dts <= queue.back().dts)
    return;
  const bool key = isVideo && bitstream::isEntryPoint(codec_, packet);
  // Frames before the first entry point cannot be decoded.
  if (isVideo && keyframes_.empty() && !key)
    return;

  trim(cost(packet));
  queue.push(packet);
  if (key)
    keyframes_.push_back({queue.end() - 1, packet.pts, packet.dtsUs});
  bytes_ += cost(packet);
  latestUs_ = std::max(latestUs_, packet.dtsUs);
  if (isVideo)
    trim(0);
  else if (latestUs_ - queue.front().dtsUs > limits_.historyUs + kDecodePrerollUs + kAudioLeadUs)
    popFront(queue);
}

void PacketStore::popFront(PacketQueue& queue)
{
  bytes_ -= cost(queue.front());
  queue.popFront();
}

// Purge over caps (byte cap, then time cap), keeping at least two keyframes so
// the ring always starts on one and never thrashes.
//
// Time is measured on video: while the encoder is behind, the newest audio is
// ahead of every frame a clip could end on, and trimming by it would eat the
// start of a full-length clip. Whole GOPs go only if the next keyframe still
// covers the visible history, whatever the encoder's keyframe interval.
void PacketStore::trim(int64_t incomingBytes)
{
  const auto canPurge = [&] { return replayCanPurge(video().empty(), static_cast<int>(keyframes_.size())); };
  while (canPurge() && limits_.bytes > 0 && bytes_ + incomingBytes > limits_.bytes)
    dropFirstGop();
  while (canPurge()) {
    const int64_t latest = video().back().dtsUs;
    if (latest - keyframes_[0].dtsUs <= limits_.historyUs + kDecodePrerollUs ||
        latest - keyframes_[1].dtsUs < limits_.historyUs)
      break;
    dropFirstGop();
  }
}

void PacketStore::dropFirstGop()
{
  keyframes_.pop_front();
  while (video().begin() < keyframes_.front().position)
    popFront(video());
  trimAudio();
}

void PacketStore::trimAudio()
{
  // Keep the packet that spans the first video frame and the one before it:
  // an AAC decoder needs the previous packet to reconstruct the next one.
  const int64_t first = video().front().dtsUs;
  for (size_t i = 1; i < streams_.size(); ++i) {
    PacketQueue& queue = streams_[i];
    while (!queue.empty()) {
      const EncodedPacket& packet = queue.front();
      const int64_t length = endUs(packet) - packet.dtsUs;
      if (packet.dtsUs + 2 * length > first)
        break;
      popFront(queue);
    }
  }
}

PacketStore::Snapshot PacketStore::snapshot() const
{
  Snapshot out;
  out.keyframes.assign(keyframes_.begin(), keyframes_.end());
  out.video = video().view();
  out.audio.reserve(streams_.size() - 1);
  for (size_t i = 1; i < streams_.size(); ++i)
    out.audio.push_back(streams_[i].view());
  return out;
}

} // namespace shard
