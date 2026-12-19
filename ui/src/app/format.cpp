#include "app/format.h"

#include "services/library_query.h"
#include "shard/util/duration.h"

#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <cstdio>

namespace shard::ui::app {

std::string clock(double seconds)
{
  const auto total = static_cast<long long>(std::max(0.0, seconds));
  char text[32];
  if (total >= 3600)
    std::snprintf(text, sizeof text, "%lld:%02lld:%02lld", total / 3600, total / 60 % 60, total % 60);
  else
    std::snprintf(text, sizeof text, "%lld:%02lld", total / 60, total % 60);
  return text;
}

std::string lastSeconds(double seconds) { return "last " + util::formatDuration(seconds); }

std::string bytesShort(double bytes) { return services::formatClipSize(bytes); }

std::string encoderLabel(const std::string& id)
{
  static constexpr std::pair<std::string_view, const char*> kNames[] = {
      {"auto", "Automatic"},
      {"obs_x264", "x264 (processor)"},
      {"obs_x265", "x265 HEVC (processor)"},
      {"obs_nvenc_h264_tex", "NVENC H.264"},
      {"obs_nvenc_hevc_tex", "NVENC HEVC"},
      {"obs_nvenc_av1_tex", "NVENC AV1"},
      {"h264_texture_amf", "AMD H.264"},
      {"h265_texture_amf", "AMD HEVC"},
      {"av1_texture_amf", "AMD AV1"},
      {"obs_qsv11_v2", "Quick Sync H.264"},
      {"obs_qsv11_hevc", "Quick Sync HEVC"},
      {"obs_qsv11_av1", "Quick Sync AV1"},
      {"ffmpeg_vaapi_tex", "VA-API H.264"},
      {"hevc_ffmpeg_vaapi_tex", "VA-API HEVC"},
      {"av1_ffmpeg_vaapi_tex", "VA-API AV1"},
  };
  for (const auto& [key, name] : kNames)
    if (key == id)
      return name;
  return id;
}

std::string qualityLabel(const contract::VideoSettings& video)
{
  if (video.custom || video.preset == "custom") {
    char text[48];
    std::snprintf(text, sizeof text, "Custom, %g Mbps", video.bitrateKbps / 1000.0);
    return video.bitrateKbps > 0 ? text : "Custom";
  }
  return video.preset == "low" ? "Low, 4 Mbps" : video.preset == "high" ? "High, 16 Mbps" : "Medium, 8 Mbps";
}

std::vector<std::string> acceleratorParts(const std::string& accelerator)
{
  std::vector<std::string> parts;
  for (size_t at = 0; at < accelerator.size();) {
    // A plus sign can be the key itself: "Ctrl++".
    const size_t next = std::min(accelerator.find('+', at + 1), accelerator.size());
    parts.push_back(accelerator.substr(at, next - at));
    at = next + 1;
  }
  return parts;
}

std::string escapeRml(const std::string& text) { return Rml::StringUtilities::EncodeRml(text); }

} // namespace shard::ui::app
