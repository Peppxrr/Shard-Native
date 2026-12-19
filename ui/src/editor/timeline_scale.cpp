#include "editor/timeline_scale.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace shard::ui::editor {

namespace {

constexpr double kLabelDistance = 72;
// Four pixels per frame at 60 fps.
constexpr double kFramePxPerSecond = 240;

} // namespace

double maxZoom(double duration, double viewportWidth)
{
  if (!(duration > 0) || !(viewportWidth > 0))
    return 1;
  return std::max(16.0, kFramePxPerSecond * duration / viewportWidth);
}

double pixelsPerSecond(double duration, double viewportWidth, double zoom)
{
  if (!(duration > 0) || !(viewportWidth > 0))
    return 1;
  return viewportWidth / duration * std::clamp(zoom, 1.0, maxZoom(duration, viewportWidth));
}

double timeToPixel(double time, double pxPerSecond, double scroll) { return time * pxPerSecond - scroll; }

double pixelToTime(double pixel, double pxPerSecond, double scroll)
{
  return pxPerSecond > 0 ? std::max(0.0, (pixel + scroll) / pxPerSecond) : 0;
}

double zoomScroll(double scroll, double anchor, double oldPx, double newPx, double viewportWidth, double duration)
{
  const double time = (scroll + anchor) / oldPx;
  return std::clamp(time * newPx - anchor, 0.0, std::max(0.0, duration * newPx - viewportWidth));
}

double rulerStep(double pxPerSecond)
{
  for (const double step : {0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0, 1800.0})
    if (step * pxPerSecond >= kLabelDistance)
      return step;
  double step = 3600;
  while (step * pxPerSecond < kLabelDistance)
    step *= 2;
  return step;
}

std::vector<RulerTick> rulerTicks(double duration, double pxPerSecond, double from, double to)
{
  if (!std::isfinite(duration) || !(duration > 0) || !std::isfinite(pxPerSecond) || !(pxPerSecond > 0))
    return {};
  const double major = rulerStep(pxPerSecond);
  const int divisions = major == 2 || major == 120 ? 4 : 5;
  const double minor = major / divisions;
  const auto first = std::max<int64_t>(0, static_cast<int64_t>(std::floor(from / major)) * divisions);
  const auto last = static_cast<int64_t>(std::floor((std::min(duration, to) + 0.000001) / minor));
  std::vector<RulerTick> ticks;
  for (int64_t index = first; index <= last; ++index) {
    const double time = std::round(static_cast<double>(index) * minor * 1e6) / 1e6;
    ticks.push_back({time, index % divisions == 0 ? formatRulerTime(time, major) : std::string()});
  }
  return ticks;
}

std::string formatRulerTime(double time, double step)
{
  const int precision = step >= 1 ? 0 : step == 0.25 ? 2 : 1;
  const int64_t scale = precision == 2 ? 100 : precision == 1 ? 10 : 1;
  const int64_t units = std::max<int64_t>(0, std::llround(time * static_cast<double>(scale)));
  const int64_t seconds = units / scale;
  const int hours = static_cast<int>(seconds / 3600);
  const int minutes = static_cast<int>(seconds / 60 % 60);
  const int rest = static_cast<int>(seconds % 60);
  char text[48];
  if (hours)
    std::snprintf(text, sizeof text, "%d:%02d:%02d", hours, minutes, rest);
  else
    std::snprintf(text, sizeof text, "%d:%02d", minutes, rest);
  std::string result = text;
  if (precision) {
    std::snprintf(text, sizeof text, ".%0*d", precision, static_cast<int>(units % scale));
    result += text;
  }
  return result;
}

std::string formatClock(double seconds, bool milliseconds)
{
  const int64_t total = std::llround(std::max(0.0, std::isfinite(seconds) ? seconds : 0.0) * 1000);
  const int64_t whole = milliseconds ? total / 1000 : static_cast<int64_t>(std::max(0.0, seconds));
  const int hours = static_cast<int>(whole / 3600);
  const int minutes = static_cast<int>(whole / 60 % 60);
  const int rest = static_cast<int>(whole % 60);
  char text[48];
  if (hours)
    std::snprintf(text, sizeof text, "%d:%02d:%02d", hours, minutes, rest);
  else
    std::snprintf(text, sizeof text, "%d:%02d", minutes, rest);
  std::string result = text;
  if (milliseconds) {
    std::snprintf(text, sizeof text, ".%03d", static_cast<int>(total % 1000));
    result += text;
  }
  return result;
}

std::optional<double> parseClock(const std::string& text)
{
  size_t begin = text.find_first_not_of(" \t");
  size_t end = text.find_last_not_of(" \t");
  if (begin == std::string::npos)
    return std::nullopt;
  const std::string value = text.substr(begin, end - begin + 1);
  double total = 0;
  int parts = 0;
  size_t at = 0;
  while (true) {
    const size_t colon = value.find(':', at);
    const std::string part = value.substr(at, colon == std::string::npos ? std::string::npos : colon - at);
    const bool last = colon == std::string::npos;
    // Digits, and a fraction only in the seconds.
    if (part.empty() || part.find_first_not_of(last ? "0123456789." : "0123456789") != std::string::npos ||
        std::count(part.begin(), part.end(), '.') > 1 || part == ".")
      return std::nullopt;
    const double number = std::strtod(part.c_str(), nullptr);
    if (parts > 0 && number >= 60)
      return std::nullopt;
    total = total * 60 + number;
    if (++parts > 3)
      return std::nullopt;
    if (last)
      break;
    at = colon + 1;
  }
  return total;
}

} // namespace shard::ui::editor
