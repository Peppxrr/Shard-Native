// The edit itself: clips on tracks, groups, history. No UI and no clock, so
// every rule can be tested. All functions return a new state; an edit that
// changes nothing returns an equal one.
//
// Times are seconds. A clip shows the source range [sourceStart, sourceEnd)
// from timelineStart on. Clips of one track never overlap; timeline time that
// no clip covers is black video and silent audio.
#pragma once

#include "shard/contract/rpc.h"
#include "shard/media/types.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace shard::ui::editor {

// The video track, or the stream index of an audio track.
using Track = int;
inline constexpr Track kVideo = -1;

inline constexpr double kMinClipSeconds = 0.05;

struct ClipRange {
  double timelineStart = 0;
  double sourceStart = 0;
  double sourceEnd = 0;

  double length() const { return sourceEnd - sourceStart; }
  double end() const { return timelineStart + sourceEnd - sourceStart; }
  bool operator==(const ClipRange&) const = default;
};

// A video trim laid over an audio clip without touching the range the user
// gave the audio itself, so extending the video brings the audio back.
struct AudioTrim {
  ClipRange base;
  std::optional<double> start, end; // timeline seconds
  bool operator==(const AudioTrim&) const = default;
};

struct Clip : ClipRange {
  std::string id;
  // Clips that move and split together. Never changes their coordinates.
  std::string group;
  // Audio that was split on its own still follows the trims of this video
  // group, without moving along with it. Empty: same as `group`.
  std::string trimGroup;
  std::optional<AudioTrim> audioTrim;

  const ClipRange& range() const { return *this; }
  bool operator==(const Clip&) const = default;
};

struct AudioTrack {
  contract::AudioTrackInfo info;
  bool included = true;
  bool muted = false;
  double volume = 1; // 0..2
  // The track's own clips once audio is separated; empty while it is linked.
  std::vector<Clip> clips;
  bool operator==(const AudioTrack& other) const;
};

struct Selection {
  Track track = kVideo;
  std::string clip;
  bool operator==(const Selection&) const = default;
};

struct State {
  double duration = 0; // of the source
  std::vector<Clip> video;
  // Linked audio follows the video clips; separated tracks have their own.
  bool audioLinked = true;
  std::vector<AudioTrack> audio;
  std::optional<Selection> selection;
  int revision = 0; // one more with every edit; makes new clip ids unique
  bool operator==(const State&) const = default;
};

State createState(double duration, const std::vector<contract::AudioTrackInfo>& tracks);
// The whole clip again, with `tracks`. The next edit still gets new clip ids.
State resetState(const State& state, const std::vector<contract::AudioTrackInfo>& tracks);

// --- reading -----------------------------------------------------------------

const AudioTrack* findAudio(const State& state, Track track);
// While audio is linked, every audio edit is a video edit.
Track owningTrack(const State& state, Track track);
// What the track plays. Fully cropped audio is left out.
std::vector<Clip> trackClips(const State& state, Track track);
const Clip* findClip(const std::vector<Clip>& clips, const std::string& id);
// The clip covering `time`. A clip's end belongs to what follows.
const Clip* clipAt(const std::vector<Clip>& clips, double time);

struct Member {
  Track track = kVideo;
  Clip clip;
};
// The editing group of a clip, the clip included.
std::vector<Member> linkedClips(const State& state, Track track, const std::string& clip);

// Where the last clip ends. Empty time at the start counts.
double timelineEnd(const State& state);

struct TimeRange {
  double start = 0;
  double end = 0;
  double duration() const { return end - start; }
  bool operator==(const TimeRange&) const = default;
};
// What an export contains: empty time before the first and after the last clip
// is dropped, gaps between clips stay.
TimeRange exportRange(const State& state);

// The tracks that can be heard, or all of them when none can.
std::vector<const AudioTrack*> audibleTracks(const State& state);
// Where any of those has a clip, merged.
std::vector<TimeRange> audibleRanges(const State& state);
// Parts of the export without video. They come out black.
std::vector<TimeRange> videoGaps(const State& state);

// --- editing -----------------------------------------------------------------

