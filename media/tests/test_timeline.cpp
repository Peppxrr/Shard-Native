// Edit-plan rules. Cases come from the old app's test-editor.mjs.
#include "shard/media/timeline.h"
#include "test_util.h"

#include <cmath>

using namespace shard::media;

namespace {

MediaInfo twoTrackInfo(double duration = 5)
{
  MediaInfo info;
  info.durationSec = duration;
  info.video = VideoStreamDesc{};
  info.audio.resize(2);
  info.audio[0] = {1, 0, "aac", "Game", 2, 48000};
  info.audio[1] = {2, 1, "aac", "", 1, 48000};
  return info;
}

AudioTrackPlan track(int stream, std::vector<Segment> segments, bool included = true)
{
  AudioTrackPlan plan;
  plan.streamIndex = stream;
  plan.included = included;
  plan.segments = std::move(segments);
  return plan;
}

void testValidation()
{
  CHECK_THROWS_MSG(validateSegments({{0, 4, 2}}, 5, "Video"), "too short");
  CHECK_THROWS_MSG(validateSegments({{0, 0, 6}}, 5, "Video"), "outside the source clip");
  CHECK_THROWS_MSG(validateSegments({{-1, 0, 1}}, 5, "Video"), "before the timeline");
  CHECK_THROWS_MSG(validateSegments({{0, NAN, 1}}, 5, "Video"), "invalid timestamps");
  CHECK_THROWS_MSG(validateSegments({{0, 0, 2}, {1.9, 3, 4}}, 5, "Video"), "Video clips overlap");
  CHECK_THROWS_MSG(validateSegments({{0, 0, 1}}, 0, "Video"), "invalid duration");
  // Sorted, float overlap trimmed, source ends clamped.
  const auto segments = validateSegments({{2.0001, 3, 5.02}, {0, 0, 2.0003}}, 5, "Video");
  CHECK_EQ(segments.size(), size_t(2));
  CHECK(std::abs(segments[0].sourceEnd - 2.0001) < 1e-9);
  CHECK_EQ(segments[1].sourceEnd, 5.0);

  const MediaInfo info = twoTrackInfo();
  TimelinePlan plan;
  plan.audio = {track(1, {{0, 0, 1}}), track(1, {{0, 0, 1}})};
  CHECK_THROWS_MSG(validatePlan(plan, info), "selected more than once");
  plan.audio = {track(7, {{0, 0, 1}})};
  CHECK_THROWS_MSG(validatePlan(plan, info), "does not exist");
  plan.audio = {track(1, {{0, 0, 0.5}, {0.4, 0.5, 0.9}})};
  CHECK_THROWS_MSG(validatePlan(plan, info), "overlap");
  plan.audio = {track(1, {{0, 0, 1}}, false), track(2, {{0, 0, 1}})};
  plan.audio[1].volume = 5;
  const TimelinePlan valid = validatePlan(plan, info);
  CHECK_EQ(valid.audio.size(), size_t(1));
  CHECK_EQ(valid.audio[0].name, std::string("Audio 2"));
  CHECK_EQ(valid.audio[0].volume, 2.0);
}

void testRange()
{
  TimelinePlan plan;
  plan.video = {{0.5, 0, 1}};
  plan.audio = {track(1, {{2, 1, 2}})};
  CHECK_EQ(occupiedRange(plan).duration(), 2.5);
  CHECK_EQ(plan.end(), 3.0);
  plan.audio[0].included = false;
  CHECK_EQ(occupiedRange(plan).duration(), 1.0); // excluded audio does not extend the export
  plan.video = {{10, 1, 2}};
  plan.audio = {track(1, {{0, 0, 1}})};
  plan.audio[0].muted = true;
  CHECK_EQ(occupiedRange(plan).duration(), 11.0); // muted clips still occupy time
  CHECK_EQ(occupiedRange({}).duration(), 0.0);
}

void testPieces()
{
  // Leading gap, clip, gap, clip, tail.
  const auto pieces = timelinePieces({{0.5, 0, 1}, {2, 2, 3}}, 0.5, 3.5);
  CHECK_EQ(pieces.size(), size_t(4));
  CHECK(!pieces[0].gap && pieces[1].gap && !pieces[2].gap && pieces[3].gap);
  CHECK_EQ(pieces[1].timelineStart, 1.5);
  CHECK_EQ(pieces[2].sourceStart, 2.0);
  CHECK_EQ(pieces[3].timelineEnd, 3.5);
  // A split clip is one piece again, a real cut is not.
  CHECK_EQ(timelinePieces({{0, 0, 25}, {25, 25, 60}}, 0, 60).size(), size_t(1));
  CHECK_EQ(timelinePieces({{0, 0, 25}, {25, 35, 60}}, 0, 50).size(), size_t(2));
  // Cutting into a segment moves its source start along.
  const auto inner = timelinePieces({{1, 10, 20}}, 4, 6);
  CHECK_EQ(inner.size(), size_t(1));
  CHECK_EQ(inner[0].sourceStart, 13.0);
  CHECK_EQ(inner[0].sourceEnd(), 15.0);
  CHECK_EQ(timelinePieces({}, 0, 2).size(), size_t(1));
}

void testWholeFile()
{
  const TimelinePlan plan = TimelinePlan::wholeFile(twoTrackInfo());
  CHECK_EQ(plan.video.size(), size_t(1));
  CHECK_EQ(plan.end(), 5.0);
  CHECK_EQ(plan.audio.size(), size_t(2));
  // Only the first track plays: in Shard clips it already contains the others.
  CHECK(plan.audio[0].included);
  CHECK(!plan.audio[1].included);
  CHECK_EQ(plan.audio[1].name, std::string("Audio 2"));
}

} // namespace

int main()
{
  testValidation();
  testRange();
  testPieces();
  testWholeFile();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
