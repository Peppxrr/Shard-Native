#include "editor/model.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace shard::ui::editor {

namespace {

constexpr double kEpsilon = 0.000001;
constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr size_t kHistoryLimit = 100;

// Unlike std::clamp this is defined for low > high, where `high` wins. Clips
// without room between their neighbours produce exactly that.
double clamp(double value, double low, double high) { return std::min(high, std::max(low, value)); }

bool isEmpty(const ClipRange& clip) { return clip.length() <= kEpsilon; }

const std::string& trimGroupOf(const Clip& clip) { return clip.trimGroup.empty() ? clip.group : clip.trimGroup; }

// Includes audio that a video trim crops away completely: extending the video
// has to bring it back.
const std::vector<Clip>& storedClips(const State& state, Track track)
{
  static const std::vector<Clip> kNone;
  if (owningTrack(state, track) == kVideo)
    return state.video;
  const AudioTrack* audio = findAudio(state, track);
  return audio ? audio->clips : kNone;
}

State withClips(const State& state, Track track, std::vector<Clip> clips)
{
  std::stable_sort(clips.begin(), clips.end(),
                   [](const Clip& a, const Clip& b) { return a.timelineStart < b.timelineStart; });
  State next = state;
  ++next.revision;
  const Track owner = owningTrack(state, track);
  if (owner == kVideo) {
    next.video = std::move(clips);
    return next;
  }
  for (AudioTrack& audio : next.audio) {
    if (audio.info.streamIndex == owner) {
      audio.clips = std::move(clips);
      break;
    }
  }
  return next;
}

std::vector<Clip> replaced(std::vector<Clip> clips, const Clip& clip)
{
  for (Clip& candidate : clips)
    if (candidate.id == clip.id)
      candidate = clip;
  return clips;
}

// Free timeline space around a clip on its own track.
struct Bounds {
  double min = 0;
  double max = kInfinity;
};
Bounds boundsOf(const std::vector<Clip>& clips, const Clip& clip, const std::set<std::string>& ignored = {})
{
  Bounds bounds;
  for (const Clip& other : clips) {
    if (other.id == clip.id || isEmpty(other) || ignored.contains(other.id))
      continue;
    if (other.timelineStart < clip.timelineStart)
      bounds.min = std::max(bounds.min, other.end());
    else
      bounds.max = std::min(bounds.max, other.timelineStart);
  }
  return bounds;
}

using Pieces = std::optional<std::pair<Clip, Clip>>;

Pieces splitPieces(const Clip& clip, double time, int revision)
{
  if (time - clip.timelineStart < kMinClipSeconds || clip.end() - time < kMinClipSeconds)
    return std::nullopt;
  const double sourceSplit = clip.sourceStart + (time - clip.timelineStart);
  Clip left = clip, right = clip;
  left.id = left.group = clip.id + "-L" + std::to_string(revision);
  left.sourceEnd = sourceSplit;
  right.id = right.group = clip.id + "-R" + std::to_string(revision);
  right.timelineStart = time;
  right.sourceStart = sourceSplit;
  if (clip.audioTrim) {
    const ClipRange& base = clip.audioTrim->base;
    const double baseSplit = base.sourceStart + time - base.timelineStart;
    left.audioTrim->base.sourceEnd = baseSplit;
    left.audioTrim->end = time;
    right.audioTrim->base.timelineStart = time;
    right.audioTrim->base.sourceStart = baseSplit;
    right.audioTrim->start = time;
  }
  return std::pair{std::move(left), std::move(right)};
}

// The audio's own range, cropped by the video trims and the free space.
Clip applyAudioTrim(Clip clip, Bounds bounds = {})
{
  if (!clip.audioTrim)
    return clip;
  const ClipRange& base = clip.audioTrim->base;
  const double start = std::min(
      base.end(), std::max({base.timelineStart, clip.audioTrim->start.value_or(-kInfinity), bounds.min}));
  const double end =
      std::max(start, std::min({base.end(), clip.audioTrim->end.value_or(kInfinity), bounds.max}));
  clip.timelineStart = start;
  clip.sourceStart = base.sourceStart + start - base.timelineStart;
  clip.sourceEnd = base.sourceStart + (end - start < kMinClipSeconds ? start : end) - base.timelineStart;
  return clip;
}

Clip shifted(Clip clip, double delta)
{
  clip.timelineStart += delta;
  if (clip.audioTrim) {
    clip.audioTrim->base.timelineStart += delta;
    if (clip.audioTrim->start)
      *clip.audioTrim->start += delta;
    if (clip.audioTrim->end)
      *clip.audioTrim->end += delta;
  }
  return clip;
}

std::set<Track> tracksOf(const std::vector<Member>& members)
{
  std::set<Track> tracks;
  for (const Member& member : members)
    tracks.insert(member.track);
  return tracks;
}

std::set<std::string> clipsOf(const std::vector<Member>& members, Track track)
{
  std::set<std::string> ids;
  for (const Member& member : members)
    if (member.track == track)
      ids.insert(member.clip.id);
  return ids;
}

} // namespace

