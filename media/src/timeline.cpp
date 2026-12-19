#include "shard/media/timeline.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace shard::media {

namespace {

// Edges closer than this are float noise from the editor, not overlap.
constexpr double kOverlapToleranceSec = 0.0005;
// Shorter gaps are not worth a filler.
constexpr double kMinGapSec = 0.001;
constexpr double kMinSegmentSec = 0.01;
// Audio and video streams of one file rarely end at the same instant.
constexpr double kSourceEndSlackSec = 0.05;

} // namespace

TimelinePlan TimelinePlan::wholeFile(const MediaInfo& info)
{
  const std::vector<Segment> whole{{0, 0, info.durationSec}};
  TimelinePlan plan;
  if (info.video)
    plan.video = whole;
  // The first track is the one every player picks. Shard's own clips store
  // the complete mix there and the single sources behind it, so playing all
  // of them would double every sound.
  for (const AudioStreamDesc& stream : info.audio) {
    AudioTrackPlan track;
    track.streamIndex = stream.streamIndex;
    track.name = stream.name.empty() ? "Audio " + std::to_string(stream.audioIndex + 1) : stream.name;
    track.included = stream.audioIndex == 0;
    track.segments = whole;
    plan.audio.push_back(std::move(track));
  }
  return plan;
}

double TimelinePlan::end() const { return occupiedRange(*this).end; }

TimelineRange occupiedRange(const TimelinePlan& plan)
{
  TimelineRange range{std::numeric_limits<double>::infinity(), 0};
  const auto include = [&](const std::vector<Segment>& segments) {
    for (const Segment& segment : segments) {
      const double end = segmentEnd(segment);
      if (!std::isfinite(segment.timelineStart) || !std::isfinite(end) || end <= segment.timelineStart)
        continue;
      range.start = std::min(range.start, segment.timelineStart);
      range.end = std::max(range.end, end);
    }
  };
  include(plan.video);
  for (const AudioTrackPlan& track : plan.audio) {
    if (track.included)
      include(track.segments);
  }
  return std::isfinite(range.start) ? range : TimelineRange{};
}

std::vector<TimelinePiece> timelinePieces(const std::vector<Segment>& segments, double start, double end)
{
  std::vector<TimelinePiece> pieces;
  double cursor = start;
  const auto gapUntil = [&](double until) {
    if (until - cursor < kMinGapSec)
      return;
    pieces.push_back({true, cursor, until, 0});
    cursor = until;
  };
  for (const Segment& segment : segments) {
    const double from = std::max(segment.timelineStart, start);
    const double to = std::min(segmentEnd(segment), end);
    if (to <= from)
      continue;
    gapUntil(from);
    const double source = segment.sourceStart + (from - segment.timelineStart);
    if (!pieces.empty() && !pieces.back().gap && from - pieces.back().timelineEnd < kMinGapSec &&
        std::abs(pieces.back().sourceEnd() + (from - pieces.back().timelineEnd) - source) < kOverlapToleranceSec)
      pieces.back().timelineEnd = to;
    else
      pieces.push_back({false, from, to, source});
    cursor = to;
  }
  gapUntil(end);
  return pieces;
}

std::vector<Segment> validateSegments(const std::vector<Segment>& segments, double sourceDuration,
                                      const std::string& label)
{
  if (!std::isfinite(sourceDuration) || sourceDuration <= 0)
    throw std::runtime_error("The source clip has an invalid duration");
  std::vector<Segment> result;
  result.reserve(segments.size());
  for (size_t i = 0; i < segments.size(); i++) {
    Segment segment = segments[i];
    const std::string name = label + " clip " + std::to_string(i + 1);
    if (!std::isfinite(segment.timelineStart) || !std::isfinite(segment.sourceStart) ||
        !std::isfinite(segment.sourceEnd))
      throw std::runtime_error(name + " has invalid timestamps");
    if (segment.timelineStart < 0)
      throw std::runtime_error(name + " starts before the timeline");
    if (segment.sourceStart < 0 || segment.sourceEnd > sourceDuration + kSourceEndSlackSec)
      throw std::runtime_error(name + " is outside the source clip");
    segment.sourceEnd = std::min(segment.sourceEnd, sourceDuration);
    if (segmentLength(segment) < kMinSegmentSec)
      throw std::runtime_error(name + " is too short");
    result.push_back(segment);
  }
  std::stable_sort(result.begin(), result.end(),
                   [](const Segment& a, const Segment& b) { return a.timelineStart < b.timelineStart; });
  for (size_t i = 1; i < result.size(); i++) {
    const double overlap = segmentEnd(result[i - 1]) - result[i].timelineStart;
    if (overlap > kOverlapToleranceSec)
      throw std::runtime_error(label + " clips overlap on the timeline");
    if (overlap > 0)
      result[i - 1].sourceEnd -= overlap;
  }
  return result;
}

TimelinePlan validatePlan(const TimelinePlan& plan, const MediaInfo& info)
{
  TimelinePlan result;
  if (!plan.video.empty() && !info.video)
    throw std::runtime_error("The source clip has no video");
  result.video = validateSegments(plan.video, info.durationSec, "Video");
  std::set<int> seen;
  for (const AudioTrackPlan& requested : plan.audio) {
    if (!requested.included)
      continue;
    const auto source = std::find_if(info.audio.begin(), info.audio.end(), [&](const AudioStreamDesc& stream) {
      return stream.streamIndex == requested.streamIndex;
    });
    const std::string index = std::to_string(requested.streamIndex);
    if (source == info.audio.end())
      throw std::runtime_error("Audio stream " + index + " does not exist in the source clip");
    if (!seen.insert(requested.streamIndex).second)
      throw std::runtime_error("Audio stream " + index + " was selected more than once");
    AudioTrackPlan track = requested;
    if (track.name.empty())
      track.name = source->name.empty() ? "Audio " + std::to_string(source->audioIndex + 1) : source->name;
    track.volume = std::isfinite(track.volume) ? std::clamp(track.volume, 0.0, 2.0) : 1.0;
    track.segments = validateSegments(requested.segments, info.durationSec, "Audio track \"" + track.name + "\"");
    result.audio.push_back(std::move(track));
  }
  return result;
}

} // namespace shard::media
