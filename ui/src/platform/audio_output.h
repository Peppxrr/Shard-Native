// Plays one short sound at a time on the system's default output.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace shard::ui::platform {

// 48 kHz, stereo, interleaved.
using SoundData = std::shared_ptr<const std::vector<float>>;

class AudioOutput {
public:
  virtual ~AudioOutput() = default; // stops
  // Replaces a sound that is still playing. Opens the device, so it may block
  // for a moment; returns once the sound has started. False with `error` when
  // there is no usable device.
  virtual bool play(SoundData sound, float gain, std::string& error) = 0;
  virtual void stop() = 0;
  // Whether a sound is being played right now.
  virtual bool playing() const = 0;
};

std::unique_ptr<AudioOutput> createAudioOutput();

} // namespace shard::ui::platform