bool AudioTrack::operator==(const AudioTrack& other) const
{
  return info.streamIndex == other.info.streamIndex && included == other.included && muted == other.muted &&
         volume == other.volume && clips == other.clips;
}

State createState(double duration, const std::vector<contract::AudioTrackInfo>& tracks)
{
  State state;
  state.duration = std::isfinite(duration) ? std::max(0.0, duration) : 0;
  for (const contract::AudioTrackInfo& info : tracks) {
    AudioTrack track;
    track.info = info;
    state.audio.push_back(std::move(track));
  }
  if (state.duration > 0) {
    Clip clip;
    clip.id = "clip-0";
    clip.group = clip.trimGroup = "group-0";
    clip.sourceEnd = state.duration;
    state.selection = Selection{kVideo, clip.id};
    state.video.push_back(std::move(clip));
  }
  return state;
}

State resetState(const State& state, const std::vector<contract::AudioTrackInfo>& tracks)
{
  State next = createState(state.duration, tracks);
  next.revision = state.revision + 1;
  return next;
}

// --- reading -----------------------------------------------------------------

const AudioTrack* findAudio(const State& state, Track track)
{
  for (const AudioTrack& audio : state.audio)
    if (audio.info.streamIndex == track)
      return &audio;
  return nullptr;
}

Track owningTrack(const State& state, Track track) { return state.audioLinked ? kVideo : track; }

std::vector<Clip> trackClips(const State& state, Track track)
{
  std::vector<Clip> clips = storedClips(state, track);
  std::erase_if(clips, [](const Clip& clip) { return isEmpty(clip); });
  return clips;
}

const Clip* findClip(const std::vector<Clip>& clips, const std::string& id)
{
  const auto it = std::find_if(clips.begin(), clips.end(), [&](const Clip& clip) { return clip.id == id; });
  return it == clips.end() ? nullptr : &*it;
}

const Clip* clipAt(const std::vector<Clip>& clips, double time)
{
  const auto it = std::find_if(clips.begin(), clips.end(), [&](const Clip& clip) {
    return time >= clip.timelineStart - kEpsilon && time < clip.end() - kEpsilon;
  });
  return it == clips.end() ? nullptr : &*it;
}

std::vector<Member> linkedClips(const State& state, Track track, const std::string& id)
{
  const Track owner = owningTrack(state, track);
  const std::vector<Clip> own = trackClips(state, owner);
  const Clip* selected = findClip(own, id);
  if (!selected)
    return {};
  std::vector<Member> members;
  const auto add = [&](Track from) {
    for (const Clip& clip : storedClips(state, from))
      if ((from == owner && clip.id == id) || (!selected->group.empty() && clip.group == selected->group))
        members.push_back({from, clip});
  };
  add(kVideo);
  if (!state.audioLinked)
    for (const AudioTrack& audio : state.audio)
      add(audio.info.streamIndex);
  return members;
}

