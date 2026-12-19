// Playback device for the player. Implemented in windows/ (WASAPI) and linux/
// (PipeWire).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace shard::media {

struct AudioOutputEvents {
  // Fills 48 kHz stereo float. Called on the output's own thread.
  std::function<void(float* stereo, int frames)> render;
  // `played` frames since start() had been heard at steady-clock time `atUs`.
  std::function<void(int64_t played, int64_t atUs)> clock;
  // The device is gone or the default device changed. No more callbacks come;
  // stop() and start() move on to the current default device.
  std::function<void()> lost;
};

class AudioOutput {
public:
  virtual ~AudioOutput() = default;
  // Opens the default device when needed and starts pulling audio. May take a
  // moment; not for the UI thread.
  virtual bool start(std::string& error) = 0;
  // Discards what was not played yet. No callback runs after it returned.
  // While stopped, nothing wakes up.
  virtual void stop() = 0;
};

// Null when this build has no audio output.
std::unique_ptr<AudioOutput> createAudioOutput(AudioOutputEvents events);

} // namespace shard::media
