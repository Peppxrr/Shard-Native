// Tooltips for everything with a title attribute: half a second after the mouse
// or the keyboard focus arrives. data-shortcut="Ctrl+S" is shown behind the
// text, data-tooltip-side="right" puts it beside the element.
#pragma once

#include "widgets/overlays.h"

#include <memory>

namespace shard::ui {

class Tooltips {
public:
  explicit Tooltips(Overlays& overlays);

private:
  void frame();
  bool layout();
  void hide();

  Overlays& overlays_;
  Listeners listeners_;
  std::vector<std::shared_ptr<void>> hooks_;
  ElementRef box_;       // the tooltip itself
  ElementRef candidate_; // under the mouse or focused
  ElementRef shown_;
  double since_ = 0, hiddenAt_ = -10;
  bool dismissed_ = false; // until another element is the candidate
};

} // namespace shard::ui
