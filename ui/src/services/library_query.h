// Library list logic without any UI: names, search, filters, sorting and
// counts. Pure, so the page stays a thin view over it.
#pragma once

#include "shard/contract/rpc.h"

#include <functional>
#include <string>
#include <vector>

namespace shard::ui::services {

enum class ClipSort { Newest, Oldest, Favorites, Longest, Largest, Game };
enum class ClipSource { All, Clips, Recordings, Edits, Favorites };

struct ClipQuery {
  ClipSource source = ClipSource::All;
  std::string game; // "" = all games
  std::string search;
  ClipSort sort = ClipSort::Newest;
  bool reversed = false; // the other way round, for longest, largest and game

  bool filtered() const;
};

struct ClipCounts {
  int all = 0;
  int clips = 0;
  int recordings = 0;
  int edits = 0;
  int favorites = 0;
  double totalBytes = 0;
};

// The game, or what the clip is when no game was running.
std::string clipDisplayName(const contract::ClipRecord& clip);
// "Clip", "Recording" or "Edited Clip".
std::string clipSourceName(const contract::ClipRecord& clip);
std::string clipFileName(const contract::ClipRecord& clip);

std::string formatClipDuration(double ms); // "1:05"
std::string formatClipSize(double bytes);  // "1.4 GB"
// "just now", "40s ago", "5m ago", "7h ago"; empty from 24 hours on.
std::string relativeAge(double ageMs);
// "Saved last minute", "Saved last 30 seconds", ...
std::string savedClipNotice(double seconds);

ClipCounts countClips(const std::vector<contract::ClipRecord>& clips);
// Distinct game names in alphabetical order.
std::vector<std::string> clipGames(const std::vector<contract::ClipRecord>& clips);

// Matching clips in order, as indices into `clips`. `dateText` is the date
// shown on the card, so people can search for what they see.
std::vector<size_t> queryClips(const std::vector<contract::ClipRecord>& clips, const ClipQuery& query,
                               const std::function<std::string(double createdAt)>& dateText);

// Tooltip of the dropped-frames badge. Empty when the clip has no lag.
std::string clipLagText(const contract::ClipRecord& clip);
// User-facing explanation of a frame-loss cause ("gpu_starved", ...).
std::string perfCauseLabel(const std::string& cause);

} // namespace shard::ui::services
