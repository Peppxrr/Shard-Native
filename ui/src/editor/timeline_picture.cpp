#include "editor/timeline_picture.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace shard::ui::editor {

Peaks::Peaks(double duration, std::vector<float> values) : duration_(std::max(0.000001, duration))
{
  for (float& value : values)
    value = std::isfinite(value) ? std::clamp(value, 0.f, 1.f) : 0.f;
  reference_ = loudReference(values);
  levels_.push_back(std::move(values));
  while (levels_.back().size() > 64) {
    const std::vector<float>& fine = levels_.back();
    std::vector<float> coarse((fine.size() + 1) / 2);
    for (size_t i = 0; i < fine.size(); ++i)
      coarse[i / 2] = std::max(coarse[i / 2], fine[i]);
    levels_.push_back(std::move(coarse));
  }
}

float Peaks::between(double from, double to) const
{
  const std::vector<float>& fine = levels_.front();
  if (fine.empty() || to <= 0 || from >= duration_)
    return 0;
  const double perSecond = static_cast<double>(fine.size()) / duration_;
  const double size = static_cast<double>(fine.size());
  double first = std::max(0.0, from * perSecond), last = std::min(size, to * perSecond);
  if (last - first < 1) {
    const double middle = (first + last) / 2 - 0.5;
    const double at = std::clamp(middle, 0.0, size - 1);
    const size_t left = static_cast<size_t>(at), right = std::min(left + 1, fine.size() - 1);
    const float share = static_cast<float>(at - std::floor(at));
    return fine[left] * (1 - share) + fine[right] * share;
  }
  size_t level = 0;
  while (last - first > 4 && level + 1 < levels_.size()) {
    first /= 2;
    last /= 2;
    ++level;
  }
  const std::vector<float>& values = levels_[level];
  const size_t end = std::min(values.size(), static_cast<size_t>(std::ceil(last)));
  float peak = 0;
  for (size_t i = static_cast<size_t>(first); i < end; ++i)
    peak = std::max(peak, values[i]);
  return peak;
}

float loudReference(std::vector<float> values)
{
  std::erase_if(values, [](float value) { return !(value > 0.0001f); });
  if (values.empty())
    return 1;
  const auto at = values.begin() + static_cast<ptrdiff_t>((values.size() - 1) * 95 / 100);
  std::nth_element(values.begin(), at, values.end());
  return *at;
}

std::vector<float> waveColumns(const Peaks& peaks, double from, double secondsPerColumn, int count)
{
  std::vector<float> columns(static_cast<size_t>(std::max(0, count)));
  for (size_t i = 0; i < columns.size(); ++i) {
    const double start = from + static_cast<double>(i) * secondsPerColumn;
    columns[i] = std::min(1.f, peaks.between(start, start + secondsPerColumn) / peaks.reference());
  }
  return columns;
}

std::vector<float> mixColumns(const State& state, const PeakMap& peaks, double from, double secondsPerColumn, int count)
{
  std::vector<float> columns(static_cast<size_t>(std::max(0, count)));
  for (const AudioTrack* track : audibleTracks(state)) {
    const auto found = peaks.find(track->info.streamIndex);
    if (found == peaks.end() || !found->second)
      continue;
    const bool audible = track->included && !track->muted && track->volume > 0;
    const float gain = audible ? static_cast<float>(track->volume) : 1.f;
    for (const Clip& clip : trackClips(state, track->info.streamIndex)) {
      const double first = std::floor((clip.timelineStart - from) / secondsPerColumn);
      const double last = std::ceil((clip.end() - from) / secondsPerColumn);
      const auto begin = static_cast<int64_t>(std::clamp(first, 0.0, static_cast<double>(columns.size())));
      const auto end = static_cast<int64_t>(std::clamp(last, 0.0, static_cast<double>(columns.size())));
      for (int64_t i = begin; i < end; ++i) {
        const double start = std::max(clip.timelineStart, from + static_cast<double>(i) * secondsPerColumn);
        const double stop = std::min(clip.end(), from + static_cast<double>(i + 1) * secondsPerColumn);
        if (stop > start)
          columns[static_cast<size_t>(i)] +=
              gain * found->second->between(clip.sourceStart + start - clip.timelineStart,
                                            clip.sourceStart + stop - clip.timelineStart);
      }
    }
  }
  return columns;
}

float mixReference(const State& state, const PeakMap& peaks)
{
  constexpr int kColumns = 2400;
  const std::vector<TimeRange> ranges = audibleRanges(state);
  if (ranges.empty())
    return 1;
  return loudReference(mixColumns(state, peaks, 0, ranges.back().end / kColumns, kColumns));
}

std::vector<GridTile> gridTiles(double origin, double tileWidth, double left, double right)
{
  std::vector<GridTile> tiles;
  if (!(tileWidth >= 1) || !(right > left))
    return tiles;
  for (auto index = static_cast<long long>(std::floor((left - origin) / tileWidth));; ++index) {
    const double start = origin + static_cast<double>(index) * tileWidth;
    if (start >= right)
      return tiles;
    GridTile tile;
    tile.index = index;
    tile.left = std::max(start, left);
    tile.right = std::min(start + tileWidth, right);
    tile.cropLeft = (tile.left - start) / tileWidth;
    tile.cropRight = (tile.right - start) / tileWidth;
    if (tile.right > tile.left)
      tiles.push_back(tile);
  }
}

std::vector<FilmTile> filmTiles(const ClipRange& clip, double clipLeft, double pxPerSecond, double tileWidth,
                                double visibleLeft, double visibleRight, double duration)
{
  std::vector<FilmTile> tiles;
  if (!(pxPerSecond > 0) || !(duration > 0))
    return tiles;
  // Times of a fixed grid that is halved as the zoom grows, so nearly every
  // picture is still of use after zooming or resizing a little.
  const double tileSeconds = tileWidth / pxPerSecond;
  const double spacing = duration / std::exp2(std::max(0.0, std::ceil(std::log2(duration / tileSeconds))));
  // The strip of the whole recording, as if it began where the clip begins.
  const double origin = clipLeft - clip.sourceStart * pxPerSecond;
  for (const GridTile& grid : gridTiles(origin, tileWidth, std::max(clipLeft, visibleLeft),
                                        std::min(clipLeft + clip.length() * pxPerSecond, visibleRight))) {
    const double middle = (static_cast<double>(grid.index) + 0.5) * tileSeconds;
    tiles.push_back({grid.left, grid.right, grid.cropLeft, grid.cropRight,
                     std::min(duration, (std::floor(middle / spacing) + 0.5) * spacing)});
  }
  return tiles;
}

std::vector<LagSpan> lagSpans(const State& state, const std::vector<contract::ClipLagSegment>& segments)
{
  std::vector<LagSpan> spans;
  for (const Clip& clip : state.video) {
    for (size_t i = 0; i < segments.size(); ++i) {
      const double start = std::max(segments[i].start, clip.sourceStart), end = std::min(segments[i].end, clip.sourceEnd);
      const double shift = clip.timelineStart - clip.sourceStart;
      if (segments[i].end > clip.sourceStart && segments[i].start < clip.sourceEnd)
        spans.push_back({{start + shift, std::max(start, end) + shift}, i});
    }
  }
  return spans;
}

} // namespace shard::ui::editor
