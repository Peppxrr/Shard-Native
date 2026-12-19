#include "editor/timeline_control.h"

#include "editor/timeline_scale.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace shard::ui::editor {

namespace {

// The lanes shrink and grow this much with the timeline before they scroll.
constexpr double kSmallestLanes = 0.7, kLargestLanes = 2;
constexpr double kWheelStep = 60; // pixels at scale 1
constexpr double kWheelZoom = 1.35;

bool near(double a, double b) { return std::abs(a - b) < 0.0005; }

// Audio clips take the name of their video clip plus a suffix when a drag
// separates them.
const Clip* findDragged(const std::vector<Clip>& clips, const std::string& id, Track track)
{
  const Clip* clip = findClip(clips, id);
  return clip || track == kVideo ? clip : findClip(clips, audioClipId(id, track));
}

} // namespace

TimelineMetrics::TimelineMetrics(double scale)
    : scale(scale), pad(std::round(8 * scale)), ruler(std::round(26 * scale)), video(std::round(66 * scale)),
      together(std::round(82 * scale)), audio(std::round(46 * scale)), inset(std::round(4 * scale)), bar(std::round(12 * scale)), thumb(28 * scale),
      edge(7 * scale), snap(8 * scale), dragStart(3 * scale)
{
}

// --- what is shown -------------------------------------------------------------

void TimelineControl::setState(const State& state)
{
  // Selecting a clip is part of pressing it and must not end the drag.
  if (drag_ && state.revision != state_.revision)
    drag_.reset();
  state_ = state;
  // Room after the last clip, so a clip can be pushed later. Taken from the
  // committed edit: the scale must not change during a drag.
  length_ = std::max(state.duration, timelineEnd(state)) + std::max(1.0, state.duration * 0.1);
  updateLanes();
}

void TimelineControl::setPlayhead(double time, bool follow)
{
  const double before = xOf(playhead_);
  playhead_ = time;
  if (!follow || active())
    return;
  // Only when it was visible: someone who scrolled away wants to stay there.
  const double right = width_ - metrics_.pad, after = xOf(time);
  if (before >= 0 && before <= width_ && (after > right || after < 0))
    scrollTo(time * pxPerSecond() - viewport() * 0.08, scrollY_);
}

void TimelineControl::setAudioCollapsed(bool collapsed)
{
  collapsed_ = collapsed;
  updateLanes();
}

void TimelineControl::resize(double width, double height, double scale)
{
  const double middle = width_ > 0 ? (scrollX_ + viewport() / 2) / pxPerSecond() : 0;
  width_ = width;
  height_ = height;
  metrics_ = TimelineMetrics(scale);
  updateLanes();
  if (zoom_ > 1)
    scrollTo(middle * pxPerSecond() - viewport() / 2, scrollY_);
}

double TimelineControl::lanesHeight() const { return std::max(0.0, height_ - metrics_.ruler - metrics_.bar); }

void TimelineControl::updateLanes()
{
  const bool together = collapsed_ && !state_.audio.empty();
  lanes_.assign(1, {kVideo, together});
  if (!together)
    for (const AudioTrack& track : state_.audio)
      lanes_.push_back({track.info.streamIndex});
  const double video = together ? metrics_.together : metrics_.video;
  naturalLanes_ = video + metrics_.audio * static_cast<double>(lanes_.size() - 1);
  const double factor = std::clamp(lanesHeight() / naturalLanes_, kSmallestLanes, kLargestLanes);
  double top = 0;
  for (Lane& lane : lanes_) {
    lane.top = top;
    lane.height = std::floor((&lane == &lanes_.front() ? video : metrics_.audio) * factor);
    top += lane.height;
  }
  scrollTo(scrollX_, scrollY_);
  ++version_;
}

std::vector<ClipBox> TimelineControl::boxes() const
{
  const State& state = this->state();
  std::set<std::pair<Track, std::string>> group;
  if (state.selection)
    for (const Member& member : linkedClips(state, state.selection->track, state.selection->clip))
      group.insert({member.track, member.clip.id});

  std::vector<ClipBox> boxes;
  for (size_t index = 0; index < lanes_.size(); ++index) {
    const Lane& lane = lanes_[index];
    std::vector<Clip> clips = trackClips(state, lane.track);
    const double top = metrics_.ruler + lane.top - scrollY_;
    for (Clip& clip : clips) {
      ClipBox box;
      box.left = xOf(clip.timelineStart);
      box.right = std::max(box.left + 2, xOf(clip.end()));
      if (box.right <= 0 || box.left >= width_)
        continue;
      box.lane = index;
      box.track = lane.track;
      box.top = top + metrics_.inset;
      box.bottom = top + lane.height - metrics_.inset;
      // Linked audio is the video clip drawn again; only the video clip itself
      // shows as selected.
      const Track owner = owningTrack(state, lane.track);
      box.selected = owner == lane.track && state.selection == Selection{owner, clip.id};
      box.grouped = !box.selected && group.contains({owner, clip.id});
      box.dragged = drag_ && drag_->draft && (drag_->clip == clip.id || audioClipId(drag_->clip, lane.track) == clip.id);
      box.clip = std::move(clip);
      boxes.push_back(std::move(box));
    }
  }
  return boxes;
}

