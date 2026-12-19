#include "shard/policy/replay_policy.h"

#include "shard/util/json.h"

#include <algorithm>
#include <cmath>

namespace shard::policy {

namespace {

double positiveSeconds(const std::optional<double>& value, double fallback)
{
  if (value && std::isfinite(*value) && *value > 0)
    return std::min(kMaxCaptureSeconds, std::max(1.0, util::jsRound(*value)));
  return fallback;
}

} // namespace

double replayHotkeyMinimum(const contract::Settings& settings)
{
  double seconds = 30;
  for (const auto& hotkey : settings.hotkeys) {
    if (hotkey.action == "save_clip" && !util::trimAscii(hotkey.accelerator).empty()) {
      const double requested = hotkey.durationSec ? *hotkey.durationSec : std::numeric_limits<double>::quiet_NaN();
      const bool valid = std::isfinite(requested) && requested > 0;
      const double candidate = valid ? std::min(kMaxCaptureSeconds, std::max(1.0, util::jsRound(requested))) : 60.0;
      seconds = std::max(seconds, candidate);
    }
  }
  return seconds;
}

double replayMbPerSecond(const contract::Settings& settings)
{
  const auto& video = settings.video;
  double bitrate = 8000;
  if (video.preset == "low")
    bitrate = 4000;
  else if (video.preset == "high")
    bitrate = 16000;
  else if (video.preset == "custom")
    bitrate = std::max(1.0, video.bitrateKbps ? static_cast<double>(video.bitrateKbps) : 8000.0);
  const double tracks = 1.0 + std::min<double>(static_cast<double>(settings.audioSources.size()), kMaxAudioSources);
  return (bitrate + tracks * 160.0) * 1000.0 / 8.0 / (1024.0 * 1024.0) * 1.2;
}

double replayMemoryMb(const contract::Settings& settings, double seconds)
{
  return std::max(kMinMemoryMb, std::ceil((seconds + kDecodePrerollSeconds) * replayMbPerSecond(settings)));
}

contract::Settings reconcileReplaySettings(const contract::Settings& next,
                                           const std::optional<contract::Settings>& previous)
{
  contract::Settings result = next;
  const double minimum = replayHotkeyMinimum(next);
  const double memory = std::isfinite(next.replay.maxMb) ? std::max(kMinMemoryMb, util::jsRound(next.replay.maxMb)) : 2048.0;
  const bool memoryEdited = previous && memory != previous->replay.maxMb &&
                            next.replay.maxSeconds == previous->replay.maxSeconds;
  double maxSeconds;
  if (memoryEdited) {
    maxSeconds = std::min(kMaxCaptureSeconds,
                          std::floor(memory / replayMbPerSecond(next) - kDecodePrerollSeconds));
  } else {
    const std::optional<double> seconds = next.replay.maxSeconds;
    maxSeconds = positiveSeconds(seconds, 600.0);
  }
  maxSeconds = std::max(minimum, maxSeconds);
  const bool durationChanged = previous && maxSeconds != previous->replay.maxSeconds;
  const bool rateChanged = previous && replayMbPerSecond(*previous) != replayMbPerSecond(next);
  const double requiredMb = replayMemoryMb(next, maxSeconds);
  const double maxMb = ((durationChanged && !memoryEdited) || rateChanged)
                           ? requiredMb
                           : std::max(memory, requiredMb);
  result.replay.maxSeconds = maxSeconds;
  result.replay.maxMb = maxMb;
  if (!std::isfinite(next.game.graceSeconds))
    result.game.graceSeconds = 15;
  else
    result.game.graceSeconds =
        std::min(kMaxCaptureSeconds, std::max(0.0, util::jsRound(next.game.graceSeconds)));
  return result;
}

} // namespace shard::policy
