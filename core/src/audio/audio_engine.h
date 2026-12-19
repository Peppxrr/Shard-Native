// Audio capture graph, mixer and AAC track encoders.
//
// The engine captures every configured row, mixes them on the media clock and
// hands out fixed 1024-sample stereo float blocks at 48 kHz: mix 0 is the
// master, configured row i is mix i + 1 (audio_isolation.h). Blocks are
// contiguous for as long as the engine runs. The audio thread never waits for
// video, an encoder or a file.
//
// Capture devices are open only while at least one sink is attached, so an idle
// core keeps neither the microphone nor loopback streams running.
#pragma once

#include "audio_isolation.h"
#include "config.h"
#include "media/packet.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::audio {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kBlockFrames = 1024;
constexpr int kMaxMixes = 1 + static_cast<int>(kMaxAudioRows);

struct MixBlock {
  // First sample on the media clock, in samples: round(us * 48000 / 1e6).
  // Consecutive blocks differ by exactly kBlockFrames.
  int64_t firstSample = 0;
  int mixCount = 0;                   // master + rows, at most kMaxMixes
  const float* mixes[kMaxMixes] = {}; // interleaved stereo, kBlockFrames frames
};

class AudioEngine {
public:
  using BlockSink = std::function<void(const MixBlock&)>;

  static std::unique_ptr<AudioEngine> create();
  virtual ~AudioEngine() = default;

  // Replace the configured rows. Live: a running mix keeps its block timeline,
  // rows that did not change keep their capture stream, and gain/enabled
  // changes never interrupt other rows. Implements the routing, isolation and
  // degraded-fallback rules of docs/CAPTURE.md "Per-application audio
  // isolation", including the default output for an empty list and intentional
  // silence when every row is disabled.
  virtual void setSources(const std::vector<AudioSourceConfig>& sources) = 0;

  // Sinks run on the mix thread and must not block. The first sink starts
  // capture; removing the last stops it. removeSink() returns after the last
  // call to that sink.
  virtual int addSink(BlockSink sink) = 0;
  virtual void removeSink(int id) = 0;

  // Number of mixes blocks currently carry (audioTrackTitles().size()).
  virtual int mixCount() const = 0;
};

// Devices for audio rows: [{id,name,isInput,isVoicemeeter}]. Any thread.
nlohmann::json listAudioDevices();

// One AAC-LC encoder per mix, 160 kbps stereo (the old core's setting).
class AacTrackEncoder {
public:
  static std::unique_ptr<AacTrackEncoder> create(int track, const std::string& title, int bitrateKbps,
                                                 std::string& error);
  virtual ~AacTrackEncoder() = default;
  virtual const AudioStreamInfo& stream() const = 0;
  // Feed one block of this track's mix. Packets carry pts = dts = first sample
  // minus the encoder's priming delay, timebaseDen = 48000.
  virtual void encode(const MixBlock& block, const std::function<void(const EncodedPacket&)>& out) = 0;
};

} // namespace shard::audio