Hit TimelineControl::hit(double x, double y) const
{
  Hit hit;
  if (x < 0 || y < 0 || x >= width_ || y >= height_)
    return hit;
  hit.time = timeAt(x);
  if (y < metrics_.ruler) {
    hit.area = Hit::Area::Ruler;
    return hit;
  }
  if (y >= height_ - metrics_.bar) {
    hit.area = thumbX() ? Hit::Area::ScrollBar : Hit::Area::Lane;
    return hit;
  }
  // On the thumb only, because clips go on behind this one.
  if (const auto thumb = thumbY();
      thumb && x >= width_ - metrics_.bar && y >= thumb->at && y < thumb->at + thumb->length) {
    hit.area = Hit::Area::ScrollBarY;
    return hit;
  }
  hit.area = Hit::Area::Lane;
  const ClipBox* edgeOf = nullptr;
  Hit::Area edge = Hit::Area::None;
  const std::vector<ClipBox> boxes = this->boxes();
  for (const ClipBox& box : boxes) {
    const Lane& lane = lanes_[box.lane];
    const double top = metrics_.ruler + lane.top - scrollY_;
    if (y < top || y >= top + lane.height)
      continue;
    // Inside a short clip the middle still has to be there to move it.
    const double inside = std::min(metrics_.edge, (box.right - box.left) / 4);
    const double outside = metrics_.edge / 2;
    if (x >= box.left && x < box.right) {
      hit.track = box.track;
      hit.clip = box.clip.id;
      hit.area = x < box.left + inside    ? Hit::Area::Start
                 : x >= box.right - inside ? Hit::Area::End
                                           : Hit::Area::Clip;
      return hit;
    }
    if (x < box.left && x >= box.left - outside) {
      edgeOf = &box;
      edge = Hit::Area::Start;
    } else if (x >= box.right && x < box.right + outside && !edgeOf) {
      edgeOf = &box;
      edge = Hit::Area::End;
    }
  }
  if (edgeOf) {
    hit.area = edge;
    hit.track = edgeOf->track;
    hit.clip = edgeOf->clip.id;
    return hit;
  }
  for (const Lane& lane : lanes_) {
    const double top = metrics_.ruler + lane.top - scrollY_;
    if (y >= top && y < top + lane.height)
      hit.track = lane.track;
  }
  return hit;
}

// --- time and zoom -------------------------------------------------------------

double TimelineControl::pxPerSecond() const { return pixelsPerSecond(length_, viewport(), zoom_); }

double TimelineControl::largestZoom() const { return maxZoom(length_, viewport()); }

double TimelineControl::timeAt(double x) const
{
  return std::min(length_, pixelToTime(x - metrics_.pad, pxPerSecond(), scrollX_));
}

double TimelineControl::largestScrollX() const { return std::max(0.0, length_ * pxPerSecond() - viewport()); }

double TimelineControl::largestScrollY() const
{
  return lanes_.empty() ? 0 : std::max(0.0, lanes_.back().top + lanes_.back().height - lanesHeight());
}

void TimelineControl::scrollTo(double x, double y)
{
  // Whole pixels keep the pictures sharp and the lines in place.
  const double nextX = std::round(std::clamp(x, 0.0, largestScrollX()));
  const double nextY = std::round(std::clamp(y, 0.0, largestScrollY()));
  if (nextX == scrollX_ && nextY == scrollY_)
    return;
  scrollX_ = nextX;
  scrollY_ = nextY;
  ++version_;
}

void TimelineControl::zoomTo(double zoom, std::optional<double> anchor)
{
  zoom = std::clamp(zoom, 1.0, largestZoom());
  if (zoom == zoom_)
    return;
  // Coordinates of the old scale mean nothing at the new one.
  cancel();
  double at = viewport() / 2;
  if (anchor)
    at = std::clamp(*anchor - metrics_.pad, 0.0, viewport());
  else if (const double x = xOf(playhead_) - metrics_.pad; x >= 0 && x <= viewport())
    at = x;
  const double before = pxPerSecond();
  zoom_ = zoom;
  const double x = zoomScroll(scrollX_, at, before, pxPerSecond(), viewport(), length_);
  ++version_;
  scrollTo(x, scrollY_);
}

