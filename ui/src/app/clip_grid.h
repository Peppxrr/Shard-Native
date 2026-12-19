// How many clip cards fit side by side. One rule for every grid of clips.
#pragma once

#include <algorithm>
#include <cmath>

namespace shard::ui::app {

inline constexpr float kClipGap = 16;     // dp between cards
inline constexpr float kClipCaption = 66; // title, meta line and the space below a card

// Cards are about 250 dp wide and grow on very wide grids, so an ultrawide
// screen gets larger pictures instead of twenty columns.
inline int clipColumns(float width)
{
  const float ideal = 250 + 70 * std::clamp((width - 1600) / 1600, 0.f, 1.f);
  return std::max(1, static_cast<int>(std::lround(width / ideal)));
}

// `width` is the grid without its outer margins.
inline float clipCardWidth(float width, int columns) // rounded down, so a row never wraps early
{
  return std::floor(((width + kClipGap) / static_cast<float>(columns) - kClipGap) * 10) / 10;
}
inline float clipPictureHeight(float width, int columns) { return clipCardWidth(width, columns) * 9 / 16; }

inline float clipRowHeight(float width, int columns) { return clipPictureHeight(width, columns) + kClipCaption; }

} // namespace shard::ui::app
