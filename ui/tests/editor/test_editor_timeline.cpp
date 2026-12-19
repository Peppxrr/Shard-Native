// Pointer, zoom and scrolling on the timeline and the maths behind its
// pictures. The drag scenarios are those of the old app's
// scripts/test-editor-timeline.cjs and timeline-browser-checks.ts.
#include "editor/timeline_control.h"
#include "editor/timeline_picture.h"
#include "test_util.h"

#include <algorithm>
#include <cmath>

using namespace shard;
using namespace shard::ui::editor;

namespace {

constexpr double kPx = 14; // pixels per second of the fixture at zoom 1
using Area = Hit::Area;

std::vector<contract::AudioTrackInfo> audioTracks()
{
  contract::AudioTrackInfo game, microphone;
  game.streamIndex = 1;
  game.name = "Game";
  microphone.streamIndex = 2;
  microphone.audioIndex = 1;
  microphone.name = "Microphone";
  return {game, microphone};
}

// A page around the timeline: keeps the history and counts what happens.
struct Fixture {
  TimelineControl timeline;
  History history;
  int scrubs = 0, seeks = 0, commits = 0;
  double time = 0;

  explicit Fixture(State state, double playhead = 35) : history(std::move(state))
  {
    timeline.onScrub = [this](double at) { ++scrubs, time = at; };
    timeline.onScrubEnd = [this](double at) { ++seeks, time = at; };
    timeline.onSelect = [this](const Selection& selection) {
      history.select(selection);
      timeline.setState(history.present());
    };
    timeline.onCommit = [this](State next) {
      ++commits;
      CHECK(history.commit(std::move(next)));
      timeline.setState(history.present());
    };
    timeline.setAudioCollapsed(false);
    timeline.setState(history.present());
    timeline.resize(66 * kPx + 16, 260, 1);
    timeline.setPlayhead(playhead);
  }

  const State& state() const { return history.present(); }
  void show(State next)
  {
    history = History(std::move(next));
    timeline.setState(state());
  }

  ClipBox box(Track track, size_t index = 0) const
  {
    for (const ClipBox& box : timeline.boxes())
      if (box.track == track && index-- == 0)
        return box;
    CHECK(!"no such clip");
    return {};
  }
  double middle(const ClipBox& box) const { return (box.top + box.bottom) / 2; }