void TimelineControl::wheel(double x, double y, const Pointer& at, bool ctrl)
{
  if (ctrl) {
    zoomTo(zoom_ * std::pow(kWheelZoom, -std::clamp(y, -4.0, 4.0)), at.x);
    return;
  }
  const double step = kWheelStep * metrics_.scale;
  // Up and down moves along the time when there is nothing above or below.
  if (at.shift || largestScrollY() == 0)
    scrollTo(scrollX_ + (x + y) * step, scrollY_);
  else
    scrollTo(scrollX_ + x * step, scrollY_ + y * step);
  if (active())
    move(scrub_ ? scrub_->last : drag_ ? drag_->last : at);
}

std::optional<TimelineControl::Thumb> TimelineControl::thumbX() const
{
  const double content = length_ * pxPerSecond();
  if (largestScrollX() < 1)
    return std::nullopt;
  Thumb thumb;
  thumb.length = std::min(viewport(), std::max(metrics_.thumb, viewport() * viewport() / content));
  thumb.at = metrics_.pad + (viewport() - thumb.length) * scrollX_ / largestScrollX();
  return thumb;
}

std::optional<TimelineControl::Thumb> TimelineControl::thumbY() const
{
  const double room = lanesHeight(), over = largestScrollY();
  if (over < 1 || room < 1)
    return std::nullopt;
  Thumb thumb;
  thumb.length = std::min(room, std::max(metrics_.thumb, room * room / (room + over)));
  thumb.at = metrics_.ruler + (room - thumb.length) * scrollY_ / over;
  return thumb;
}

// --- pointer ---------------------------------------------------------------------

void TimelineControl::press(const Pointer& at)
{
  cancel(); // the system may have swallowed a release
  const Hit hit = this->hit(at.x, at.y);
  switch (hit.area) {
  case Hit::Area::None:
    return;
  case Hit::Area::ScrollBar: {
    const Thumb bar = *thumbX();
    const bool onThumb = at.x >= bar.at && at.x < bar.at + bar.length;
    grab_ = Grab{false, onThumb ? at.x - bar.at : bar.length / 2};
    move(at);
    return;
  }
  case Hit::Area::ScrollBarY:
    grab_ = Grab{true, at.y - thumbY()->at};
    return;
  case Hit::Area::Ruler:
  case Hit::Area::Lane:
    scrub_ = Scrub{hit.time, at};
    ++version_;
    if (onScrub)
      onScrub(hit.time);
    return;
  case Hit::Area::Clip:
  case Hit::Area::Start:
  case Hit::Area::End:
    break;
  }
  if (onSelect)
    onSelect({owningTrack(state_, hit.track), hit.clip});
  const std::vector<Clip> clips = trackClips(state_, hit.track);
  const Clip* clip = findClip(clips, hit.clip);
  if (!clip)
    return;
  Drag drag;
  drag.area = hit.area;
  drag.track = hit.track;
  drag.clip = hit.clip;
  drag.origin = *clip;
  drag.pressX = at.x;
  drag.pressTime = hit.time;
  if (hit.area == Hit::Area::Start)
    drag.grab = hit.time - clip->timelineStart;
  else if (hit.area == Hit::Area::End)
    drag.grab = hit.time - clip->end();
  drag.last = at;
  drag_ = std::move(drag);
  ++version_;
}

void TimelineControl::move(const Pointer& at)
{
  if (grab_ && grab_->vertical) {
    if (const auto bar = thumbY(); bar && lanesHeight() > bar->length)
      scrollTo(scrollX_, (at.y - grab_->offset - metrics_.ruler) / (lanesHeight() - bar->length) * largestScrollY());
  } else if (grab_) {
    if (const auto bar = thumbX(); bar && viewport() > bar->length)
      scrollTo((at.x - grab_->offset - metrics_.pad) / (viewport() - bar->length) * largestScrollX(), scrollY_);
  } else if (scrub_) {
    scrub_->last = at;
    scrub_->time = timeAt(at.x);
    if (onScrub)
      onScrub(scrub_->time);
  } else if (drag_) {
    updateDrag(at);
  }
}

void TimelineControl::modifiers(bool alt, bool shift)
{
  if (!drag_ || (drag_->last.alt == alt && drag_->last.shift == shift))
    return;
  Pointer at = drag_->last;
  at.alt = alt;
  at.shift = shift;
  updateDrag(at);
}

