// Decodes a plan's audio tracks and mixes them, sample-accurate on the
// timeline. The player and shard-export both use it, so an export sounds like
// its preview.
#pragma once

#include "ff.h"

#include "shard/media/types.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace shard::media {

inline constexpr int kAudioRate = 48000; // everything is mixed as 48 kHz stereo float

class AudioMixer {
public:
  AudioMixer();
  ~AudioMixer();

  // Tracks that are not included are ignored.
  bool open(const std::string& path, const std::vector<AudioTrackPlan>& tracks, std::string& error);
  // Number of tracks in the mix.
  size_t trackCount() const;

  // Applies volume and mute of the same tracks. Any thread.
  void setGains(const std::vector<AudioTrackPlan>& tracks);

  // Writes the mix of timeline samples [at, at + frames) as interleaved
  // stereo. Consecutive calls should continue each other; anything else seeks.
  void mix(int64_t at, int frames, float* stereo);

private:
  struct Track;
  struct Source;
  std::vector<std::unique_ptr<Source>> sources_;
};

// A chain of FFmpeg audio filters on 48 kHz stereo float.
class AudioFilter {
public:
  // E.g. "atempo=0.5". An empty chain leaves the filter inactive.
  bool open(const std::string& chain, std::string& error);
  bool active() const { return graph_ != nullptr; }
  bool push(const float* stereo, int frames);
  // Signals the end of the input, so filters release what they hold back.
  bool finish();
  // Appends everything the chain has ready.
  bool pull(std::vector<float>& stereo);

private:
  ff::GraphPtr graph_;
  AVFilterContext* input_ = nullptr;
  AVFilterContext* output_ = nullptr;
  int64_t pushed_ = 0;
};

// Several tracks together can exceed full scale, so their sum goes through a
// limiter. A single track is left alone.
inline const char* mixLimiter(size_t tracks) { return tracks > 1 ? "alimiter=limit=0.95:latency=1" : ""; }

} // namespace shard::media