double timelineEnd(const State& state)
{
  double end = 0;
  for (const Clip& clip : state.video)
    end = std::max(end, clip.end());
  if (!state.audioLinked)
    for (const AudioTrack& audio : state.audio)
      for (const Clip& clip : audio.clips)
        if (audio.included && !isEmpty(clip))
          end = std::max(end, clip.end());
  return end;
}

TimeRange exportRange(const State& state)
{
  double start = kInfinity, end = 0;
  const auto include = [&](const std::vector<Clip>& clips) {
    for (const Clip& clip : clips) {
      if (isEmpty(clip))
        continue;
      start = std::min(start, clip.timelineStart);
      end = std::max(end, clip.end());
    }
  };
  include(state.video);
  for (const AudioTrack& audio : state.audio)
    if (audio.included)
      include(storedClips(state, audio.info.streamIndex));
  return std::isfinite(start) ? TimeRange{start, end} : TimeRange{};
}

std::vector<const AudioTrack*> audibleTracks(const State& state)
{
  std::vector<const AudioTrack*> audible, all;
  for (const AudioTrack& track : state.audio) {
    all.push_back(&track);
    if (track.included && !track.muted && track.volume > 0)
      audible.push_back(&track);
  }
  return audible.empty() ? all : audible;
}

std::vector<TimeRange> audibleRanges(const State& state)
{
  std::vector<TimeRange> spans, merged;
  for (const AudioTrack* track : audibleTracks(state))
    for (const Clip& clip : trackClips(state, track->info.streamIndex))
      spans.push_back({clip.timelineStart, clip.end()});
  std::sort(spans.begin(), spans.end(), [](const TimeRange& a, const TimeRange& b) { return a.start < b.start; });
  for (const TimeRange& span : spans) {
    if (!merged.empty() && span.start <= merged.back().end + 0.0005)
      merged.back().end = std::max(merged.back().end, span.end);
    else
      merged.push_back(span);
  }
  return merged;
}

std::vector<TimeRange> videoGaps(const State& state)
{
  const TimeRange range = exportRange(state);
  std::vector<TimeRange> gaps;
  double covered = range.start;
  const auto gapUntil = [&](double end) {
    if (end - covered > 0.01)
      gaps.push_back({covered, end});
  };
  for (const Clip& clip : state.video) {
    gapUntil(clip.timelineStart);
    covered = std::max(covered, clip.end());
  }
  gapUntil(range.end);
  return gaps;
}

// --- editing -----------------------------------------------------------------

State splitClip(const State& state, Track track, double time)
{
  if (!std::isfinite(time))
    return state;
  const std::vector<Clip>& clips = storedClips(state, track);
  const Clip* clip = clipAt(clips, time);
  if (!clip)
    return state;
  Pieces pieces = splitPieces(*clip, time, state.revision + 1);
  if (!pieces)
    return state;
  const Track owner = owningTrack(state, track);
  if (owner == kVideo) {
    pieces->first.trimGroup = pieces->first.group;
    pieces->second.trimGroup = pieces->second.group;
  }
  std::vector<Clip> next;
  for (const Clip& value : clips) {
    if (value.id == clip->id) {
      next.push_back(pieces->first);
      next.push_back(pieces->second);
    } else {
      next.push_back(value);
    }
  }
  State result = withClips(state, owner, std::move(next));
  result.selection = Selection{owner, pieces->second.id};
  return result;
}

State splitAllTracks(const State& state, double time)
{
  State next = splitClip(state, kVideo, time);
  if (!state.audioLinked)
    for (const AudioTrack& audio : state.audio)
      next = splitClip(next, audio.info.streamIndex, time);
  if (next.revision == state.revision)
    return state;
  const Track focus = owningTrack(next, state.selection ? state.selection->track : kVideo);
  const std::vector<Clip> clips = trackClips(next, focus);
  const Clip* clip = clipAt(clips, time);
  next.selection = clip ? std::optional(Selection{focus, clip->id}) : state.selection;
  return next;
}

State splitLinkedClips(const State& state, double time, bool selectedOnly)
{
  return splitLinkedClips(state, time, selectedOnly, state.selection);
}