void TimelineControl::updateDrag(const Pointer& at)
{
  Drag& drag = *drag_;
  drag.last = at;
  if (!drag.moved) {
    if (std::abs(at.x - drag.pressX) < metrics_.dragStart)
      return;
    drag.moved = true;
  }
  // Every step starts from the edit as it was when the button went down, so
  // changing a modifier halfway leaves nothing behind.
  const bool moves = drag.area == Hit::Area::Clip;
  const double time = timeAt(at.x);
  const double threshold = snapping_ && !at.alt && !at.shift ? metrics_.snap / pxPerSecond() : -1;
  const std::vector<double> targets = snapTargets(state_, drag.track, drag.clip, playhead_, moves && !at.alt);
  drag.guide.reset();
  State next;
  Snap snap;
  std::vector<double> landed;
  if (moves) {
    const double delta = time - drag.pressTime;
    std::vector<double> edges;
    if (at.alt)
      edges = {drag.origin.timelineStart + delta, drag.origin.end() + delta};
    else
      for (const Member& member : linkedClips(state_, drag.track, drag.clip))
        edges.insert(edges.end(), {member.clip.timelineStart + delta, member.clip.end() + delta});
    snap = snapOffset(edges, targets, threshold);
    const double start = std::max(
        0.0, std::min(length_ - drag.origin.length(), drag.origin.timelineStart + delta + snap.offset));
    next = moveLinkedClips(state_, drag.track, drag.clip, start, at.alt);
  } else {
    const Edge edge = drag.area == Hit::Area::Start ? Edge::Start : Edge::End;
    const double wanted = time - drag.grab;
    snap = snapOffset({wanted}, targets, threshold);
    next = trimClip(state_, drag.track, drag.clip, edge, wanted + snap.offset, at.alt);
  }

  const std::vector<Clip> clips = trackClips(next, drag.track);
  const Clip* placed = findDragged(clips, drag.clip, drag.track);
  if (placed && moves && !at.alt) {
    for (const Member& member : linkedClips(next, drag.track, placed->id))
      landed.insert(landed.end(), {member.clip.timelineStart, member.clip.end()});
  } else if (placed) {
    if (drag.area != Hit::Area::End)
      landed.push_back(placed->timelineStart);
    if (drag.area != Hit::Area::Start)
      landed.push_back(placed->end());
  }
  if (snap.target && std::any_of(landed.begin(), landed.end(), [&](double value) { return near(value, *snap.target); }))
    drag.guide = snap.target;
  // Audio that came loose is what the user holds, not the video clip above it.
  if (placed && next.audioLinked != state_.audioLinked)
    next.selection = Selection{drag.track, placed->id};
  drag.draft = std::move(next);
  ++version_;
}

void TimelineControl::release(const Pointer& at)
{
  if (scrub_) {
    move(at);
    endScrub();
    return;
  }
  grab_.reset();
  if (!drag_)
    return;
  updateDrag(at);
  const Drag drag = std::move(*drag_);
  drag_.reset();
  ++version_;
  if (!drag.moved) {
    if (drag.area == Hit::Area::Clip && onScrubEnd)
      onScrubEnd(drag.pressTime);
  } else if (drag.draft->revision != state_.revision && onCommit) {
    onCommit(*drag.draft);
  }
}

void TimelineControl::cancel()
{
  grab_.reset();
  if (drag_) {
    drag_.reset();
    ++version_;
  }
  endScrub();
}

void TimelineControl::endScrub()
{
  if (!scrub_)
    return;
  const double time = scrub_->time;
  scrub_.reset();
  ++version_;
  if (onScrubEnd)
    onScrubEnd(time);
}

bool TimelineControl::tick(double seconds)
{
  if (!scrub_ && !(drag_ && drag_->moved))
    return false;
  const Pointer at = scrub_ ? scrub_->last : drag_->last;
  const double over = at.x < metrics_.pad ? at.x - metrics_.pad : std::max(0.0, at.x - (width_ - metrics_.pad));
  if (over == 0)
    return false;
  const double before = scrollX_;
  // Faster further out, at most one and a half widths a second.
  const double speed = std::clamp(over * 12, -viewport() * 1.5, viewport() * 1.5);
  const double step = speed * std::min(seconds, 0.1);
  scrollTo(scrollX_ + (step < 0 ? std::min(step, -1.0) : std::max(step, 1.0)), scrollY_);
  if (scrollX_ == before)
    return false;
  move(at);
  return true;
}

} // namespace shard::ui::editor
