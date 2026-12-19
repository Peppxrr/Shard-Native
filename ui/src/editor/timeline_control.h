// The timeline without its pixels: where everything is, what lies under the
// pointer and what a drag does to the edit. Coordinates are pixels from the top
// left corner of the timeline element; the track names are left of it and not
// part of it.
#pragma once

#include "editor/model.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::editor {

// Sizes in pixels for one display scale.
struct TimelineMetrics {
  explicit TimelineMetrics(double scale = 1);

  double scale;
  double pad;       // left of 0:00 and right of the end, so the playhead fits
  double ruler;     // height
  double video;     // natural lane heights
  double together;  // the video lane with the audio in it
  double audio;
  double inset;     // between a clip and the edge of its lane
  double bar;       // height of the strip with the scroll bar, width of the other one
  double thumb;     // shortest scroll thumb
  double edge;      // how far from an edge a press trims
  double snap;      // how far edges jump to a target
  double dragStart; // shorter drags are clicks
};

struct Lane {
  Track track = kVideo;
  bool mix = false; // the video lane also shows the sum of all audio tracks
  double top = 0;   // below the ruler, before scrolling
  double height = 0;
};

// A clip as it is drawn. Boxes of one lane do not overlap.
struct ClipBox {
  size_t lane = 0;
  Track track = kVideo;
  Clip clip;
  double left = 0, right = 0, top = 0, bottom = 0; // scrolled, not cropped
  bool selected = false;
  bool grouped = false; // moves along with the selected clip
  bool dragged = false;
};

struct Hit {
  enum class Area { None, Ruler, Lane, Clip, Start, End, ScrollBar, ScrollBarY };
  Area area = Area::None;
  Track track = kVideo;
  std::string clip;
  double time = 0;
  bool operator==(const Hit&) const = default;
};

struct Pointer {
  double x = 0, y = 0;
  bool alt = false;   // only the pressed clip, no snapping
  bool shift = false; // no snapping
};

class TimelineControl {
public:
  // What the user does. An edit arrives once, when the button is released.
  std::function<void(double time)> onScrub, onScrubEnd;
  std::function<void(const Selection&)> onSelect;
  std::function<void(State next)> onCommit;

  // --- what is shown -----------------------------------------------------------

  // A different edit ends a running drag.
  void setState(const State& state);
  // Includes the drag in progress.
  const State& state() const { return drag_ && drag_->draft ? *drag_->draft : state_; }
  // With `follow` the view turns the page when the playhead runs out of it.
  void setPlayhead(double time, bool follow = false);
  double playhead() const { return playhead_; }
  void setSnapping(bool on) { snapping_ = on; }
  // The audio has no lanes of its own, the video clips show a sum of it.
  void setAudioCollapsed(bool collapsed);
  bool audioCollapsed() const { return collapsed_; }
  void resize(double width, double height, double scale);

  const TimelineMetrics& metrics() const { return metrics_; }
  double width() const { return width_; }
  double height() const { return height_; }
  const std::vector<Lane>& lanes() const { return lanes_; }
  // That shows every lane at its natural height.
  double naturalHeight() const { return metrics_.ruler + naturalLanes_ + metrics_.bar; }
  // Clips that are at least partly visible.
  std::vector<ClipBox> boxes() const;
  Hit hit(double x, double y) const;
  // Goes up whenever anything but the playhead has to be drawn again.
  unsigned version() const { return version_; }

  // --- time and zoom -----------------------------------------------------------

  // Seconds on the ruler: the clip and some room to push clips later.
  double length() const { return length_; }
  double pxPerSecond() const;
  double xOf(double time) const { return metrics_.pad + time * pxPerSecond() - scrollX_; }
  // Never outside the ruler.
  double timeAt(double x) const;
  double zoom() const { return zoom_; }
  double largestZoom() const;
  // Keeps the time at `anchor` in place: a pixel, or the playhead when it is
  // visible, or the middle. Ends a running drag.
  void zoomTo(double zoom, std::optional<double> anchor = {});
  double scrollX() const { return scrollX_; }
  double scrollY() const { return scrollY_; }
  double largestScrollX() const;
  double largestScrollY() const;
  void scrollTo(double x, double y);
  // `x` and `y` in wheel steps, down and right are positive.
  void wheel(double x, double y, const Pointer& at, bool ctrl);
  // Of a scroll bar, from the left or the top.
  struct Thumb {
    double at = 0, length = 0;
  };
  // Nothing when everything is visible.
  std::optional<Thumb> thumbX() const;
  std::optional<Thumb> thumbY() const;

  // --- pointer -----------------------------------------------------------------

  void press(const Pointer& at);
  void move(const Pointer& at);
  void release(const Pointer& at);
  // Alt or Shift changed while the pointer stands still.
  void modifiers(bool alt, bool shift);
  // The drag is taken back; scrubbing stops where it is.
  void cancel();
  bool active() const { return drag_ || scrub_ || grab_; }
  bool scrolling() const { return grab_.has_value(); }
  bool scrubbing() const { return scrub_.has_value(); }
  bool moving() const { return drag_ && drag_->moved && drag_->area == Hit::Area::Clip; }
  // The time a dragged edge locked to.
  std::optional<double> guide() const { return drag_ ? drag_->guide : std::nullopt; }
  // Scrolls while something is dragged past the side. True while it does.
  bool tick(double seconds);

private:
  struct Drag {
    Hit::Area area = Hit::Area::Clip; // Clip moves it, Start and End trim it
    Track track = kVideo;
    std::string clip;
    Clip origin;
    double pressX = 0, pressTime = 0;
    double grab = 0; // from the edge to the pointer, so the edge does not jump
    bool moved = false;
    Pointer last;
    std::optional<State> draft;
    std::optional<double> guide;
  };
  struct Scrub {
    double time = 0;
    Pointer last;
  };
  struct Grab {
    bool vertical = false;
    double offset = 0; // from the start of the thumb
  };

  void updateLanes();
  void updateDrag(const Pointer& at);
  void endScrub();
  double viewport() const { return std::max(1.0, width_ - 2 * metrics_.pad); }
  double lanesHeight() const;

  TimelineMetrics metrics_;
  State state_;
  std::vector<Lane> lanes_;
  double width_ = 0, height_ = 0, naturalLanes_ = 0;
  double length_ = 1, zoom_ = 1, scrollX_ = 0, scrollY_ = 0, playhead_ = 0;
  bool snapping_ = true, collapsed_ = true;
  std::optional<Drag> drag_;
  std::optional<Scrub> scrub_;
  std::optional<Grab> grab_;
  unsigned version_ = 1;
};

} // namespace shard::ui::editor