State splitLinkedClips(const State& state, double time, bool selectedOnly, const std::optional<Selection>& selection)
{
  if (!std::isfinite(time))
    return state;
  const Track focus = selection ? selection->track : kVideo;
  const std::vector<Clip> own = trackClips(state, focus);
  const Clip* anchor = clipAt(own, time);
  if (!anchor)
    return state;
  if (selectedOnly) {
    if (!selection || anchor->id != selection->clip)
      return state;
    const State base = separateAudio(state);
    State next = splitClip(base, focus, time);
    return next.revision == base.revision ? state : next;
  }

  const std::vector<Member> members = linkedClips(state, focus, anchor->id);
  std::map<std::string, Pieces> cuts;
  bool any = false;
  for (const Member& member : members) {
    Pieces& pieces = cuts[member.clip.id] = splitPieces(member.clip, time, state.revision + 1);
    any = any || pieces;
  }
  if (!any)
    return state;

  // Everything left of the cut becomes one group, everything right of it another.
  const std::string group =
      (anchor->group.empty() ? anchor->id : anchor->group) + "-cut" + std::to_string(state.revision + 1);
  const auto regrouped = [&](Clip piece) {
    piece.group = piece.trimGroup = group + (piece.timelineStart >= time - kEpsilon ? "-right" : "-left");
    return piece;
  };
  State next = state;
  for (const Track track : tracksOf(members)) {
    const std::set<std::string> ids = clipsOf(members, track);
    std::vector<Clip> clips;
    for (const Clip& clip : storedClips(state, track)) {
      if (!ids.contains(clip.id)) {
        clips.push_back(clip);
      } else if (const Pieces& pieces = cuts[clip.id]) {
        clips.push_back(regrouped(pieces->first));
        clips.push_back(regrouped(pieces->second));
      } else {
        clips.push_back(regrouped(clip));
      }
    }
    next = withClips(next, track, std::move(clips));
  }
  const std::vector<Clip> after = trackClips(next, focus);
  const Clip* right = clipAt(after, time);
  next.selection = right ? std::optional(Selection{owningTrack(next, focus), right->id}) : selection;
  return next;
}

State deleteClip(const State& state, Track track, const std::string& id)
{
  std::vector<Clip> clips = storedClips(state, track);
  const auto it = std::find_if(clips.begin(), clips.end(), [&](const Clip& clip) { return clip.id == id; });
  if (it == clips.end())
    return state;
  const size_t index = static_cast<size_t>(clips.erase(it) - clips.begin());
  const Track owner = owningTrack(state, track);
  std::optional<Selection> selection;
  if (!clips.empty())
    selection = Selection{owner, clips[std::min(index, clips.size() - 1)].id};
  State next = withClips(state, owner, std::move(clips));
  next.selection = std::move(selection);
  return next;
}

