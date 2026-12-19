// Seconds to pixels: zoom, scrolling and the ruler. Pixels are whatever unit the
// caller draws in; nothing here knows the display scale.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace shard::ui::editor {

// Zoom 1 shows everything. The largest zoom is sixteen times that, or enough to
// work on single frames of a long recording.
double maxZoom(double duration, double viewportWidth);
double pixelsPerSecond(double duration, double viewportWidth, double zoom);

double timeToPixel(double time, double pxPerSecond, double scroll = 0);
double pixelToTime(double pixel, double pxPerSecond, double scroll = 0);

// The scroll position that keeps the time under `anchor` in place when the zoom
// changes. `anchor` is a distance from the left edge of the viewport.
double zoomScroll(double scroll, double anchor, double oldPx, double newPx, double viewportWidth, double duration);

struct RulerTick {
  double time = 0;
  std::string label; // empty: a short line between two labels
};
// Seconds between two labels, at least 72 units apart.
double rulerStep(double pxPerSecond);
// The ticks between `from` and `to`, with one more before `from` so a label
// that starts outside still shows.
std::vector<RulerTick> rulerTicks(double duration, double pxPerSecond, double from, double to);
std::string formatRulerTime(double time, double step);

// "1:05", or "1:05.250" with milliseconds; hours when there are any.
std::string formatClock(double seconds, bool milliseconds);
// Reads what formatClock writes, and plain seconds ("65.25"). Nothing for
// text that is not a time.
std::optional<double> parseClock(const std::string& text);

} // namespace shard::ui::editor
