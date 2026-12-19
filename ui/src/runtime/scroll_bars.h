// When the scroll bars of a window can be seen, and what the wheel does in a row
// that only goes sideways.
//
// A bar keeps its place in the layout but is transparent. It appears while the
// pointer moves over what it scrolls, and fades out soon after. The style sheet
// has the looks: scrollbarvertical.shown in base.rcss.
#pragma once

#include "runtime/element_ref.h"
#include "runtime/tasks.h"

#include <RmlUi/Core/Element.h>

#include <optional>

namespace Rml {
class Context;
}

namespace shard::ui {

class ScrollBars {
public:
  explicit ScrollBars(Rml::Context& context) : context_(context) {}
  ScrollBars(const ScrollBars&) = delete;
  ScrollBars& operator=(const ScrollBars&) = delete;
  ~ScrollBars() { runtime::cancelTimer(timer_); }

  // After RmlUi knows where the pointer is.
  void pointerMoved(Rml::Vector2i at);
  // Wheel steps, down and right are positive. What is left for RmlUi to do with
  // them, if anything.
  std::optional<Rml::Vector2f> wheel(Rml::Vector2f steps);

private:
  void show(Rml::Element* container);
  void look();
  // Like RmlUi does it, for a container that is not the closest one.
  void scroll(Rml::Element* container, float steps);

  Rml::Context& context_;
  ElementRef shown_;
  Rml::Vector2i pointer_{-1, -1};
  double until_ = 0;
  runtime::TimerId timer_ = 0;

  ElementRef wheeled_; // the last one that moved
  double wheeledAt_ = -1;
  std::optional<float> top_; // where scroll() is going
};

} // namespace shard::ui
