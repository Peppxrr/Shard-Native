// The export's one sound track: every included track mixed to stereo AAC, on a
// thread of its own. Encoded once and kept in memory (1.4 MB per minute), so
// further attempts to fit the size reuse it.
#pragma once

#include "ff.h"
#include "shard/media/types.h"

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace shard::exporter {

namespace ff = media::ff;

inline constexpr int kAudioKbps = 192;

class AudioTrack {
public:
  ~AudioTrack();

  // Starts mixing timeline seconds [start, start + duration).
  bool open(const std::string& path, const std::vector<media::AudioTrackPlan>& tracks, double start, double duration,
            std::string& error);

  const AVCodecContext* encoder() const { return encoder_.get(); }

  // Packet `index`, waiting for it if needed. Null behind the last one and
  // after a failure. Stays valid as long as this object.
  const AVPacket* packet(size_t index);
  std::string error();

private:
  void run(std::string path, std::vector<media::AudioTrackPlan> tracks, int64_t first, int64_t count);
  bool drain();

  ff::CodecPtr encoder_;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<ff::PacketPtr> packets_;
  bool ended_ = false;
  bool stop_ = false;
  std::string error_;
};

} // namespace shard::exporter