State trimClip(const State& state, Track track, const std::string& id, Edge edge, double time, bool selectedOnly)
{
  if (!std::isfinite(time))
    return state;
  if (state.audioLinked && (track != kVideo || selectedOnly)) {
    // Editing audio always edits audio, even before its rows were separated,
    // and "only this clip" needs audio that does not follow.
    const State base = separateAudio(state);
    State next = trimClip(base, track, track == kVideo ? id : audioClipId(id, track), edge, time, true);
    return next.revision == base.revision ? state : next;
  }
  const std::vector<Clip>& clips = storedClips(state, track);
  const Clip* clip = findClip(clips, id);
  if (!clip)
    return state;
  const Bounds bounds = boundsOf(clips, *clip);
  // Trimming audio starts from the range the user gave it, not from what the
  // video leaves of it.
  const bool ownRange = track != kVideo && clip->audioTrim.has_value();
  Clip next = *clip;
  if (ownRange)
    static_cast<ClipRange&>(next) = clip->audioTrim->base;
  if (edge == Edge::Start) {
    const double start = clamp(time, std::max(bounds.min, next.timelineStart - next.sourceStart),
                               clip->end() - kMinClipSeconds);
    next.sourceStart = std::max(0.0, next.sourceStart + start - next.timelineStart);
    next.timelineStart = start;
  } else {
    const double end = clamp(time, clip->timelineStart + kMinClipSeconds,
                             std::min(bounds.max, next.timelineStart + state.duration - next.sourceStart));
    next.sourceEnd = std::min(state.duration, next.sourceStart + end - next.timelineStart);
  }
  const double boundary = edge == Edge::Start ? next.timelineStart : next.end();
  const double before = edge == Edge::Start ? clip->timelineStart : clip->end();
  if (std::abs(boundary - before) < kEpsilon)
    return state;
  if (ownRange) {
    next.audioTrim->base = next.range();
    (edge == Edge::Start ? next.audioTrim->start : next.audioTrim->end).reset();
    next = applyAudioTrim(std::move(next), bounds);
  }
  if (next == *clip)
    return state;

  const auto crop = [&](Clip& audio, const ClipRange& range) {
    if (!audio.audioTrim)
      audio.audioTrim = AudioTrim{range, {}, {}};
    (edge == Edge::Start ? audio.audioTrim->start : audio.audioTrim->end) = boundary;
  };
  if (state.audioLinked && !state.audio.empty())
    crop(next, clip->range()); // remembered for the moment audio is separated
  State result = withClips(state, track, replaced(clips, next));
  if (track != kVideo || selectedOnly || state.audioLinked)
    return result;

  // Separated rows still follow video trims. The limits the user set on the
  // audio itself are never overwritten.
  const std::string& trimGroup = trimGroupOf(*clip);
  for (const AudioTrack& audio : state.audio) {
    std::vector<Clip> cropped;
    for (Clip value : audio.clips) {
      if (!trimGroup.empty() && trimGroupOf(value) == trimGroup) {
        crop(value, ClipRange(value));
        value = applyAudioTrim(value, boundsOf(audio.clips, value));
      }
      cropped.push_back(std::move(value));
    }
    result = withClips(result, audio.info.streamIndex, std::move(cropped));
  }
  return result;
}

State trimClipToPlayhead(const State& state, Track track, const std::string& id, double time, bool selectedOnly)
{
  const std::vector<Clip> clips = trackClips(state, track);
  const Clip* clip = findClip(clips, id);
  if (!clip || time <= clip->timelineStart || time >= clip->end())
    return state;
  const Edge nearest = time - clip->timelineStart <= clip->end() - time ? Edge::Start : Edge::End;
  return trimClip(state, track, id, nearest, time, selectedOnly);
}

State moveClip(const State& state, Track track, const std::string& id, double timelineStart)
{
  if (!std::isfinite(timelineStart))
    return state;
  const std::vector<Clip>& clips = storedClips(state, track);
  const Clip* clip = findClip(clips, id);
  if (!clip)
    return state;
  const Bounds bounds = boundsOf(clips, *clip);
  const double start = clamp(timelineStart, bounds.min, bounds.max - clip->length());
  if (std::abs(start - clip->timelineStart) < kEpsilon)
    return state;
  return withClips(state, track, replaced(clips, shifted(*clip, start - clip->timelineStart)));
}

State moveLinkedClips(const State& state, Track track, const std::string& id, double timelineStart, bool selectedOnly)
{
  if (!std::isfinite(timelineStart))
    return state;
  if (selectedOnly) {
    const State base = separateAudio(state);
    const bool copied = state.audioLinked && track != kVideo;
    State next = moveClip(base, track, copied ? audioClipId(id, track) : id, timelineStart);
    return next.revision == base.revision ? state : next;
  }
  const std::vector<Member> members = linkedClips(state, track, id);
  const Track owner = owningTrack(state, track);
  const auto selected = std::find_if(members.begin(), members.end(), [&](const Member& member) {
    return member.track == owner && member.clip.id == id;
  });
  if (selected == members.end())
    return state;
  // One distance for the whole group, limited by whichever member runs into
  // something first.
  double least = -kInfinity, most = kInfinity;
  for (const Member& member : members) {
    const Bounds bounds = boundsOf(storedClips(state, member.track), member.clip, clipsOf(members, member.track));
    least = std::max(least, bounds.min - member.clip.timelineStart);
    most = std::min(most, bounds.max - member.clip.end());
  }
  const double delta = clamp(timelineStart - selected->clip.timelineStart, least, most);
  if (std::abs(delta) < kEpsilon)
    return state;
  State next = state;
  for (const Track from : tracksOf(members)) {
    const std::set<std::string> ids = clipsOf(members, from);
    std::vector<Clip> clips = storedClips(state, from);
    for (Clip& clip : clips)
      if (ids.contains(clip.id))
        clip = shifted(std::move(clip), delta);
    next = withClips(next, from, std::move(clips));
  }
  return next;
}

