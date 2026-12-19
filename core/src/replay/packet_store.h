// The replay ring's contents: one packet queue per stream, trimmed to time and
// byte limits at video keyframes. Pure logic without threads or files; the
// caller serializes access (replay_ring.cpp holds one short mutex).
//
// Streams are kept apart because they arrive interleaved late: video trails
// audio by the encoder's latency, and by seconds while a starved encoder works
// through its queue. Trimming a single arrival-ordered queue at a keyframe
// would throw away audio that belongs after it.
#pragma once

#include "media/packet.h"
#include "replay/packet_queue.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace shard {

struct ReplayLimits {
  int64_t historyUs = 0; // visible history that must stay available
  int64_t bytes = 0;     // payload plus bookkeeping; 0 = unlimited
};

class PacketStore {
public:
  // Kept beyond the visible history: an exact-duration clip needs the keyframe
  // before its first frame, which is up to one GOP earlier.
  static constexpr int64_t kDecodePrerollUs = 2000000;
  // Heap and bookkeeping cost of one packet besides its payload: the queue
  // slot, the shared_ptr control block, libavcodec's AVBuffer/AVBufferRef,
  // payload padding and allocator headers. Six silent audio tracks are almost
  // all overhead, so ignoring it would make the configured size a lie.
  static constexpr int64_t kPacketOverhead = 256;

  struct Keyframe {
    uint64_t position = 0; // in the video queue
    int64_t pts = 0;       // ticks
    int64_t dtsUs = 0;
  };

  struct Snapshot {
    std::vector<Keyframe> keyframes;
    PacketQueue::View video;
    std::vector<PacketQueue::View> audio; // by track
  };

  void reset(const std::string& videoCodec, size_t audioTracks, ReplayLimits limits);
  // Frees everything; returns the old queues so the caller can destroy them
  // outside its lock.
  std::vector<PacketQueue> clear();
  void setLimits(ReplayLimits limits);
  void push(const EncodedPacket& packet);

  bool empty() const;
  size_t keyframes() const { return keyframes_.size(); }
  int64_t bytes() const { return bytes_; }
  // dts of the oldest and newest buffered packet of any stream.
  int64_t firstUs() const;
  int64_t latestUs() const { return latestUs_; }
  // dts of the newest video packet, or nothing before the first one.
  std::optional<int64_t> latestVideoUs() const;
  // End of the audio track that reaches least far; nothing without audio.
  std::optional<int64_t> audioEndUs() const;

  Snapshot snapshot() const;

private:
  PacketQueue& video() { return streams_.front(); }
  const PacketQueue& video() const { return streams_.front(); }
  void popFront(PacketQueue& queue);
  void trim(int64_t incomingBytes);
  void dropFirstGop();
  void trimAudio();

  std::string codec_;
  ReplayLimits limits_;
  std::vector<PacketQueue> streams_ = std::vector<PacketQueue>(1); // video, then audio tracks
  std::deque<Keyframe> keyframes_;
  int64_t bytes_ = 0;
  int64_t latestUs_ = 0;
};

} // namespace shard
