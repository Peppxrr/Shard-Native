// The editing rules, ported from the old app's scripts/test-editor.mjs, plus
// saved edits and the export size.
#include "editor/model.h"
#include "editor/timeline_scale.h"
#include "test_util.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>

using namespace shard;
using namespace shard::ui::editor;

namespace {

using Placement = std::vector<std::array<double, 3>>;
Placement placement(const std::vector<Clip>& clips)
{
  Placement result;
  for (const Clip& clip : clips)
    result.push_back({clip.timelineStart, clip.sourceStart, clip.sourceEnd});
  return result;
}

std::vector<contract::AudioTrackInfo> audioTracks()
{
  contract::AudioTrackInfo game, microphone;
  game.streamIndex = 1;
  game.codec = "aac";
  game.name = "Game";
  game.kind = "output";
  game.channels = 2;
  game.sampleRate = 48000;
  microphone = game;
  microphone.streamIndex = 2;
  microphone.audioIndex = 1;
  microphone.name = "Microphone";
  microphone.kind = "input";
  microphone.channels = 1;
  return {game, microphone};
}

State create(double duration) { return createState(duration, audioTracks()); }
bool contains(const std::vector<double>& values, double value)
{
  return std::find(values.begin(), values.end(), value) != values.end();
}
std::vector<double> starts(const State& state)
{
  std::vector<double> result{state.video.at(0).timelineStart};
  for (const AudioTrack& track : state.audio)
    result.push_back(track.clips.at(0).timelineStart);
  return result;
}

void testSplitDeleteMoveTrim()
{
  State state = create(60);
  state = splitClip(state, kVideo, 25);
  state = splitClip(state, kVideo, 35);
  CHECK(placement(state.video) == (Placement{{0, 0, 25}, {25, 25, 35}, {35, 35, 60}}));
  CHECK_EQ(state.selection->clip, state.video[2].id); // the right-hand clip
  CHECK(splitClip(state, kVideo, 25.01) == state);    // shorter than the shortest clip
  state = deleteClip(state, kVideo, state.video[1].id);
  CHECK(placement(state.video) == (Placement{{0, 0, 25}, {35, 35, 60}}));
  CHECK(clipAt(state.video, 30) == nullptr); // deleted time stays empty
  CHECK_EQ(timelineEnd(state), 60.0);
  const std::string last = state.video[1].id;
  CHECK_EQ(moveClip(state, kVideo, last, 10).video[1].timelineStart, 25.0); // stops at its neighbour
  state = moveClip(state, kVideo, last, 25);
  CHECK(placement(state.video) == (Placement{{0, 0, 25}, {25, 35, 60}}));
  CHECK_EQ(timelineEnd(state), 50.0);
  CHECK(moveClip(state, kVideo, state.video[0].id, -5) == state);
  state = trimClip(state, kVideo, state.video[0].id, Edge::Start, 5);
  CHECK(placement(state.video)[0] == (std::array<double, 3>{5, 5, 25})); // the end stays in place
  state = trimClip(state, kVideo, state.video[0].id, Edge::Start, -10);
  CHECK(placement(state.video)[0] == (std::array<double, 3>{0, 0, 25}));
  state = trimClip(state, kVideo, state.video[0].id, Edge::End, 40);
  CHECK_EQ(state.video[0].end(), 25.0); // cannot overlap the next clip
  state = trimClip(state, kVideo, state.video[1].id, Edge::End, 80);
  CHECK_EQ(state.video[1].sourceEnd, 60.0); // cannot pass the end of the source
}

void testSeparatedAudio()
{
  State state = separateAudio(create(30));
  const std::string game = state.audio[0].clips[0].id;
  state = trimClip(state, kVideo, state.video[0].id, Edge::End, 20, true);
  CHECK(placement(state.audio[0].clips) == (Placement{{0, 0, 30}})); // Alt leaves audio alone
  state = trimClip(state, 1, game, Edge::Start, 4);
  CHECK(placement(state.audio[0].clips) == (Placement{{4, 4, 30}}));
  CHECK(placement(state.video) == (Placement{{0, 0, 20}})); // trimming audio never touches video
  state = moveClip(state, 1, game, 10);
  CHECK_EQ(timelineEnd(state), 36.0); // audio past the last video clip counts
  CHECK(trackClips(linkAudio(state), 1) == linkAudio(state).video);
  CHECK(placement(trackClips(create(30), 2)) == (Placement{{0, 0, 30}}));

  // S cuts every track under the playhead; a track with nothing there stays whole.
  State cut = splitAllTracks(state, 15);
  CHECK(placement(cut.video) == (Placement{{0, 0, 15}, {15, 15, 20}}));
  CHECK(placement(cut.audio[0].clips) == (Placement{{10, 4, 9}, {15, 9, 30}}));
  CHECK(placement(cut.audio[1].clips) == (Placement{{0, 0, 15}, {15, 15, 30}}));
  cut = splitAllTracks(cut, 5);
  CHECK(placement(cut.audio[0].clips) == (Placement{{10, 4, 9}, {15, 9, 30}}));
  CHECK_EQ(cut.video.size(), size_t{3});
  CHECK_EQ(cut.audio[1].clips.size(), size_t{3});

  // The nearest edge within the threshold wins, a clip never snaps to itself.
  const Snap near = snapOffset({9.875, 19.875}, {0, 10, 25}, 0.25);
  CHECK_EQ(near.offset, 0.125);
  CHECK(near.target == 10.0);
  const Snap none = snapOffset({12}, {0, 10, 25}, 0.2);
  CHECK_EQ(none.offset, 0.0);
  CHECK(!none.target);
  const std::vector<double> targets = snapTargets(state, kVideo, state.video[0].id, 7);
  CHECK(contains(targets, 7) && contains(targets, 10) && contains(targets, 36));
  CHECK(!contains(targets, 20));
}

// Video edges catch up with the audio's own edges, crop it reversibly and
// respect what the user did to the audio.
void testAudioFollowsVideoTrims()
{
  State state = separateAudio(create(30));
  const std::string audio = state.audio[0].clips[0].id;
  const auto game = [&] { return placement(trackClips(state, 1)); };
  const auto trimVideo = [&](Edge edge, double time, bool alone = false) {
    state = trimClip(state, kVideo, "clip-0", edge, time, alone);
  };
  state = trimClip(state, 1, audio, Edge::Start, 5);
  state = trimClip(state, 1, audio, Edge::End, 25);
  trimVideo(Edge::Start, 3);
  CHECK(game() == (Placement{{5, 5, 25}}));
  trimVideo(Edge::Start, 8);
  trimVideo(Edge::End, 20);
  CHECK(game() == (Placement{{8, 8, 20}}));
  trimVideo(Edge::Start, 2);
  trimVideo(Edge::End, 29);
  CHECK(game() == (Placement{{5, 5, 25}}));
  trimVideo(Edge::End, 18);
  state = trimClip(state, 1, audio, Edge::Start, 7);
  trimVideo(Edge::End, 28);
  CHECK(game() == (Placement{{7, 7, 25}}));
  trimVideo(Edge::Start, 12, true);
  CHECK(game() == (Placement{{7, 7, 25}}));

  // Audio that a trim hides completely comes back.
  state = separateAudio(create(30));
  state = trimClip(state, 1, audio, Edge::End, 5);
  trimVideo(Edge::Start, 10);
  CHECK(game().empty());
  CHECK_EQ(state.audio[0].clips.size(), size_t{1});
  trimVideo(Edge::Start, 0);
  CHECK(game() == (Placement{{0, 0, 5}}));

  // Trims made while the audio was linked stay reversible after separating.
  state = trimClip(create(30), kVideo, "clip-0", Edge::End, 20);
  state = separateAudio(state);
  trimVideo(Edge::End, 28);
  CHECK(game() == (Placement{{0, 0, 28}}));
  state = moveLinkedClips(state, kVideo, "clip-0", 5);
  trimVideo(Edge::End, 35);
  CHECK(game() == (Placement{{5, 0, 30}}));

  state = trimClip(create(30), 1, "clip-0", Edge::Start, 5);
  CHECK(placement(state.video) == (Placement{{0, 0, 30}}));
  CHECK(game() == (Placement{{5, 5, 30}}));
  state = trimClipToPlayhead(create(30), kVideo, "clip-0", 25, true);
  CHECK(game() == (Placement{{0, 0, 30}}));

  // Audio that was split on its own still follows, and keeps its cuts.
  state = splitClip(separateAudio(create(30)), 1, 10);
  trimVideo(Edge::Start, 12);
  CHECK(game() == (Placement{{12, 12, 30}}));
  trimVideo(Edge::Start, 0);
  CHECK(game() == (Placement{{0, 0, 10}, {10, 10, 30}}));
}

// Moving a group keeps the offsets inside it and stops at any member's neighbour.
void testGroups()
{
  State grouped = separateAudio(create(30));
  const std::string video = grouped.video[0].id, game = grouped.audio[0].clips[0].id, mic = grouped.audio[1].clips[0].id;
  grouped = moveLinkedClips(grouped, 1, game, 3, true);
  grouped = moveLinkedClips(grouped, 2, mic, 5, true);
  grouped = moveLinkedClips(grouped, kVideo, video, 10);
  CHECK(starts(grouped) == (std::vector<double>{10, 13, 15}));
  CHECK(placement(grouped.audio[0].clips) == (Placement{{13, 0, 30}}));
  CHECK(placement(grouped.audio[1].clips) == (Placement{{15, 0, 30}}));
  grouped = moveLinkedClips(grouped, 1, game, -5);
  CHECK(starts(grouped) == (std::vector<double>{0, 3, 5}));
  CHECK_EQ(linkedClips(grouped, 1, game).size(), size_t{3});
  const std::vector<double> targets = snapTargets(grouped, kVideo, video, 7, true);
  CHECK(contains(targets, 0) && contains(targets, 7));
  CHECK(!contains(targets, 3) && !contains(targets, 35)); // members do not snap to their own old edges
  CHECK(contains(snapTargets(grouped, kVideo, video, 7), 3));

  const State linked = create(20);
  const State alone = moveLinkedClips(linked, kVideo, "clip-0", 10, true);
  CHECK(!alone.audioLinked);
  CHECK(placement(alone.video) == (Placement{{10, 0, 20}}));
  CHECK(placement(alone.audio[0].clips) == (Placement{{0, 0, 20}}));
  CHECK(exportRange(alone) == (TimeRange{0, 30})); // audio first, video black until 10
  CHECK(placement(moveLinkedClips(alone, kVideo, "clip-0", 12).audio[0].clips) == (Placement{{2, 0, 20}}));
  CHECK(moveLinkedClips(linked, kVideo, "clip-0", 0, true) == linked);
  CHECK(placement(trimClip(linked, kVideo, "clip-0", Edge::Start, 4, true).audio[0].clips) == (Placement{{0, 0, 20}}));
  // The name of the linked clip works for the audio copy it turns into.
  CHECK(placement(moveLinkedClips(linked, 1, "clip-0", 4, true).audio[0].clips) == (Placement{{4, 0, 20}}));

  State cut = splitLinkedClips(separateAudio(linked), 10);
  CHECK(cut.audio[0].clips.size() == 2 && cut.audio[1].clips.size() == 2);
  const std::string right = cut.video[1].id;
  cut = moveLinkedClips(cut, kVideo, right, 15);
  cut = moveLinkedClips(cut, 1, cut.audio[0].clips[1].id, 17, true);
  cut = moveLinkedClips(cut, kVideo, right, 5);
  CHECK(placement(cut.video) == (Placement{{0, 0, 10}, {10, 10, 20}}));
  CHECK(placement(cut.audio[0].clips) == (Placement{{0, 0, 10}, {12, 10, 20}}));
  CHECK_EQ(linkedClips(cut, kVideo, right).size(), size_t{3}); // the left side is another group
  const State lone = splitLinkedClips(linked, 10, true);
  CHECK_EQ(lone.video.size(), size_t{2});
  CHECK(lone.audio[0].clips.size() == 1 && lone.audio[1].clips.size() == 1);
  CHECK(splitLinkedClips(cut, 15, true, Selection{kVideo, cut.video[0].id}) == cut);
  CHECK(placement(splitLinkedClips(grouped, 15).audio[0].clips) == (Placement{{3, 0, 12}, {15, 12, 30}}));

  History history(linked);
  CHECK(history.commit(alone));
  CHECK(history.undo());
  CHECK(history.present() == linked); // the move and the separation are one step
}

void testExportRange()
{
  State state = moveLinkedClips(create(20), kVideo, "clip-0", 10);
  CHECK(exportRange(state) == (TimeRange{10, 30}));
  CHECK_EQ(state.video[0].timelineStart, 10.0);
  state = deleteClip(state, kVideo, "clip-0");
  CHECK(exportRange(state) == (TimeRange{0, 0}));
  CHECK(!state.selection);

  // Excluded tracks do not lengthen the export, muted ones do.
  state = moveLinkedClips(separateAudio(create(20)), 1, "clip-0-a1", 10, true);
  CHECK(exportRange(state) == (TimeRange{0, 30}));
  TrackChange change;
  change.muted = true;
  CHECK(exportRange(updateAudioTrack(state, 1, change)) == (TimeRange{0, 30}));
  change.included = false;
  CHECK(exportRange(updateAudioTrack(state, 1, change)) == (TimeRange{0, 20}));
}

void testGapsAndSound()
{
  State state = separateAudio(create(20));
  CHECK(videoGaps(state).empty());
  state = moveLinkedClips(state, kVideo, "clip-0", 10, true);
  state = deleteClip(splitLinkedClips(state, 15, true), kVideo, "clip-0-L3");
  CHECK(videoGaps(state) == (std::vector<TimeRange>{{0, 15}}));
  state = moveLinkedClips(state, 1, "clip-0-a1", 14, true);
  CHECK(videoGaps(state) == (std::vector<TimeRange>{{0, 15}, {30, 34}}));
  CHECK(audibleRanges(state) == (std::vector<TimeRange>{{0, 34}}));
  TrackChange change;
  change.muted = true;
  state = updateAudioTrack(state, 2, change);
  CHECK(audibleRanges(state) == (std::vector<TimeRange>{{14, 34}}));
  state = updateAudioTrack(state, 1, change);
  CHECK_EQ(audibleTracks(state).size(), size_t{2});
  CHECK(videoGaps(createState(0, {})).empty());
}

void testTracks()
{
  const State state = create(20);
  TrackChange change;
  change.volume = 5;
  CHECK_EQ(updateAudioTrack(state, 1, change).audio[0].volume, 2.0);
  change.volume = -1;
  CHECK_EQ(updateAudioTrack(state, 2, change).audio[1].volume, 0.0);
  change.volume = NAN;
  CHECK(updateAudioTrack(state, 1, change) == state);
  change.volume = 1;
  CHECK(updateAudioTrack(state, 1, change) == state);
  const State less = deleteAudioTrack(state, 1);
  CHECK_EQ(less.audio.size(), size_t{1});
  CHECK(findAudio(less, 1) == nullptr);
  CHECK(deleteAudioTrack(less, 1) == less);
  CHECK_EQ(resetState(less, audioTracks()).audio.size(), size_t{2});

  const State silent = createState(20, {});
  CHECK(trimClip(silent, kVideo, "clip-0", Edge::End, 10).video[0].audioTrim == std::nullopt);
  CHECK(createState(0, audioTracks()).video.empty());
  CHECK(createState(NAN, audioTracks()).duration == 0);
}

void testHistory()
{
  History history(create(30));
  CHECK(!history.canUndo() && !history.canRedo());
  CHECK(!history.commit(history.present()));
  CHECK(history.commit(splitClip(history.present(), kVideo, 10)));
  CHECK_EQ(history.present().video.size(), size_t{2});
  CHECK(history.undo());
  CHECK_EQ(history.present().video.size(), size_t{1});
  CHECK(history.redo());
  CHECK_EQ(history.present().video.size(), size_t{2});
  CHECK(history.undo());
  history.select(std::nullopt);
  CHECK(history.canRedo()); // selecting is no edit
  CHECK(history.commit(trimClip(history.present(), kVideo, "clip-0", Edge::Start, 5)));
  CHECK(!history.canRedo());

  for (int i = 0; i < 150; ++i)
    history.commit(trimClip(history.present(), kVideo, "clip-0", Edge::Start, i % 2 ? 1 : 2));
  int steps = 0;
  while (history.undo())
    ++steps;
  CHECK_EQ(steps, 100);
}

void testClock()
{
  CHECK_EQ(formatClock(13.21, true), std::string("0:13.210"));
  CHECK_EQ(formatClock(21.4, false), std::string("0:21"));
  CHECK_EQ(formatClock(3725.5, true), std::string("1:02:05.500"));
  CHECK_EQ(formatClock(59.9996, true), std::string("1:00.000"));
  CHECK_EQ(formatClock(-3, true), std::string("0:00.000"));
  CHECK_EQ(parseClock("0:08.600").value_or(-1), 8.6);
  CHECK_EQ(parseClock(" 1:02:05.5 ").value_or(-1), 3725.5);
  CHECK_EQ(parseClock("65.25").value_or(-1), 65.25);
  CHECK_EQ(parseClock("75:00").value_or(-1), 4500.0);
  CHECK(!parseClock(""));
  CHECK(!parseClock("1:60"));
  CHECK(!parseClock("1.5:00"));
  CHECK(!parseClock("-3"));
  CHECK(!parseClock("1:2:3:4"));
  CHECK(!parseClock("abc"));
  CHECK(!parseClock("1:"));
  for (const double t : {0.0, 0.05, 8.6, 61.999, 3599.5, 7322.123})
    CHECK(std::abs(parseClock(formatClock(t, true)).value_or(-1) - t) < 0.0006);

  // A moving slider is one step.
  History history(createState(10, {}));
  history.commit(splitClip(history.present(), kVideo, 4));
  history.amend(splitClip(history.present(), kVideo, 6));
  CHECK_EQ(history.present().video.size(), size_t(3));
  CHECK(history.undo());
  CHECK_EQ(history.present().video.size(), size_t(1));
  CHECK(!history.undo());

  contract::AudioTrackInfo track;
  track.audioIndex = 7;
  CHECK_EQ(colourSlot(track), 1);
  track.audioIndex = -1;
  CHECK_EQ(colourSlot(track), 5);
}

void testScale()
{
  CHECK_EQ(timeToPixel(12.5, 20, 40), 210.0);
  CHECK_EQ(pixelToTime(210, 20, 40), 12.5);

  // Labels stay unique at fractional zooms.
  for (const double duration : {3.0, 60.0, 300.0, 3605.0}) {
    for (const double zoom : {1.0, 1.4, 3.84, 8.0, 16.0}) {
      const double scale = pixelsPerSecond(duration, 1000, zoom);
      const std::vector<RulerTick> ticks = rulerTicks(duration, scale, 0, duration);
      std::set<std::string> labels;
      std::set<double> times;
      size_t labelled = 0;
      for (const RulerTick& tick : ticks) {
        times.insert(tick.time);
        CHECK(tick.time <= duration + 0.000001);
        if (tick.label.empty())
          continue;
        ++labelled;
        labels.insert(tick.label);
      }
      CHECK_EQ(labels.size(), labelled);
      CHECK_EQ(times.size(), ticks.size());
      CHECK(labelled < ticks.size());
      // A part of the ruler has exactly the ticks of the whole one.
      const double from = duration * 0.4, to = duration * 0.6;
      std::vector<RulerTick> part = rulerTicks(duration, scale, from, to);
      CHECK(!part.empty() && part.front().time <= from && !part.front().label.empty());
      for (const RulerTick& tick : ticks)
        if (tick.time >= from && tick.time <= to)
          CHECK(std::any_of(part.begin(), part.end(), [&](const RulerTick& other) {
            return other.time == tick.time && other.label == tick.label;
          }));
      const double scroll = 0.4 * duration * scale, target = duration * 0.43 + 0.123;
      CHECK(std::abs(pixelToTime(target * scale - scroll, scale, scroll) - target) < 1e-8);
    }
  }
  std::vector<double> times;
  std::vector<std::string> labels;
  for (const RulerTick& tick : rulerTicks(60, 16, 0, 5)) {
    times.push_back(tick.time);
    if (!tick.label.empty())
      labels.push_back(tick.label);
  }
  CHECK(times == (std::vector<double>{0, 1, 2, 3, 4, 5}));
  CHECK(labels == (std::vector<std::string>{"0:00", "0:05"}));
  CHECK_EQ(formatRulerTime(0.25, 0.25), std::string("0:00.25"));
  CHECK_EQ(formatRulerTime(59.999999999, 0.1), std::string("1:00.0"));
  CHECK_EQ(formatRulerTime(3600.25, 0.25), std::string("1:00:00.25"));

  const double anchored = zoomScroll(400, 250, 20, 40, 1000, 300);
  CHECK_EQ((400.0 + 250) / 20, (anchored + 250) / 40); // the time under the pointer stays
  CHECK_EQ(zoomScroll(anchored, 250, 40, 20, 1000, 300), 400.0);
  CHECK_EQ(zoomScroll(4000, 900, 40, 1000.0 / 300, 1000, 300), 0.0);

  // Everything fits at zoom 1, and the largest zoom reaches single frames.
  CHECK_EQ(pixelsPerSecond(4 * 3600, 1000, 1) * 4 * 3600, 1000.0);
  CHECK(rulerStep(pixelsPerSecond(8 * 3600, 400, 1)) * 400 / (8 * 3600) >= 72);
  CHECK(pixelsPerSecond(3600, 1000, 1e9) >= 240);
  CHECK_EQ(maxZoom(30, 1000), 16.0);
}

void testPlan()
{
  State state = separateAudio(create(30));
  state = trimClip(state, 1, "clip-0-a1", Edge::End, 5);
  state = trimClip(state, kVideo, "clip-0", Edge::Start, 10); // hides the rest of the game audio
  TrackChange change;
  change.volume = 0.5;
  change.muted = true;
  state = updateAudioTrack(state, 2, change);
  const media::TimelinePlan plan = toPlan(state);
  CHECK_EQ(plan.video.size(), size_t{1});
  CHECK(plan.video[0].timelineStart == 10 && plan.video[0].sourceStart == 10 && plan.video[0].sourceEnd == 30);
  CHECK_EQ(plan.audio.size(), size_t{2});
  CHECK(plan.audio[0].segments.empty());
  CHECK(plan.audio[1].streamIndex == 2 && plan.audio[1].muted && plan.audio[1].volume == 0.5);
  CHECK(plan.audio[1].segments.size() == 1 && plan.audio[1].segments[0].timelineStart == 10);
  CHECK_EQ(toPlan(create(30)).audio[0].segments.size(), size_t{1}); // linked audio follows the video
}

void testSavedEdit()
{
  State state = splitLinkedClips(separateAudio(create(30)), 10);
  state = moveLinkedClips(state, 1, state.audio[0].clips[1].id, 12, true);
  state = trimClip(state, kVideo, state.video[0].id, Edge::End, 8);
  TrackChange change;
  change.volume = 1.5;
  change.included = false;
  state = updateAudioTrack(state, 2, change);
  const nlohmann::json saved = nlohmann::json::parse(toJson(state).dump());
  CHECK(stateFromJson(saved, 30, audioTracks()) == state);
  CHECK(stateFromJson(toJson(create(30)), 30, audioTracks()) == create(30));

  // Field names and values of the old app's EditorState.
  const auto old = stateFromJson(nlohmann::json::parse(R"({"duration":20,"videoClips":[{"id":"clip-0","groupId":"group-0",
    "trimGroupId":"group-0","timelineStart":10,"sourceStart":0,"sourceEnd":20}],"audioLinked":false,"audioTracks":[
    {"streamIndex":1,"audioIndex":0,"codec":"aac","name":"Game","kind":"output","channels":2,"sampleRate":48000,
    "included":true,"muted":false,"volume":1,"clips":[{"id":"clip-0-a1","groupId":"group-0","trimGroupId":"group-0",
    "timelineStart":0,"sourceStart":0,"sourceEnd":20,"audioTrim":{"base":{"timelineStart":0,"sourceStart":0,
    "sourceEnd":20},"end":20}}]}],"selection":{"track":"video","clipId":"clip-0"},"revision":2})"),
                                 20, audioTracks());
  CHECK(old && old->video[0].timelineStart == 10 && old->audio.size() == 1 && old->audio[0].clips[0].audioTrim->end == 20);
  CHECK(old && old->selection == (Selection{kVideo, "clip-0"}));

  // The same file measured again may be a frame shorter.
  const auto shorter = stateFromJson(saved, 29.98, audioTracks());
  CHECK(shorter && shorter->video.back().sourceEnd == 29.98);

  // Anything that no longer fits is dropped, not repaired.
  CHECK(!stateFromJson(saved, 25, audioTracks()));
  CHECK(!stateFromJson(saved, 30, {audioTracks()[0]}));
  CHECK(!stateFromJson(nlohmann::json::array(), 30, audioTracks()));
  CHECK(!stateFromJson(nullptr, 30, audioTracks()));
  nlohmann::json broken = saved;
  broken["videoClips"][1]["timelineStart"] = 2; // overlaps the first clip
  CHECK(!stateFromJson(broken, 30, audioTracks()));
  broken = saved;
  broken["videoClips"][0]["sourceEnd"] = 300;
  CHECK(!stateFromJson(broken, 30, audioTracks()));
  broken = saved;
  broken["videoClips"][1]["id"] = broken["videoClips"][0]["id"];
  CHECK(!stateFromJson(broken, 30, audioTracks()));
  broken = saved;
  broken["audioTracks"][0].erase("volume");
  CHECK(!stateFromJson(broken, 30, audioTracks()));
  broken = saved;
  broken["selection"]["clipId"] = "gone";
  CHECK(stateFromJson(broken, 30, audioTracks()) && !stateFromJson(broken, 30, audioTracks())->selection);
}

void testExportSize()
{
  // 10 MB for 20 s: 10485760 * 8 * 0.9 / 20 / 1000 = 3775 kbps, 192 of them audio.
  CHECK_EQ(videoBudgetKbps(10, 20, true), 3583.0);
  CHECK_EQ(videoBudgetKbps(10, 20, false), 3775.0);
  CHECK_EQ(videoBudgetKbps(10, 4000, true), 100.0);
  CHECK_EQ(videoBudgetKbps(10, 0, true), 0.0);
  const State half = trimClip(create(20), kVideo, "clip-0", Edge::End, 10);
  CHECK_EQ(estimateExportBytes(half, 8e6, 10), 4e6);
  CHECK_EQ(estimateExportBytes(half, 400e6, 10), 10.0 * 1024 * 1024);
  CHECK_EQ(estimateExportBytes(createState(0, {}), 8e6, 10), 0.0);
}

} // namespace

int main()
{
  testClock();
  testSplitDeleteMoveTrim();
  testSeparatedAudio();
  testAudioFollowsVideoTrims();
  testGroups();
  testExportRange();
  testGapsAndSound();
  testTracks();
  testHistory();
  testScale();
  testPlan();
  testSavedEdit();
  testExportSize();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
