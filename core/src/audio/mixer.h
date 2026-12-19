// Sums the capture streams into the master and row mixes, block by block on
// the media clock.
//
// A block is mixed a fixed kMixLatencyFrames after its last sample was
// captured. That is the engine's whole buffering: it never grows. A source
// with nothing to offer by then contributes silence (SourceTimeline).
//
// Gains are linear factors as in the old core (obs_source_set_volume). The sum
// is limited the way libobs fed its AAC encoder: hard clamp to [-1, 1] per mix,
// NaN becomes silence, no limiter.
//
// Pure computation driven by the caller's clock. Not thread safe: the mix
// thread owns it, and shares only the immutable MixGraph with others.
#pragma once

#include "audio/audio_engine.h"
#include "audio/capture_backend.h"
#include "audio/source_timeline.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace shard::audio {

// 40 ms. WASAPI and PipeWire deliver 10 to 20 ms packets within about 10 ms;
// the rest absorbs late wake-ups on a busy system.
constexpr int kMixLatencyFrames = 1920;

// One open capture stream with everything the mix thread keeps about it.
struct SourceNode {
  SourceNode() : timeline(kMixLatencyFrames) {}

  StreamSpec spec;
  std::string name;
  StreamFeed feed;         // written by the stream, read by the mix thread
  SourceTimeline timeline; // mix thread only
  float appliedGain = -1;  // mix thread only; negative until first mixed

  // Copies of SourceTimeline::Stats for diagnostics on other threads.
  std::atomic<float> correctionPpm{0};
  std::atomic<float> offsetMs{0};
  std::atomic<float> delayMs{0};
  std::atomic<bool> arrivalTimed{false};
  std::atomic<uint32_t> gaps{0};
  std::atomic<uint32_t> resyncs{0};
  std::atomic<uint64_t> lateFrames{0};

  std::unique_ptr<CaptureStream> stream; // last, so it stops before the feed goes away
};

struct MixInput {
  std::shared_ptr<SourceNode> node;
  uint32_t mixes = 0; // bit per mix
  float gain = 1;
};

struct MixGraph {
  int mixCount = 1;
  std::vector<MixInput> inputs;
};

class Mixer {
public:
  Mixer();

  // Begins a new timeline; the first block contains `nowUs`.
  void start(int64_t nowUs);
  // When the next block can be mixed.
  int64_t nextDueUs() const;

  // Takes effect with the next block. Gain changes ramp over that block, and
  // inputs missing from the new graph fade out in it.
  void setGraph(std::shared_ptr<const MixGraph> graph);
  const MixBlock& render();
  // Lets go of every input, for a mixer that stops running.
  void clear();

  // After a pause longer than any stall worth catching up on (the machine
  // slept), continues at the current time instead of mixing the missed blocks.
  // Returns the number of blocks left out.
  int64_t skipAfterPause(int64_t nowUs);

private:
  void mixInput(const MixInput& input, uint32_t mixes, float gain);

  const std::shared_ptr<const MixGraph> empty_;
  std::shared_ptr<const MixGraph> graph_;
  std::shared_ptr<const MixGraph> previous_;
  int64_t next_ = 0;
  std::vector<float> scratch_;
  std::vector<float> mixes_; // kMaxMixes blocks
  uint32_t written_ = 0;     // mixes with content in this block
  MixBlock block_;
};

} // namespace shard::audio
