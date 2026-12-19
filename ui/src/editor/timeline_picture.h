// What the timeline draws inside the clips: waveforms and stills, worked out for
// the visible part only.
#pragma once

#include "editor/model.h"

#include <map>
#include <memory>
#include <vector>

namespace shard::ui::editor {

// The waveform of one audio track with coarser copies of itself, so a column of
// an hour-long recording costs as little as one of a short clip.
class Peaks {
public:
  Peaks(double duration, std::vector<float> values);

  // Loudest value between two times; between two values when zoomed in further
  // than the waveform is fine. Silence outside the recording.
  float between(double from, double to) const;
  // What counts as loud in this track: only a twentieth of it is louder.
  float reference() const { return reference_; }
  double duration() const { return duration_; }

private:
  double duration_;
  std::vector<std::vector<float>> levels_; // each half as long as the one before
  float reference_ = 1;
};
using PeakMap = std::map<int, std::shared_ptr<const Peaks>>; // by stream index

// The value below which 95 % of the sound lies; 1 for silence.
float loudReference(std::vector<float> values);

// Heights from 0 to 1 for `count` columns, the first starting `from` seconds
// into the source.
std::vector<float> waveColumns(const Peaks& peaks, double from, double secondsPerColumn, int count);

// All audible tracks added up at their volume, in timeline seconds. Not scaled.
std::vector<float> mixColumns(const State& state, const PeakMap& peaks, double from, double secondsPerColumn,
                              int count);
// loudReference() of the whole mix.
float mixReference(const State& state, const PeakMap& peaks);

// Pieces of a strip of equal tiles that starts at `origin`, cropped to the part
// between `left` and `right`. Tiles fixed to the recording keep their pictures
// when a clip is trimmed or the view scrolls.
struct GridTile {
  long long index = 0;
  double left = 0, right = 0;         // pixels
  double cropLeft = 0, cropRight = 1; // the same as shares of the tile
};
std::vector<GridTile> gridTiles(double origin, double tileWidth, double left, double right);

// One picture of a filmstrip. The strip is fixed to the recording, so trimming
// and moving a clip never makes the pictures slide inside it.
struct FilmTile {
  double left = 0, right = 0; // pixels, cropped to the clip and the visible part
  double cropLeft = 0, cropRight = 1; // the same as shares of the picture
  double time = 0;            // source seconds to show
};
std::vector<FilmTile> filmTiles(const ClipRange& clip, double clipLeft, double pxPerSecond, double tileWidth,
                                double visibleLeft, double visibleRight, double duration);

// Frames that were dropped while recording, where the video clips show them.
struct LagSpan {
  TimeRange time;  // timeline seconds
  size_t segment = 0; // which of the recording's
};
std::vector<LagSpan> lagSpans(const State& state, const std::vector<contract::ClipLagSegment>& segments);

} // namespace shard::ui::editor
