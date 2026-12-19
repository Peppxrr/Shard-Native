#include "services/sounds.h"

#include "services/text.h"

#include <algorithm>
#include <cmath>

namespace shard::ui::services {

const std::vector<std::string>& clipSoundExtensions()
{
  static const std::vector<std::string> extensions = {"wav", "mp3", "ogg", "flac", "m4a", "wma", "aac"};
  return extensions;
}

SoundManager::SoundManager(SoundOptions options) : options_(std::move(options)) {}

platform::SoundData SoundManager::load(const std::string& path)
{
  std::error_code ec;
  std::string file = path;
  if (file.empty() || !std::filesystem::exists(toPath(file), ec))
    file = options_.defaultSound;
  const auto size = std::filesystem::file_size(toPath(file), ec);
  const auto time = std::filesystem::last_write_time(toPath(file), ec).time_since_epoch().count();
  const std::string key = file + "|" + std::to_string(size) + "|" + std::to_string(time);
  if (key != loadedKey_) {
    loaded_ = options_.decode(file);
    loadedKey_ = key;
  }
  return loaded_;
}

void SoundManager::preview(const std::string& path, double volume, StatusCallback done)
{
  const auto reply = [executor = options_.executor, done = std::move(done)](const Status& status) {
    if (done)
      executor([done, status] { done(status); });
  };
  const float gain = std::isfinite(volume) ? static_cast<float>(std::clamp(volume, 0.0, 1.0)) : 0.8f;
  if (!worker_.post([this, path, gain, reply] {
        std::string error;
        try {
          if (options_.output->play(load(path), gain, error))
            return reply(okStatus());
        } catch (const std::exception& e) {
          error = sanitizeUtf8(e.what());
        }
        if (options_.log)
          options_.log("[sound] " + error);
        reply(Status::failure(error));
      }))
    reply(Status::failure("Shard is shutting down"));
}

void SoundManager::playClipSound(const contract::AppSettings& settings)
{
  if (settings.clipSound)
    preview(settings.clipSoundPath, settings.clipSoundVolume);
}

void SoundManager::prepare(const contract::AppSettings& settings)
{
  if (settings.clipSound)
    worker_.post([this, path = settings.clipSoundPath] {
      try {
        load(path);
      } catch (const std::exception& e) {
        if (options_.log)
          options_.log("[sound] " + sanitizeUtf8(e.what()));
      }
    });
}

void SoundManager::stop()
{
  worker_.post([this] { options_.output->stop(); });
}

} // namespace shard::ui::services
