#pragma once

// Pure frame-pacing analysis shared by the performance monitor and its tests.
// No GPU, PDH or clock dependency.
//
// How VideoPipeline loses frames. Every output tick is drawn and encoded, or
// skipped for exactly one reason, at the time it happens:
// - lagged: the render thread woke up too late for the tick;
// - gpuBlocked: the GPU had not finished earlier frames, so drawing more would
//   only have lengthened its queue;
// - stalled: the encoder still held every surface.
// Skipped frames are gaps in the file. Nothing is queued for later or repeated,
// so losses end as soon as the load that caused them does.

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace shard {

enum class PerfCause {
  Ok,
  // Frames are lost because the GPU is busy with other work: Shard's own
  // drawing does not finish, or the encoder waits behind the game.
  GpuStarved,
  // Render deadlines are missed while the GPU has headroom (or its counters
  // are unavailable): CPU starvation, driver stalls, blocking work.
  RenderStall,
  // Frames render on time but the encoder cannot keep up.
  EncoderOverloaded,
};

inline const char* perfCauseName(PerfCause cause)
{
  switch (cause) {
    case PerfCause::GpuStarved: return "gpu_starved";
    case PerfCause::RenderStall: return "render_stall";
    case PerfCause::EncoderOverloaded: return "encoder_overloaded";
    default: return "ok";
  }
}

// Plain-English guidance for the user. `priorityActive` is true when Windows
// accepted the raised GPU priority.
inline std::string perfCauseHint(PerfCause cause, bool priorityActive)
{
  switch (cause) {
    case PerfCause::GpuStarved:
      return std::string("Your GPU is maxed out. ") +
             (priorityActive ? "Cap the game's FPS or lower its graphics settings."
                             : "Cap the game's FPS or turn on Recording priority.");
    case PerfCause::RenderStall:
      return "Recording is missing frames even though the GPU has headroom. Close heavy background apps; "
             "if it keeps happening, export diagnostics and send them to us.";
    case PerfCause::EncoderOverloaded:
      return "The video encoder can't keep up. Lower the recording resolution, frame rate or bitrate, "
             "or choose a hardware encoder.";
    default: return {};
  }
}

// Monotonic pipeline counters (VideoPipeline::Counters). They restart from
// zero when the pipeline does.
struct FrameCounters {
  uint64_t ticks = 0;
  uint64_t lagged = 0;
  uint64_t gpuBlocked = 0;
  uint64_t stalled = 0;
  uint64_t encoded = 0;
};

inline uint32_t counterDelta(uint64_t previous, uint64_t current)
{
  return static_cast<uint32_t>(current >= previous ? current - previous : current);
}

// One short interval of frame accounting (the monitor uses 250 ms).
struct FrameSlice {
  uint64_t startUs = 0;
  uint64_t endUs = 0;
  uint32_t rendered = 0;   // output ticks, lost ones included
  uint32_t lagged = 0;     // ticks lost before encoding: late or GPU still busy
  uint32_t gpuBlocked = 0; // the part of `lagged` lost to unfinished GPU work
  uint32_t encoded = 0;    // frames handed to the encoder
  uint32_t stalled = 0;    // ticks lost because the encoder held every surface
  double engine3d = -1;    // busiest 3D engine during the interval; < 0 = unknown
  double videoEncode = -1; // busiest video encode engine; < 0 = unknown
  bool texturePath = false; // a zero-copy hardware encoder took the frames
};

inline FrameSlice frameSlice(const FrameCounters& previous, const FrameCounters& current, bool texturePath,
                             uint64_t startUs, uint64_t endUs)
{
  FrameSlice slice;
  slice.startUs = startUs;
  slice.endUs = endUs;
  slice.texturePath = texturePath;
  slice.rendered = counterDelta(previous.ticks, current.ticks);
  slice.gpuBlocked = std::min(slice.rendered, counterDelta(previous.gpuBlocked, current.gpuBlocked));
  slice.lagged = std::min(slice.rendered, counterDelta(previous.lagged, current.lagged) + slice.gpuBlocked);
  slice.stalled = std::min(slice.rendered - slice.lagged, counterDelta(previous.stalled, current.stalled));
  slice.encoded = counterDelta(previous.encoded, current.encoded);
  return slice;
}

// The 3D engine counts as saturated from here; games that pin the GPU read
// 95-100 % while short spikes from other apps stay well below.
constexpr double kGpuBusyPercent = 90.0;
// The video encode engine (NVENC/VCN/QSV) counts as saturated from here.
constexpr double kEncoderBusyPercent = 85.0;
// At least this share of rendered frames in a window must be lost before a
// cause is reported.
constexpr double kLossThreshold = 0.02;

struct WindowTotals {
  uint32_t rendered = 0;
  uint32_t lagged = 0;
  uint32_t encoded = 0;
  uint32_t stalled = 0;
  // Lost frames (lagged + stalled) attributed slice by slice, so the window's
  // cause follows where the frames were actually lost.
  uint32_t lostGpu = 0;
  uint32_t lostRender = 0;
  uint32_t lostEncoder = 0;
  uint64_t durationUs = 0; // how long it really was: a wait ends late on a busy PC

  double encodedPerSecond() const { return durationUs ? encoded * 1e6 / double(durationUs) : 0; }
};

// Per-slice attribution:
// - ticks lost to unfinished GPU work: GPU starvation, whatever the counters say;
// - late ticks: GPU starvation while the 3D engine is saturated, otherwise a
//   render stall (CPU, driver, blocking work, or GPU counters unavailable);
// - encoder stalls: the encoder when the video encode engine is saturated; GPU
//   starvation when the 3D engine is. A zero-copy encoder whose encode engine
//   has headroom is waiting for the GPU too, even when the once-a-second 3D
//   average reads below saturation. Otherwise, or with unknown counters, the
//   encoder (e.g. a software encoder).
inline void addSlice(WindowTotals& totals, const FrameSlice& slice)
{
  totals.rendered += slice.rendered;
  totals.lagged += slice.lagged;
  totals.encoded += slice.encoded;
  totals.stalled += slice.stalled;
  totals.durationUs += slice.endUs - slice.startUs;
  const bool gpuBusy = slice.engine3d >= kGpuBusyPercent;
  totals.lostGpu += slice.gpuBlocked;
  (gpuBusy ? totals.lostGpu : totals.lostRender) += slice.lagged - slice.gpuBlocked;
  if (slice.stalled) {
    const bool encodeBusy = slice.videoEncode >= kEncoderBusyPercent;
    const bool textureWaitsOnGpu = slice.texturePath && slice.engine3d >= 0 && slice.videoEncode >= 0;
    (!encodeBusy && (gpuBusy || textureWaitsOnGpu) ? totals.lostGpu : totals.lostEncoder) += slice.stalled;
  }
}

inline PerfCause classifyFrameLoss(const WindowTotals& totals)
{
  const uint32_t lost = totals.lagged + totals.stalled;
  if (!lost || !totals.rendered || double(lost) / double(totals.rendered) < kLossThreshold)
    return PerfCause::Ok;
  // The cause that lost the most frames; ties favour GPU, then encoder.
  if (totals.lostGpu >= totals.lostEncoder && totals.lostGpu >= totals.lostRender && totals.lostGpu)
    return PerfCause::GpuStarved;
  if (totals.lostEncoder >= totals.lostRender && totals.lostEncoder)
    return PerfCause::EncoderOverloaded;
  return PerfCause::RenderStall;
}

// Any lost frame inside a span marks it on the clip, even below the
// classification threshold: users see exactly where frames were dropped.
struct LagSegment {
  double start = 0; // seconds from clip start
  double end = 0;
  uint32_t lagged = 0;
  uint32_t stalled = 0;
  PerfCause cause = PerfCause::Ok;
};

struct ClipLag {
  uint32_t frames = 0;
  uint32_t lagged = 0;
  uint32_t stalled = 0;
  PerfCause cause = PerfCause::Ok; // cause of the most lost frames
  std::vector<LagSegment> segments;
};

// Slices that lose frames and lie less than `mergeGapUs` apart form one
// segment. Slices are clipped to [startUs, endUs).
inline ClipLag clipLagFromSlices(const std::deque<FrameSlice>& slices, uint64_t startUs, uint64_t endUs,
                                 uint64_t mergeGapUs = 1000000)
{
  ClipLag lag;
  if (endUs <= startUs)
    return lag;
  struct Open {
    bool active = false;
    uint64_t startUs = 0;
    uint64_t endUs = 0;
    WindowTotals totals;
  } open;
  uint32_t lostByCause[4] = {};
  const auto close = [&] {
    if (!open.active)
      return;
    LagSegment segment;
    segment.start = double(open.startUs - startUs) / 1e6;
    segment.end = double(open.endUs - startUs) / 1e6;
    segment.lagged = open.totals.lagged;
    segment.stalled = open.totals.stalled;
    // Within a lossy span every lost frame counts, so classify by the span's
    // own losses rather than the window threshold.
    WindowTotals span = open.totals;
    span.rendered = span.lagged + span.stalled;
    segment.cause = classifyFrameLoss(span);
    lostByCause[static_cast<int>(segment.cause)] += segment.lagged + segment.stalled;
    lag.segments.push_back(segment);
    open = {};
  };
  for (const auto& slice : slices) {
    if (slice.endUs <= startUs || slice.startUs >= endUs)
      continue;
    lag.frames += slice.rendered;
    lag.lagged += slice.lagged;
    lag.stalled += slice.stalled;
    if (!slice.lagged && !slice.stalled)
      continue;
    const uint64_t sliceStart = std::max(slice.startUs, startUs);
    const uint64_t sliceEnd = std::min(slice.endUs, endUs);
    if (open.active && sliceStart > open.endUs + mergeGapUs)
      close();
    if (!open.active) {
      open.active = true;
      open.startUs = sliceStart;
    }
    open.endUs = sliceEnd;
    addSlice(open.totals, slice);
  }
  close();
  uint32_t worst = 0;
  for (int cause = 1; cause < 4; ++cause) {
    if (lostByCause[cause] > worst) {
      worst = lostByCause[cause];
      lag.cause = static_cast<PerfCause>(cause);
    }
  }
  return lag;
}

} // namespace shard