enum class Edge { Start, End };

State splitClip(const State& state, Track track, double time);
// Cuts every track at `time` and keeps the selection on its track.
State splitAllTracks(const State& state, double time);
// Cuts the group under `time`, or only the selected clip.
State splitLinkedClips(const State& state, double time, bool selectedOnly = false);
State splitLinkedClips(const State& state, double time, bool selectedOnly, const std::optional<Selection>& selection);

// Leaves the clip's time empty.
State deleteClip(const State& state, Track track, const std::string& clip);

// Moves one edge to `time`. It stops at the ends of the source, at the
// neighbours and at the shortest length. Trimming video crops its audio along
// unless `selectedOnly`; trimming audio never changes the video.
State trimClip(const State& state, Track track, const std::string& clip, Edge edge, double time,
               bool selectedOnly = false);
// The edge nearer to `time`; nothing when `time` is outside the clip.
State trimClipToPlayhead(const State& state, Track track, const std::string& clip, double time,
                         bool selectedOnly = false);

// Slides one clip in the free space between its neighbours.
State moveClip(const State& state, Track track, const std::string& clip, double timelineStart);
// Moves the whole group by one distance, so offsets inside it never change.
State moveLinkedClips(const State& state, Track track, const std::string& clip, double timelineStart,
                      bool selectedOnly = false);

// Gives every audio track its own copy of the video clips. The copies are
// called audioClipId(clip, track).
State separateAudio(const State& state);
std::string audioClipId(const std::string& videoClip, Track track);
// Audio follows the video again; separate audio edits are dropped.
State linkAudio(const State& state);

struct TrackChange {
  std::optional<bool> included, muted;
  std::optional<double> volume;
};
State updateAudioTrack(const State& state, Track track, const TrackChange& change);
State deleteAudioTrack(const State& state, Track track);

// --- snapping ----------------------------------------------------------------

// Every clip edge, 0, the playhead and the export start, without the edges that
// are being dragged.
std::vector<double> snapTargets(const State& state, Track track, const std::string& clip, double playhead,
                                bool group = false);

struct Snap {
  double offset = 0;            // add this to the dragged value
  std::optional<double> target; // the time it locked to
};
// Pulls the closest of `edges` onto the nearest target within `threshold`.
Snap snapOffset(const std::vector<double>& edges, const std::vector<double>& targets, double threshold);

// --- history -----------------------------------------------------------------

class History {
public:
  History() = default;
  explicit History(State state) : present_(std::move(state)) {}

  const State& present() const { return present_; }
  bool canUndo() const { return !past_.empty(); }
  bool canRedo() const { return !future_.empty(); }

  // False when nothing changed.
  bool commit(State next);
  // Replaces the newest step instead of adding one: a slider that is still
  // moving is one change, not a hundred.
  void amend(State next);
  bool undo();
  bool redo();
  // Selecting is not an edit.
  void select(std::optional<Selection> selection) { present_.selection = std::move(selection); }

private:
  State present_;
  std::vector<State> past_, future_; // newest last
};

// Which of the six --waveform-N colours a track has, 0 to 5. Follows the
// stream, so a track keeps its colour when others are deleted.
int colourSlot(const contract::AudioTrackInfo& track);

// --- leaving the editor ------------------------------------------------------

// What the player plays and the export writes.
media::TimelinePlan toPlan(const State& state);

// A saved edit. Reading checks it against the clip as it is now and gives
// nothing when it does not fit any more.
nlohmann::json toJson(const State& state);
std::optional<State> stateFromJson(const nlohmann::json& json, double duration,
                                   const std::vector<contract::AudioTrackInfo>& tracks);

// --- export size -------------------------------------------------------------

// Video bitrate left when `seconds` have to fit into `limitMb`.
double videoBudgetKbps(double limitMb, double seconds, bool hasAudio);
// Rough size in bytes, never more than the limit. Exports keep the quality of
// the source, so the part of the source they contain is the best guess.
double estimateExportBytes(const State& state, double sourceBytes, double limitMb);

} // namespace shard::ui::editor
