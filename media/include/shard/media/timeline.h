// Edit-plan rules shared by playback, the editor and shard-export.
#pragma once

#include "shard/media/types.h"

#include <string>
#include <vector>

namespace shard::media {

struct TimelineRange {
  double start = 0;
  double end = 0;
  double duration() const { return end - start; }
};

inline double segmentLength(const Segment& segment) { return segment.sourceEnd - segment.sourceStart; }
inline double segmentEnd(const Segment& segment) { return segment.timelineStart + segmentLength(segment); }

// Occupied bounds across video and included audio, muted or not. An export
// covers exactly this: empty outer time is dropped, inner gaps stay.
TimelineRange occupiedRange(const TimelinePlan& plan);

// One consecutive piece of a track: source media, or empty time.
struct TimelinePiece {
  bool gap = false;
  double timelineStart = 0;
  double timelineEnd = 0;
  double sourceStart = 0; // gap: unused
  double sourceEnd() const { return sourceStart + (timelineEnd - timelineStart); }
};

// Splits a track (sorted, not overlapping) into pieces covering [start, end).
// Segments that continue each other in both timeline and source are joined,
// so a split clip plays and exports like the uncut one.
std::vector<TimelinePiece> timelinePieces(const std::vector<Segment>& segments, double start, double end);

// Returns the segments sorted by timeline position with source ends clamped to
// the source duration. Overlap within float tolerance is trimmed off the
// earlier segment; real overlap and out-of-range times throw std::runtime_error.
std::vector<Segment> validateSegments(const std::vector<Segment>& segments, double sourceDuration,
                                      const std::string& label);

// Checks a plan against the file it edits and drops excluded audio tracks.
// Throws std::runtime_error with a message for the user.
TimelinePlan validatePlan(const TimelinePlan& plan, const MediaInfo& info);

} // namespace shard::media
