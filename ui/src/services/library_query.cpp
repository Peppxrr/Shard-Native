#include "services/library_query.h"

#include "services/text.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace shard::ui::services {

using contract::ClipRecord;

bool ClipQuery::filtered() const
{
  return source != ClipSource::All || !game.empty() || !trimText(search).empty();
}

std::string clipDisplayName(const ClipRecord& clip)
{
  const std::string game = clip.game ? trimText(*clip.game) : std::string();
  if (!game.empty())
    return game;
  return clip.source == "recording" ? "Recording" : clip.source == "edited" ? "Edited Clip" : "Desktop";
}

std::string clipSourceName(const ClipRecord& clip)
{
  return clip.source == "recording" ? "Recording" : clip.source == "edited" ? "Edited Clip" : "Clip";
}

std::string clipFileName(const ClipRecord& clip)
{
  return fileName(clip.path);
}

std::string formatClipDuration(double ms)
{
  const long long seconds = std::isfinite(ms) && ms > 0 ? std::llround(ms / 1000) : 0;
  char text[32];
  std::snprintf(text, sizeof(text), "%lld:%02lld", seconds / 60, seconds % 60);
  return text;
}

std::string formatClipSize(double bytes)
{
  constexpr double kMb = 1024.0 * 1024.0;
  char text[32];
  if (bytes >= kMb * 1024)
    std::snprintf(text, sizeof(text), "%.1f GB", bytes / kMb / 1024);
  else if (bytes >= kMb)
    std::snprintf(text, sizeof(text), "%.1f MB", bytes / kMb);
  else
    std::snprintf(text, sizeof(text), "%lld KB", std::llround(bytes / 1024));
  return text;
}

std::string relativeAge(double ageMs)
{
  const double seconds = std::floor(ageMs / 1000);
  if (seconds < 10)
    return "just now";
  const auto text = [](double value, const char* unit) {
    return std::to_string(static_cast<long long>(value)) + unit + " ago";
  };
  if (seconds < 60)
    return text(seconds, "s");
  if (seconds < 3600)
    return text(std::floor(seconds / 60), "m");
  if (seconds < 86400)
    return text(std::floor(seconds / 3600), "h");
  return {};
}

std::string savedClipNotice(double seconds)
{
  const long long whole = std::llround(seconds);
  if (whole == 60)
    return "Saved last minute";
  if (whole > 0 && whole % 60 == 0)
    return "Saved last " + std::to_string(whole / 60) + " minutes";
  return "Saved last " + std::to_string(whole) + (whole == 1 ? " second" : " seconds");
}

ClipCounts countClips(const std::vector<ClipRecord>& clips)
{
  ClipCounts counts;
  counts.all = static_cast<int>(clips.size());
  for (const auto& clip : clips) {
    counts.clips += clip.source == "clip";
    counts.recordings += clip.source == "recording";
    counts.edits += clip.source == "edited";
    counts.favorites += clip.protectedClip == 1;
    counts.totalBytes += clip.sizeBytes;
  }
  return counts;
}

static bool nameLess(const std::string& a, const std::string& b)
{
  const std::string left = lowerText(a), right = lowerText(b);
  return left != right ? left < right : a < b;
}

std::vector<std::string> clipGames(const std::vector<ClipRecord>& clips)
{
  std::set<std::string> names;
  for (const auto& clip : clips)
    if (clip.game && !clip.game->empty())
      names.insert(*clip.game);
  std::vector<std::string> games(names.begin(), names.end());
  std::sort(games.begin(), games.end(), nameLess);
  return games;
}

static bool matchesSource(const ClipRecord& clip, ClipSource source)
{
  switch (source) {
  case ClipSource::Clips: return clip.source == "clip";
  case ClipSource::Recordings: return clip.source == "recording";
  case ClipSource::Edits: return clip.source == "edited";
  case ClipSource::Favorites: return clip.protectedClip == 1;
  case ClipSource::All: break;
  }
  return true;
}

std::vector<size_t> queryClips(const std::vector<ClipRecord>& clips, const ClipQuery& query,
                               const std::function<std::string(double)>& dateText)
{
  const std::string needle = lowerText(trimText(query.search));
  const auto contains = [&](const std::string& text) { return lowerText(text).find(needle) != std::string::npos; };
  std::vector<size_t> result;
  for (size_t i = 0; i < clips.size(); ++i) {
    const auto& clip = clips[i];
    if (!query.game.empty() && clip.game != query.game)
      continue;
    if (!matchesSource(clip, query.source))
      continue;
    if (!needle.empty() && !contains(clipDisplayName(clip)) && !contains(clipFileName(clip)) &&
        !(dateText && contains(dateText(clip.createdAt))))
      continue;
    result.push_back(i);
  }
  const auto by = [&](auto less) {
    // Clips that are equal stay in the order of the library both ways.
    std::stable_sort(result.begin(), result.end(), [&](size_t a, size_t b) {
      return query.reversed ? less(clips[b], clips[a]) : less(clips[a], clips[b]);
    });
  };
  switch (query.sort) {
  case ClipSort::Newest:
    by([](const ClipRecord& a, const ClipRecord& b) { return a.createdAt > b.createdAt; });
    break;
  case ClipSort::Oldest:
    by([](const ClipRecord& a, const ClipRecord& b) { return a.createdAt < b.createdAt; });
    break;
  case ClipSort::Favorites:
    by([](const ClipRecord& a, const ClipRecord& b) {
      return a.protectedClip != b.protectedClip ? a.protectedClip > b.protectedClip : a.createdAt > b.createdAt;
    });
    break;
  case ClipSort::Longest:
    by([](const ClipRecord& a, const ClipRecord& b) { return a.durationMs > b.durationMs; });
    break;
  case ClipSort::Largest:
    by([](const ClipRecord& a, const ClipRecord& b) { return a.sizeBytes > b.sizeBytes; });
    break;
  case ClipSort::Game:
    by([](const ClipRecord& a, const ClipRecord& b) { return nameLess(clipDisplayName(a), clipDisplayName(b)); });
    break;
  }
  return result;
}

std::string perfCauseLabel(const std::string& cause)
{
  if (cause == "gpu_starved")
    return "GPU maxed out";
  if (cause == "render_stall")
    return "Render stall";
  if (cause == "encoder_overloaded")
    return "Encoder overloaded";
  return "No dropped frames";
}

std::string clipLagText(const ClipRecord& clip)
{
  if (!clip.lag || clip.lag->segments.empty())
    return {};
  return withThousands(std::llround(clip.lag->lagged + clip.lag->skipped)) + " dropped frames · " +
         perfCauseLabel(clip.lag->cause) + ". Open in the editor to see where.";
}

} // namespace shard::ui::services