  void drag(double seconds, bool alt = false, Track track = kVideo, bool altHalfway = false)
  {
    const ClipBox from = box(track);
    Pointer at{std::round((from.left + from.right) / 2), middle(from), alt, false};
    timeline.press(at);
    at.x = std::round(at.x + seconds * kPx);
    timeline.move(at);
    if (altHalfway)
      timeline.modifiers(at.alt = true, false);
    timeline.release(at);
  }
  void trim(Area edge, double seconds, bool alt, bool shift)
  {
    const ClipBox from = box(kVideo);
    Pointer at{edge == Area::Start ? from.left + 2 : from.right - 2, middle(from), alt, shift};
    CHECK(timeline.hit(at.x, at.y).area == edge);
    timeline.press(at);
    at.x += seconds * kPx;
    timeline.move(at);
    timeline.release(at);
  }
  std::vector<double> starts() const
  {
    std::vector<double> result{state().video.at(0).timelineStart};
    for (const AudioTrack& track : state().audio)
      result.push_back(track.clips.at(0).timelineStart);
    return result;
  }
  std::vector<double> ends() const
  {
    std::vector<double> result{state().video.at(0).end()};
    for (const AudioTrack& track : state().audio)
      result.push_back(track.clips.at(0).end());
    return result;
  }
};

bool close(const std::vector<double>& actual, const std::vector<double>& expected, double tolerance = 0.09)
{
  if (actual.size() != expected.size())
    return false;
  for (size_t i = 0; i < actual.size(); ++i)
    if (std::abs(actual[i] - expected[i]) >= tolerance)
      return false;
  return true;
}

// Twenty seconds of a minute, from 10 on; the game audio starts at 12.
State desynced()
{
  State state = createState(60, audioTracks());
  state = trimClip(state, kVideo, "clip-0", Edge::End, 20);
  state = moveLinkedClips(state, kVideo, "clip-0", 10);
  state = separateAudio(state);
  return moveLinkedClips(state, 1, state.audio[0].clips[0].id, 12, true);
}

void testDragging()
{
  Fixture page(desynced());
  CHECK(std::abs(page.timeline.pxPerSecond() - kPx) < 1e-9);
  page.drag(5);
  CHECK(close(page.starts(), {15, 17, 15}));
  page.drag(3, true);
  CHECK(close(page.starts(), {18, 17, 15}));
  page.drag(2); // a plain drag keeps the offsets of earlier edits
  CHECK(close(page.starts(), {20, 19, 17}));
  CHECK_EQ(page.commits, 3);

  page.show(desynced());
  page.drag(4.7);
  CHECK(close(page.starts(), {15, 17, 15}, 1e-6)); // the end snaps onto the playhead
  page.show(desynced());
  page.timeline.setSnapping(false);
  page.drag(4.7);
  CHECK(close(page.starts(), {14.7, 16.7, 14.7}));
  page.timeline.setSnapping(true);
  page.show(desynced());
  page.drag(4.7, true);
  CHECK(close(page.starts(), {14.7, 12, 10}));
  page.show(desynced());
  page.drag(4.7, false, kVideo, true); // Alt halfway starts again from the original positions
  CHECK(close(page.starts(), {14.7, 12, 10}));
  page.drag(2, true, 1);
  CHECK(close(page.starts(), {14.7, 14, 10}));
  CHECK(page.state().selection == (Selection{1, "clip-0-a1"}));

  int grouped = 0, selected = 0;
  for (const ClipBox& box : page.timeline.boxes()) {
    grouped += box.grouped;
    selected += box.selected;
  }
  CHECK_EQ(grouped, 2);
  CHECK_EQ(selected, 1);

  page.history.commit(splitLinkedClips(page.state(), 20));
  CHECK(page.state().video.size() == 2 && page.state().audio[0].clips.size() == 2 && page.state().audio[1].clips.size() == 2);
  CHECK(std::abs(exportRange(page.state()).start - 10) < 0.05);
  CHECK(std::abs(exportRange(page.state()).duration() - 24.7) < 0.09);
}

void testTrimming()
{
  State soft = separateAudio(createState(60, audioTracks()));
  soft = trimClip(soft, 1, soft.audio[0].clips[0].id, Edge::Start, 5);
  soft = trimClip(soft, 1, soft.audio[0].clips[0].id, Edge::End, 15);
  soft = trimClip(soft, kVideo, "clip-0", Edge::End, 30);
  Fixture page(soft, 40);
  page.trim(Area::Start, 8, false, true);
  CHECK(close(page.starts(), {8, 8, 8}));
  page.trim(Area::Start, -5, false, true);
  CHECK(close(page.starts(), {3, 5, 3}));
  page.trim(Area::End, -18, true, false);
  CHECK(close(page.ends(), {12, 15, 30}));
  CHECK_EQ(page.commits, 3);

  // Snapping: the audio that ends at 15 holds the video edge, and shows where.
  const ClipBox box = page.box(kVideo);
  Pointer at{box.right - 1, page.middle(box)};
  page.timeline.press(at);
  at.x += 3 * kPx + 5;
  page.timeline.move(at);
  CHECK(page.timeline.guide() == 15.0);
  CHECK(page.timeline.state().video[0].end() == 15);
  CHECK(page.state().video[0].end() < 13); // nothing is edited before the release
  page.timeline.modifiers(false, true);
  CHECK(!page.timeline.guide());
  page.timeline.cancel();
  CHECK(close({page.timeline.state().video[0].end()}, {12}));
  CHECK_EQ(page.commits, 3);
}

void testLinkedAudioLanes()
{
  // Linked audio moves the video, but its edges trim the audio alone.
  Fixture page(createState(60, audioTracks()), 40);
  page.history.commit(trimClip(page.state(), kVideo, "clip-0", Edge::End, 20));
  page.timeline.setState(page.state());
  page.drag(5, false, 1);
  CHECK(page.state().audioLinked);
  CHECK(close({page.state().video[0].timelineStart}, {5}));
  const ClipBox audio = page.box(2);
  CHECK(audio.grouped && !audio.selected);
  Pointer at{audio.left + 1, page.middle(audio), false, true};
  page.timeline.press(at);
  at.x += 3 * kPx;
  page.timeline.release(at);
  CHECK(!page.state().audioLinked);
  CHECK(close(page.starts(), {5, 5, 8}));
  CHECK(page.state().selection == (Selection{2, "clip-0-a2"}));
  CHECK(page.history.undo());
  CHECK(page.state().audioLinked);

  // Collapsed there is only the video, with the audio in it.
  page.timeline.setState(page.state());
  const double expanded = page.timeline.naturalHeight();
  page.timeline.setAudioCollapsed(true);
  CHECK_EQ(page.timeline.lanes().size(), size_t{1});
  CHECK(page.timeline.lanes()[0].mix);
  CHECK(page.timeline.naturalHeight() < expanded);
  CHECK_EQ(page.timeline.boxes().size(), page.state().video.size());
  page.show(desynced());
  CHECK_EQ(page.timeline.boxes().size(), page.state().video.size());
  const ClipBox video = page.box(kVideo);
  CHECK(page.timeline.hit((video.left + video.right) / 2, video.bottom - 2).area == Area::Clip);
  page.show(createState(60, {})); // nothing to put into it
  CHECK(!page.timeline.lanes()[0].mix);
}

void testClicksAndScrubbing()
{
  Fixture page(desynced());
  const ClipBox box = page.box(kVideo);
  Pointer at{page.timeline.xOf(16), page.middle(box)};
  page.timeline.press(at);
  at.x += 2; // too short for a drag
  page.timeline.move(at);
  page.timeline.release(at);
  CHECK_EQ(page.seeks, 1);
  CHECK(close({page.time}, {16}, 1e-9));
  CHECK_EQ(page.commits, 0);
  CHECK(page.state().selection == (Selection{kVideo, "clip-0"}));

  // Ruler and empty space scrub, past the ends as well.
  at = {page.timeline.xOf(40), 5};
  page.timeline.press(at);
  CHECK(page.timeline.scrubbing());
  CHECK(page.scrubs == 1 && close({page.time}, {40}, 1e-9));
  at.x = page.timeline.xOf(22);
  page.timeline.move(at);
  CHECK(page.scrubs == 2 && close({page.time}, {22}, 1e-9));
  at.x = -500;
  page.timeline.release(at);
  CHECK(page.seeks == 2 && page.time == 0 && !page.timeline.active());
  page.timeline.press({page.timeline.xOf(50), page.middle(box)});
  CHECK(page.timeline.scrubbing());
  page.timeline.move({1e6, 0});
  CHECK_EQ(page.time, page.timeline.length());

  // Losing the pointer keeps the last position, and zooming does the same.
  page.timeline.cancel();
  CHECK(page.seeks == 3 && page.time == page.timeline.length());
  page.timeline.cancel();
  CHECK_EQ(page.seeks, 3);
  page.timeline.press({page.timeline.xOf(50), 5});
  page.timeline.zoomTo(2);
  CHECK(page.seeks == 4 && !page.timeline.active());
  page.timeline.move({100, 5});
  CHECK(close({page.time}, {50}, 1e-9));

  // Another edit, such as an undo, ends a drag.
  page.timeline.zoomTo(1);
  const ClipBox clip = page.box(kVideo);
  at = {page.timeline.xOf(16), page.middle(clip)};
  page.timeline.press(at);
  at.x += 50;
  page.timeline.move(at);
  CHECK(page.timeline.moving());
  page.history.commit(deleteClip(page.state(), 1, "clip-0-a1"));
  page.timeline.setState(page.state());
  CHECK(!page.timeline.active());
  page.timeline.release(at);
  CHECK_EQ(page.commits, 0);

  CHECK(page.timeline.hit(-1, 5).area == Area::None);
  CHECK(page.timeline.hit(5, 1000).area == Area::None);
}

void testEdges()
{
  Fixture page(splitLinkedClips(createState(60, audioTracks()), 30));
  const ClipBox left = page.box(kVideo, 0), right = page.box(kVideo, 1);
  const double y = page.middle(left);
  // At a cut both edges can be reached.
  CHECK(page.timeline.hit(left.right - 2, y) == (Hit{Area::End, kVideo, left.clip.id, page.timeline.timeAt(left.right - 2)}));
  CHECK_EQ(page.timeline.hit(right.left + 2, y).clip, right.clip.id);
  CHECK(page.timeline.hit(right.left + 2, y).area == Area::Start);
  CHECK(page.timeline.hit(right.right + 2, y).area == Area::End);
  CHECK(page.timeline.hit(right.right + 20, y).area == Area::Lane);
  // A clip of a few pixels can still be moved.
  page.show(trimClip(createState(60, audioTracks()), kVideo, "clip-0", Edge::End, 1));
  const ClipBox tiny = page.box(kVideo);
  CHECK(page.timeline.hit((tiny.left + tiny.right) / 2, y).area == Area::Clip);
}

void testZoomAndScroll()
{
  Fixture page(createState(60, audioTracks()), 33);
  TimelineControl& timeline = page.timeline;
  CHECK(!timeline.thumbX() && !timeline.thumbY() && timeline.largestScrollX() == 0);
  const double under = timeline.timeAt(700);
  for (int i = 0; i < 5; ++i)
    timeline.wheel(0, -1, {700, 60}, true);
  CHECK(timeline.zoom() > 4);
  CHECK(std::abs(timeline.timeAt(700) - under) < 1 / timeline.pxPerSecond());
  for (int i = 0; i < 20; ++i)
    timeline.wheel(0, 1, {700, 60}, true);
  CHECK(timeline.zoom() == 1 && timeline.scrollX() == 0);

  // Without a pointer the playhead stays where it is, if it can be seen.
  const double head = timeline.xOf(33);
  timeline.zoomTo(3);
  CHECK(std::abs(timeline.xOf(33) - head) <= 1);
  timeline.scrollTo(0, 0);
  const double middle = timeline.timeAt(timeline.width() / 2);
  timeline.zoomTo(6);
  CHECK(std::abs(timeline.xOf(middle) - timeline.width() / 2) <= 1);
  timeline.zoomTo(1e9);
  CHECK_EQ(timeline.zoom(), timeline.largestZoom());

  // The scroll bar follows the pointer and stops at the ends.
  timeline.zoomTo(4);
  const auto thumb = timeline.thumbX();
  CHECK(thumb && std::abs(thumb->length - 924 / 4.0) < 1);
  const double y = timeline.height() - 3;
  CHECK(timeline.hit(thumb->at + 5, y).area == Area::ScrollBar);
  timeline.press({thumb->at + 5, y});
  timeline.move({-4000, y});
  CHECK_EQ(timeline.scrollX(), 0.0);
  timeline.move({4000, y});
  CHECK_EQ(timeline.scrollX(), std::round(timeline.largestScrollX()));
  timeline.release({4000, y});
  CHECK_EQ(page.seeks + page.scrubs, 0);
  timeline.wheel(0, -2, {700, 60}, false); // nothing above or below: moves along the time
  CHECK(timeline.scrollX() < timeline.largestScrollX() - 100);

  // Playing turns the page only while the playhead is in view.
  timeline.scrollTo(0, 0);
  timeline.setPlayhead(15, true);
  CHECK_EQ(timeline.scrollX(), 0.0);
  timeline.setPlayhead(17, true);
  CHECK(timeline.scrollX() > 500 && timeline.xOf(17) > 0 && timeline.xOf(17) < 200);
  timeline.scrollTo(0, 0);
  timeline.setPlayhead(17.1, true);
  CHECK_EQ(timeline.scrollX(), 0.0);

  // Dragging past the side scrolls, and the dragged time keeps up.
  timeline.press({900, 5});
  timeline.move({990, 5});
  const double before = page.time;
  for (int i = 0; i < 30; ++i)
    CHECK(timeline.tick(1 / 60.0));
  CHECK(page.time > before + 1);
  CHECK_EQ(page.time, timeline.timeAt(990));
  timeline.move({400, 5});
  CHECK(!timeline.tick(1 / 60.0));
  timeline.release({400, 5});
  CHECK(!timeline.tick(1 / 60.0));
}

void testLanes()
{
  Fixture page(createState(60, audioTracks()));
  TimelineControl& timeline = page.timeline;
  CHECK_EQ(timeline.lanes().size(), size_t{3});
  timeline.resize(800, 130, 1); // too low for three lanes
  CHECK(timeline.largestScrollY() > 0);
  timeline.wheel(0, 10, {10, 60}, false);
  CHECK_EQ(timeline.scrollY(), timeline.largestScrollY());
  const Lane& last = timeline.lanes().back();
  CHECK(std::abs(timeline.metrics().ruler + last.top + last.height - timeline.scrollY() - (130 - timeline.metrics().bar)) < 1);

  // The bar at the side is grabbed where its thumb is, clips go on beside it.
  const auto thumb = timeline.thumbY();
  CHECK(thumb && std::abs(thumb->at + thumb->length - (130 - timeline.metrics().bar)) <= 1);
  const double side = timeline.width() - 3, grip = thumb ? thumb->at + 3 : 0;
  CHECK(timeline.hit(side, grip).area == Area::ScrollBarY);
  CHECK(timeline.hit(side, timeline.metrics().ruler + 1).area != Area::ScrollBarY);
  timeline.press({side, grip});
  CHECK(timeline.scrolling());
  timeline.move({side, -500});
  CHECK_EQ(timeline.scrollY(), 0.0);
  timeline.release({side, -500});
  CHECK(!timeline.scrolling());
  CHECK_EQ(page.commits + page.seeks, 0);
  timeline.resize(800, 900, 1);
  CHECK(timeline.largestScrollY() == 0 && timeline.scrollY() == 0);
  CHECK(timeline.lanes()[0].height <= 2 * timeline.metrics().video);
  timeline.resize(1200, 390, 1.5);
  CHECK_EQ(timeline.metrics().ruler, 39.0);
  timeline.setState(createState(60, {}));
  CHECK_EQ(timeline.lanes().size(), size_t{1});
  timeline.setState(createState(0, {}));
  CHECK(timeline.boxes().empty() && timeline.length() == 1);
}

void testWaveforms()
{
  std::vector<float> values(8000, 0.2f);
  values[4000] = 0.9f;
  const Peaks peaks(100, values);
  CHECK_EQ(peaks.between(0, 100), 0.9f);  // from a coarse copy
  CHECK_EQ(peaks.between(50, 50.02), 0.9f);
  CHECK_EQ(peaks.between(10, 11), 0.2f);
  CHECK_EQ(peaks.between(100, 120), 0.f);
  CHECK_EQ(peaks.between(-5, 0), 0.f);
  CHECK_EQ(peaks.reference(), 0.2f);      // one click does not make the rest look silent
  const float halfway = peaks.between(50.0125, 50.0126); // between two values
  CHECK(halfway > 0.5f && halfway < 0.6f);
  for (const float column : waveColumns(peaks, 0, 1, 100))
    CHECK_EQ(column, 1.f);
  CHECK_EQ(waveColumns(peaks, 99, 1, 3)[2], 0.f);
  CHECK_EQ(Peaks(10, {}).between(0, 10), 0.f);
  CHECK_EQ(loudReference({0, 0, 0}), 1.f);

  State state = createState(100, audioTracks());
  PeakMap map{{1, std::make_shared<Peaks>(100, std::vector<float>(1000, 0.4f))},
              {2, std::make_shared<Peaks>(100, std::vector<float>(1000, 0.1f))}};
  TrackChange change;
  change.volume = 2;
  state = updateAudioTrack(state, 2, change);
  CHECK(std::abs(mixColumns(state, map, 0, 1, 10)[5] - 0.6f) < 0.001f);
  change.muted = true;
  state = updateAudioTrack(state, 2, change);
  CHECK(std::abs(mixColumns(state, map, 0, 1, 10)[5] - 0.4f) < 0.001f);
  CHECK(std::abs(mixReference(state, map) - 0.4f) < 0.001f);
  state = updateAudioTrack(state, 1, change); // nothing to hear: shows that there is audio
  CHECK(std::abs(mixColumns(state, map, 0, 1, 10)[5] - 0.5f) < 0.001f);
  state = moveLinkedClips(trimClip(state, kVideo, "clip-0", Edge::End, 5), kVideo, "clip-0", 3);
  const std::vector<float> moved = mixColumns(state, map, 0, 1, 10);
  CHECK(moved[2] == 0 && moved[3] > 0 && moved[7] > 0 && moved[8] == 0);
  CHECK(audibleRanges(state) == (std::vector<TimeRange>{{3, 8}}));
}

void testFilmstrip()
{
  // Zoomed in on an hour only the visible tiles come back.
  const ClipRange hour{0, 0, 3600};
  const std::vector<FilmTile> tiles = filmTiles(hour, -100000, 100, 120, 0, 1200, 3600);
  CHECK(tiles.size() >= 10 && tiles.size() <= 12);
  CHECK_EQ(tiles.front().left, 0.0);
  CHECK_EQ(tiles.back().right, 1200.0);
  for (size_t i = 1; i < tiles.size(); ++i)
    CHECK_EQ(tiles[i].left, tiles[i - 1].right);
  for (const FilmTile& tile : tiles) {
    const double middle = ((tile.left + tile.right) / 2 + 100000) / 100;
    CHECK(std::abs(tile.time - middle) <= 1.2);
    CHECK(std::abs((tile.cropRight - tile.cropLeft) * 120 - (tile.right - tile.left)) < 1e-6);
  }

  // Trimming the start uncovers or hides pictures, it does not shift them.
  const std::vector<FilmTile> whole = filmTiles({0, 0, 60}, 0, 20, 100, 0, 1200, 60);
  const std::vector<FilmTile> trimmed = filmTiles({7, 7, 60}, 140, 20, 100, 0, 1200, 60);
  CHECK_EQ(trimmed.front().left, 140.0);
  CHECK(std::abs(trimmed.front().cropLeft - 0.4) < 1e-9);
  CHECK_EQ(trimmed[1].left, whole[2].left);
  CHECK_EQ(trimmed[1].time, whole[2].time);
  // A little more zoom asks for the same times again.
  const std::vector<FilmTile> zoomed = filmTiles({0, 0, 60}, 0, 20.5, 100, 0, 100, 60);
  CHECK_EQ(zoomed.front().time, whole.front().time);
  CHECK(filmTiles(hour, 5000, 1, 100, 0, 1200, 3600).empty());
  CHECK(filmTiles(hour, 0, 1, 0, 0, 1200, 3600).empty());
}

void testDroppedFrames()
{
  std::vector<contract::ClipLagSegment> segments(2);
  segments[0].start = 4;
  segments[0].end = 6;
  segments[1].start = 30;
  segments[1].end = 31;
  State state = createState(60, audioTracks());
  state = splitLinkedClips(state, 5);
  state = trimClip(state, kVideo, state.video[1].id, Edge::End, 25);
  state = moveLinkedClips(state, kVideo, state.video[1].id, 10);
  const std::vector<LagSpan> spans = lagSpans(state, segments);
  CHECK_EQ(spans.size(), size_t{2}); // once on each side of the cut, the other was cut off
  CHECK(spans[0].time == (TimeRange{4, 5}) && spans[1].time == (TimeRange{10, 11}));
  CHECK(spans[0].segment == 0 && spans[1].segment == 0);
}

} // namespace

int main()
{
  testDragging();
  testTrimming();
  testLinkedAudioLanes();
  testClicksAndScrubbing();
  testEdges();
  testZoomAndScroll();
  testLanes();
  testWaveforms();
  testFilmstrip();
  testDroppedFrames();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