std::string audioClipId(const std::string& videoClip, Track track)
{
  return videoClip + "-a" + std::to_string(track);
}

State separateAudio(const State& state)
{
  if (!state.audioLinked)
    return state;
  State next = state;
  next.audioLinked = false;
  ++next.revision;
  for (AudioTrack& audio : next.audio) {
    audio.clips.clear();
    for (Clip clip : state.video) {
      clip.id = audioClipId(clip.id, audio.info.streamIndex);
      audio.clips.push_back(applyAudioTrim(std::move(clip)));
    }
  }
  for (Clip& clip : next.video)
    clip.audioTrim.reset();
  return next;
}

State linkAudio(const State& state)
{
  if (state.audioLinked)
    return state;
  State next = state;
  next.audioLinked = true;
  ++next.revision;
  for (AudioTrack& audio : next.audio)
    audio.clips.clear();
  if (next.selection && next.selection->track != kVideo)
    next.selection.reset();
  return next;
}

State updateAudioTrack(const State& state, Track track, const TrackChange& change)
{
  State next = state;
  for (AudioTrack& audio : next.audio) {
    if (audio.info.streamIndex != track)
      continue;
    audio.included = change.included.value_or(audio.included);
    audio.muted = change.muted.value_or(audio.muted);
    if (change.volume && std::isfinite(*change.volume))
      audio.volume = clamp(*change.volume, 0, 2);
  }
  if (next == state)
    return state;
  ++next.revision;
  return next;
}

State deleteAudioTrack(const State& state, Track track)
{
  if (!findAudio(state, track))
    return state;
  State next = state;
  ++next.revision;
  std::erase_if(next.audio, [&](const AudioTrack& audio) { return audio.info.streamIndex == track; });
  if (next.selection && next.selection->track == track)
    next.selection.reset();
  return next;
}

// --- snapping ----------------------------------------------------------------

std::vector<double> snapTargets(const State& state, Track track, const std::string& id, double playhead, bool group)
{
  std::set<std::pair<Track, std::string>> moving{{owningTrack(state, track), id}};
  if (group)
    for (const Member& member : linkedClips(state, track, id))
      moving.insert({member.track, member.clip.id});
  std::vector<double> targets{0, playhead, exportRange(state).start};
  const auto add = [&](Track from) {
    for (const Clip& clip : trackClips(state, from)) {
      if (moving.contains({from, clip.id}))
        continue;
      targets.push_back(clip.timelineStart);
      targets.push_back(clip.end());
    }
  };
  add(kVideo);
  if (!state.audioLinked)
    for (const AudioTrack& audio : state.audio)
      add(audio.info.streamIndex);
  return targets;
}

Snap snapOffset(const std::vector<double>& edges, const std::vector<double>& targets, double threshold)
{
  Snap best;
  double bestDistance = threshold;
  for (const double edge : edges) {
    for (const double target : targets) {
      const double distance = std::abs(target - edge);
      if (distance <= bestDistance) {
        bestDistance = distance;
        best = {target - edge, target};
      }
    }
  }
  return best;
}

// --- history -----------------------------------------------------------------

bool History::commit(State next)
{
  if (next == present_)
    return false;
  past_.push_back(std::move(present_));
  if (past_.size() > kHistoryLimit)
    past_.erase(past_.begin());
  present_ = std::move(next);
  future_.clear();
  return true;
}

