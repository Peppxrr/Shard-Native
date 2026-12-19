// Where a popover goes.
#pragma once

#include "widgets/dom.h"

#include <algorithm>
#include <cmath>

namespace shard::ui {

enum class Side { Below, Above, Right, Left };
enum class Align { Start, Center, End };

struct Placed {
  float x = 0, y = 0;
  float maxHeight = 0; // the popover has to scroll beyond this
  Side side = Side::Below;
};

// Puts a box of `width` x `height` next to `anchor`. It flips to the other side
// when the wanted one is too small and the other one is larger, slides along
// the anchor to stay inside the window and keeps `margin` from its edges.
inline Placed place(const dom::Rect& anchor, float width, float height, float windowWidth, float windowHeight, Side side, Align align, float gap, float margin)
{
  const bool vertical = side == Side::Below || side == Side::Above;
  const float before = vertical ? anchor.y - gap - margin : anchor.x - gap - margin;
  const float after = vertical ? windowHeight - anchor.bottom() - gap - margin : windowWidth - anchor.right() - gap - margin;
  const float needed = vertical ? height : width;

  bool goAfter = side == Side::Below || side == Side::Right;
  if (needed > (goAfter ? after : before) && (goAfter ? before > after : after > before))
    goAfter = !goAfter;

  Placed placed;
  placed.side = vertical ? (goAfter ? Side::Below : Side::Above) : (goAfter ? Side::Right : Side::Left);
  auto along = [&](float start, float length, float size, float window) {
    float at = align == Align::Start ? start : align == Align::End ? start + length - size : start + (length - size) / 2;
    at = std::min(at, window - margin - size);
    return std::max(at, margin);
  };
  if (vertical) {
    placed.maxHeight = std::max(0.f, goAfter ? after : before);
    const float shown = std::min(height, placed.maxHeight);
    placed.y = goAfter ? anchor.bottom() + gap : anchor.y - gap - shown;
    placed.x = along(anchor.x, anchor.width, width, windowWidth);
  } else {
    placed.maxHeight = std::max(0.f, windowHeight - 2 * margin);
    placed.x = goAfter ? std::min(anchor.right() + gap, windowWidth - margin - width) : anchor.x - gap - width;
    placed.x = std::max(placed.x, margin);
    placed.y = along(anchor.y, anchor.height, std::min(height, placed.maxHeight), windowHeight);
  }
  // Whole pixels keep text and borders sharp.
  placed.x = std::round(placed.x);
  placed.y = std::round(placed.y);
  return placed;
}

} // namespace shard::ui
