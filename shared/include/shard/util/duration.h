// One forgiving duration grammar for every typed duration in the app.
// Ported from app/src/shared/duration.ts. A unit is recognized by its first
// letter (h, m, s), units may be combined, clock notation works and a bare
// number is seconds.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shard::util {

std::optional<int64_t> parseDuration(const std::string& input);

struct DurationPart {
  int64_t value = 0;
  char unit = 's'; // 'h' | 'm' | 's'
};

// Exact parts for settings values ("1h 5s"); `coarse` drops seconds from
// hour-long values so live counters stay short ("1h 2m").
std::vector<DurationPart> durationParts(double seconds, bool coarse = false);
std::string formatDuration(double seconds, bool coarse = false);
std::string formatDurationLong(double seconds);

} // namespace shard::util
