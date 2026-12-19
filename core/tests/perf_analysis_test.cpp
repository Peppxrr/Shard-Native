// Frame-loss attribution, clip lag segments and GPU engine
// counter parsing.
#undef NDEBUG
#include "gpu_engines.h"
#include "perf_analysis.h"

#include <cassert>
#include <cmath>
#include <cstdio>

using namespace shard;

namespace {

FrameSlice slice(uint64_t startMs, uint32_t rendered, uint32_t lagged, uint32_t stalled, double engine3d = -1,
                 double videoEncode = -1)
{
  FrameSlice s;
  s.startUs = startMs * 1000;
  s.endUs = (startMs + 250) * 1000;
  s.rendered = rendered;
  s.lagged = lagged;
  s.encoded = rendered;
  s.stalled = stalled;
  s.engine3d = engine3d;
  s.videoEncode = videoEncode;
  return s;
}

bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

WindowTotals totals(std::initializer_list<FrameSlice> slices)
{
  WindowTotals window;
  for (const auto& s : slices)
    addSlice(window, s);
  return window;
}

} // namespace

int main()
{
  // Counters restart from zero after a video reset; deltas must not wrap.
  // {ticks, lagged, gpuBlocked, stalled, encoded}
  FrameSlice reset = frameSlice({1000, 40, 5, 3, 952}, {30, 2, 0, 0, 28}, true, 0, 250000);
  assert(reset.rendered == 30 && reset.lagged == 2 && reset.encoded == 28 && reset.stalled == 0);
  // Every tick has one outcome, and work the GPU had not finished counts as lag.
  FrameSlice mixed = frameSlice({100, 0, 0, 0, 100}, {115, 1, 2, 3, 109}, true, 0, 250000);
  assert(mixed.rendered == 15 && mixed.lagged == 3 && mixed.gpuBlocked == 2 && mixed.stalled == 3);
  assert(mixed.encoded == 9 && mixed.lagged + mixed.stalled + mixed.encoded == mixed.rendered);
  assert(mixed.texturePath && !frameSlice({}, {15, 0, 0, 0, 15}, false, 0, 250000).texturePath);
  // Windows ends a wait up to 16 ms late, so four slices last longer than a
  // second. That must not read as more frames per second than there are.
  const FrameSlice late = frameSlice({}, {16, 0, 0, 0, 16}, true, 0, 266667);
  assert(std::abs(totals({late, late, late, late}).encodedPerSecond() - 60) < 0.1);
  assert(WindowTotals{}.encodedPerSecond() == 0);
  // Frames lost to unfinished GPU work are GPU starvation even when the
  // once-a-second counters read low or are missing.
  FrameSlice blocked = slice(0, 15, 6, 0, 40);
  blocked.gpuBlocked = 6;
  assert(classifyFrameLoss(totals({blocked})) == PerfCause::GpuStarved);
  blocked.engine3d = -1;
  assert(classifyFrameLoss(totals({blocked})) == PerfCause::GpuStarved);

  // Classification thresholds and precedence.
  assert(classifyFrameLoss(totals({slice(0, 300, 1, 0, 99)})) == PerfCause::Ok); // 0.3 %
  assert(classifyFrameLoss(totals({slice(0, 300, 30, 0, 99)})) == PerfCause::GpuStarved);
  assert(classifyFrameLoss(totals({slice(0, 300, 30, 0, 40)})) == PerfCause::RenderStall);
  assert(classifyFrameLoss(totals({slice(0, 300, 30, 0)})) == PerfCause::RenderStall); // GPU unknown
  // Texture encoder stalls behind a saturated 3D engine with NVENC idle: the
  // GPU, not the encoder, is the bottleneck.
  assert(classifyFrameLoss(totals({slice(0, 300, 2, 120, 97, 2)})) == PerfCause::GpuStarved);
  assert(classifyFrameLoss(totals({slice(0, 300, 0, 120, 30, 95)})) == PerfCause::EncoderOverloaded);
  assert(classifyFrameLoss(totals({slice(0, 300, 0, 120, 30, 5)})) == PerfCause::EncoderOverloaded);
  // Only losses during busy slices count as evidence.
  assert(classifyFrameLoss(totals({slice(0, 150, 0, 0, 99), slice(250, 150, 20, 0, 40)})) == PerfCause::RenderStall);

  // Mostly GPU-starved loss: late frames and encoder stalls at 98 % 3D.
  assert(classifyFrameLoss(totals({slice(0, 15, 4, 3, 98, 10), slice(250, 15, 5, 4, 99, 10),
                                   slice(500, 15, 1, 0, 60, 10)})) == PerfCause::GpuStarved);
  // One brief GPU-starved slice, then most frames lost to render stalls with
  // headroom: the window follows where the frames were lost.
  WindowTotals briefSpike = totals({slice(0, 15, 2, 0, 99), slice(250, 15, 6, 0, 45), slice(500, 15, 7, 0, 40),
                                    slice(750, 15, 5, 0, 50)});
  assert(briefSpike.lostGpu == 2 && briefSpike.lostRender == 18);
  assert(classifyFrameLoss(briefSpike) == PerfCause::RenderStall);
  // Encoder saturation: stalls with the video encode engine pinned, even
  // while the game also loads the 3D engine.
  WindowTotals encoderBound = totals({slice(0, 15, 0, 6, 95, 99), slice(250, 15, 0, 8, 92, 97), slice(500, 15, 1, 0, 95, 40)});
  assert(encoderBound.lostEncoder == 14 && encoderBound.lostGpu == 1);
  assert(classifyFrameLoss(encoderBound) == PerfCause::EncoderOverloaded);
  // A zero-copy hardware encoder with its encode engine idle is waiting on the
  // GPU, even when the once-a-second 3D average dips below saturation
  // (measured in BeamNG: 76-89 % 3D, 3-5 % NVENC). Without encode-engine counters it stays the encoder.
  const auto texture = [](FrameSlice s) { s.texturePath = true; return s; };
  WindowTotals textureBursts = totals({texture(slice(0, 15, 0, 6, 86, 4)), texture(slice(250, 15, 0, 0, 80, 4)),
                                       texture(slice(500, 15, 0, 9, 30, 4))});
  assert(textureBursts.lostGpu == 15 && textureBursts.lostEncoder == 0);
  assert(classifyFrameLoss(textureBursts) == PerfCause::GpuStarved);
  assert(classifyFrameLoss(totals({texture(slice(0, 300, 0, 120, 30, 95))})) == PerfCause::EncoderOverloaded);
  assert(classifyFrameLoss(totals({texture(slice(0, 300, 0, 120, 30))})) == PerfCause::EncoderOverloaded);

  assert(perfCauseHint(PerfCause::GpuStarved, false).find("Recording priority") != std::string::npos);
  assert(perfCauseHint(PerfCause::GpuStarved, true).find("Recording priority") == std::string::npos);
  assert(perfCauseHint(PerfCause::Ok, false).empty());

  // Clip lag: segments are relative to the clip start, clipped to it, merged
  // across gaps up to one second and split beyond that.
  std::deque<FrameSlice> slices;
  for (uint64_t ms = 0; ms < 20000; ms += 250)
    slices.push_back(slice(ms, 15, 0, 0, 50, 5));
  const auto at = [&](uint64_t ms) -> FrameSlice& { return slices[ms / 250]; };
  at(1000) = slice(1000, 15, 5, 0, 50, 5);   // before the clip window
  at(5000) = slice(5000, 15, 6, 0, 99, 2);   // render lag, GPU pinned
  at(5500) = slice(5500, 15, 0, 9, 99, 2);   // 250 ms gap: same segment
  at(8000) = slice(8000, 15, 0, 3, 60, 96);  // > 1 s later, encoder saturated
  at(19750) = slice(19750, 15, 2, 0, 30, 5); // straddles the clip end

  ClipLag lag = clipLagFromSlices(slices, 2000 * 1000, 19900 * 1000);
  assert(lag.lagged == 8);
  assert(lag.stalled == 12);
  assert(lag.segments.size() == 3);
  assert(near(lag.segments[0].start, 3.0) && near(lag.segments[0].end, 3.75));
  assert(lag.segments[0].lagged == 6 && lag.segments[0].stalled == 9);
  assert(lag.segments[0].cause == PerfCause::GpuStarved);
  assert(near(lag.segments[1].start, 6.0) && lag.segments[1].cause == PerfCause::EncoderOverloaded);
  assert(near(lag.segments[2].start, 17.75) && near(lag.segments[2].end, 17.9));
  assert(lag.segments[2].cause == PerfCause::RenderStall);
  assert(lag.cause == PerfCause::GpuStarved); // most lost frames
  assert(clipLagFromSlices(slices, 10000 * 1000, 12000 * 1000).segments.empty());
  assert(clipLagFromSlices(slices, 5000, 5000).frames == 0);

  // GPU Engine counter instance names (Task Manager/PDH format).
  GpuEngineInstance instance;
  assert(parseGpuEngineInstance("pid_36176_luid_0x00000000_0x0000F152_phys_0_eng_0_engtype_3D", instance));
  assert(instance.pid == 36176 && instance.luid == 0xF152 && instance.engine == 0 && instance.type == "3d");
  assert(parseGpuEngineInstance("pid_4_luid_0x00000001_0x0000A000_phys_0_eng_14_engtype_Compute_0", instance));
  assert(instance.luid == ((1ull << 32) | 0xA000) && instance.engine == 14 && instance.type == "compute_0");
  assert(parseGpuEngineInstance("pid_30952_luid_0x00000000_0x0000f152_phys_0_eng_6_engtype_videoencode", instance));
  assert(instance.type == "videoencode");
  assert(!parseGpuEngineInstance("pid_x_luid_0x0_0x0_phys_0_eng_0_engtype_3D", instance));
  assert(!parseGpuEngineInstance("pid_1_luid_0x0_0x0_phys_0_eng_0_engtype_", instance));

  // Engine utilization sums processes per engine, reports the busiest engine
  // per type, ignores other adapters and attributes 3D time to processes.
  const uint64_t luid = 0xF152;
  std::vector<GpuEngineUsage> usage = {
      {100, luid, 0, 0, "3d", 92.0},          // game
      {200, luid, 0, 0, "3d", 1.5},           // core (self)
      {300, luid, 0, 0, "3d", 3.0},           // other app
      {200, luid, 0, 6, "videoencode", 4.0},  // NVENC engine 0
      {200, luid, 0, 7, "videoencode", 3.0},  // NVENC engine 1
      {100, 0x9999, 0, 0, "3d", 80.0},        // other adapter
  };
  GpuEngineSample sample = aggregateGpuEngines(usage, luid, {100}, 200);
  assert(sample.available);
  assert(near(sample.engine3d, 96.5));
  assert(near(sample.videoEncode, 4.0));
  assert(near(sample.target3d, 92.0));
  assert(near(sample.self3d, 1.5) && near(sample.selfEncode, 4.0));
  assert(sample.top3dPid == 100 && near(sample.top3d, 92.0));
  usage.push_back({400, luid, 0, 0, "3d", 30.0});
  assert(near(aggregateGpuEngines(usage, luid, {100}, 200).engine3d, 100.0)); // capped

  std::puts("perf analysis tests passed");
  return 0;
}
