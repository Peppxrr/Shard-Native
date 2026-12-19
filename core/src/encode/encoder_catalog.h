// Encoders Shard knows about. Ids are the OBS ids stored in settings.json.
#pragma once

#include <span>
#include <string>

namespace shard {

struct EncoderCatalogEntry {
  const char* id;
  const char* label;
  const char* codec;  // "h264" | "hevc" | "av1"
  const char* vendor; // "cpu" | "nvidia" | "amd" | "intel" | "vaapi"
  const char* ffmpeg; // FFmpeg encoder name
  bool hardware;
};
const EncoderCatalogEntry* findEncoder(const std::string& id);
std::span<const EncoderCatalogEntry> encoderCatalog();

} // namespace shard