void History::amend(State next)
{
  present_ = std::move(next);
  future_.clear();
}

bool History::undo()
{
  if (past_.empty())
    return false;
  future_.push_back(std::move(present_));
  present_ = std::move(past_.back());
  past_.pop_back();
  return true;
}

bool History::redo()
{
  if (future_.empty())
    return false;
  past_.push_back(std::move(present_));
  present_ = std::move(future_.back());
  future_.pop_back();
  return true;
}

// --- leaving the editor ------------------------------------------------------

media::TimelinePlan toPlan(const State& state)
{
  const auto segments = [&](Track track) {
    std::vector<media::Segment> list;
    for (const Clip& clip : trackClips(state, track))
      list.push_back({clip.timelineStart, clip.sourceStart, clip.sourceEnd});
    return list;
  };
  media::TimelinePlan plan;
  plan.video = segments(kVideo);
  for (const AudioTrack& audio : state.audio)
    plan.audio.push_back({audio.info.streamIndex, audio.info.name, audio.included, audio.muted, audio.volume,
                          segments(audio.info.streamIndex)});
  return plan;
}

namespace {

// Field names as in the old app's EditorState.
nlohmann::json rangeToJson(const ClipRange& range)
{
  return {{"timelineStart", range.timelineStart}, {"sourceStart", range.sourceStart}, {"sourceEnd", range.sourceEnd}};
}

nlohmann::json clipsToJson(const std::vector<Clip>& clips)
{
  nlohmann::json list = nlohmann::json::array();
  for (const Clip& clip : clips) {
    nlohmann::json json = rangeToJson(clip);
    json["id"] = clip.id;
    if (!clip.group.empty())
      json["groupId"] = clip.group;
    if (!clip.trimGroup.empty())
      json["trimGroupId"] = clip.trimGroup;
    if (clip.audioTrim) {
      json["audioTrim"]["base"] = rangeToJson(clip.audioTrim->base);
      if (clip.audioTrim->start)
        json["audioTrim"]["start"] = *clip.audioTrim->start;
      if (clip.audioTrim->end)
        json["audioTrim"]["end"] = *clip.audioTrim->end;
    }
    list.push_back(std::move(json));
  }
  return list;
}

// Two ways of measuring one file may differ by a frame or two.
constexpr double kSameLength = 0.05;

ClipRange rangeFromJson(const nlohmann::json& json, double duration)
{
  ClipRange range{json.at("timelineStart").get<double>(), json.at("sourceStart").get<double>(),
                  json.at("sourceEnd").get<double>()};
  if (range.sourceEnd > duration && range.sourceEnd <= duration + kSameLength)
    range.sourceEnd = duration;
  return range;
}

std::vector<Clip> clipsFromJson(const nlohmann::json& json, double duration)
{
  std::vector<Clip> clips;
  for (const nlohmann::json& item : json) {
    Clip clip;
    static_cast<ClipRange&>(clip) = rangeFromJson(item, duration);
    clip.id = item.at("id").get<std::string>();
    clip.group = item.value("groupId", "");
    clip.trimGroup = item.value("trimGroupId", "");
    if (const auto trim = item.find("audioTrim"); trim != item.end()) {
      clip.audioTrim = AudioTrim{rangeFromJson(trim->at("base"), duration), {}, {}};
      if (trim->contains("start"))
        clip.audioTrim->start = trim->at("start").get<double>();
      if (trim->contains("end"))
        clip.audioTrim->end = trim->at("end").get<double>();
    }
    clips.push_back(std::move(clip));
  }
  return clips;
}

// In order, inside the source, without overlap and with names of their own.
bool isSound(const std::vector<Clip>& clips, double duration, std::set<std::string>& ids)
{
  constexpr double kTolerance = 0.0005;
  const auto inSource = [&](const ClipRange& range) {
    return std::isfinite(range.timelineStart) && range.timelineStart >= 0 && range.sourceStart >= 0 &&
           range.sourceEnd >= range.sourceStart && range.sourceEnd <= duration;
  };
  double end = 0;
  for (const Clip& clip : clips) {
    if (clip.id.empty() || !ids.insert(clip.id).second || !inSource(clip))
      return false;
    if (clip.audioTrim && !inSource(clip.audioTrim->base))
      return false;
    if (isEmpty(clip))
      continue;
    if (clip.timelineStart < end - kTolerance)
      return false;
    end = clip.end();
  }
  return true;
}

} // namespace

