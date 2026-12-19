// The sound after a saved clip: built in or the user's own file.
#pragma once

#include "platform/audio_output.h"
#include "services/app_services.h"
#include "services/worker.h"

namespace shard::ui::services {

const std::vector<std::string>& clipSoundExtensions();

// Decodes any audio file to what AudioOutput plays. Blocks. Only the first
// minute: more is a song, not a clip sound, and would cost memory for nothing.
// Throws std::runtime_error with a message for the user.
platform::SoundData decodeSound(const std::string& path);

struct SoundOptions {
  Executor executor;
  std::string defaultSound; // file path
  std::unique_ptr<platform::AudioOutput> output;
  std::function<platform::SoundData(const std::string& path)> decode = decodeSound;
  std::function<void(const std::string& text)> log; // any thread
};

class SoundManager final : public SoundService {
public:
  explicit SoundManager(SoundOptions options);

  // As the settings say; falls back to the built-in sound when the chosen file
  // is gone.
  void playClipSound(const contract::AppSettings& settings);
  // Decodes the configured sound ahead, so the first clip sounds at once.
  void prepare(const contract::AppSettings& settings);

  void preview(const std::string& path, double volume, StatusCallback done = {}) override;
  void stop() override;
  std::string defaultClipSoundPath() const override { return options_.defaultSound; }
  const std::vector<std::string>& supportedExtensions() const override { return clipSoundExtensions(); }

private:
  platform::SoundData load(const std::string& path);

  SoundOptions options_;
  std::string loadedKey_; // worker
  platform::SoundData loaded_;
  Worker worker_{"clip sound"};
};

} // namespace shard::ui::services