nlohmann::json toJson(const State& state)
{
  nlohmann::json json{{"duration", state.duration},
                      {"videoClips", clipsToJson(state.video)},
                      {"audioLinked", state.audioLinked},
                      {"audioTracks", nlohmann::json::array()},
                      {"revision", state.revision}};
  for (const AudioTrack& track : state.audio)
    json["audioTracks"].push_back({{"streamIndex", track.info.streamIndex},
                                   {"included", track.included},
                                   {"muted", track.muted},
                                   {"volume", track.volume},
                                   {"clips", clipsToJson(track.clips)}});
  if (state.selection) {
    json["selection"]["clipId"] = state.selection->clip;
    json["selection"]["track"] = "video";
    if (state.selection->track != kVideo)
      json["selection"]["track"] = state.selection->track;
  }
  return json;
}

std::optional<State> stateFromJson(const nlohmann::json& json, double duration,
                                   const std::vector<contract::AudioTrackInfo>& tracks)
{
  try {
    State state;
    state.duration = duration;
    if (!(std::abs(json.at("duration").get<double>() - duration) <= kSameLength))
      return std::nullopt;
    state.audioLinked = json.at("audioLinked").get<bool>();
    state.revision = json.at("revision").get<int>();
    std::set<std::string> ids;
    state.video = clipsFromJson(json.at("videoClips"), duration);
    if (!isSound(state.video, duration, ids))
      return std::nullopt;
    for (const nlohmann::json& item : json.at("audioTracks")) {
      const int stream = item.at("streamIndex").get<int>();
      const auto info = std::find_if(tracks.begin(), tracks.end(), [&](const contract::AudioTrackInfo& candidate) {
        return candidate.streamIndex == stream;
      });
      if (info == tracks.end() || findAudio(state, stream))
        return std::nullopt;
      AudioTrack track;
      track.info = *info;
      track.included = item.at("included").get<bool>();
      track.muted = item.at("muted").get<bool>();
      track.volume = clamp(item.at("volume").get<double>(), 0, 2);
      track.clips = clipsFromJson(item.at("clips"), duration);
      if (!isSound(track.clips, duration, ids))
        return std::nullopt;
      state.audio.push_back(std::move(track));
    }
    if (const auto selected = json.find("selection"); selected != json.end() && selected->is_object()) {
      const nlohmann::json& track = selected->at("track");
      Selection selection{track.is_number_integer() ? track.get<int>() : kVideo,
                          selected->at("clipId").get<std::string>()};
      if (findClip(storedClips(state, selection.track), selection.clip))
        state.selection = std::move(selection);
    }
    return state;
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
}

// --- export size -------------------------------------------------------------

double videoBudgetKbps(double limitMb, double seconds, bool hasAudio)
{
  // As in the export worker: a tenth is left for the container and for encoders
  // that overshoot, and all audio becomes one 192 kbps track.
  if (!(seconds > 0) || !(limitMb > 0))
    return 0;
  const double total = std::floor(limitMb * 1024 * 1024) * 8 * 0.90 / seconds / 1000;
  return std::max(100.0, std::round(total - (hasAudio ? 192 : 0)));
}

double estimateExportBytes(const State& state, double sourceBytes, double limitMb)
{
  double seconds = 0;
  for (const Clip& clip : state.video)
    seconds += clip.length();
  const double content = state.duration > 0 ? sourceBytes * seconds / state.duration : 0;
  return limitMb > 0 ? std::min(content, limitMb * 1024 * 1024) : content;
}

int colourSlot(const contract::AudioTrackInfo& track) { return ((track.audioIndex % 6) + 6) % 6; }

} // namespace shard::ui::editor
