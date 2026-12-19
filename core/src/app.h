// The video side of the core: the GPU device, the capture scene and the render
// thread that composes it.
#pragma once

#include "compositor/video_pipeline.h"
#include "config.h"
#include "events.h"
#include "gpu/device.h"
#include "platform/platform.h"
#include "system_info.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace shard {

class App {
public:
  App(Config& config, Events& events);
  ~App();

  App(const App&) = delete;
  App& operator=(const App&) = delete;

  // Create the GPU device and start composing. False with lastError().
  bool init();
  void shutdown();

  // Set the canvas to the captured size, or to the configured monitor without
  // one, and the output to what the quality preset makes of it. Recreates a
  // lost GPU device. No encoder may be running, and no source may exist when the
  // device is lost.
  bool resetVideo(uint32_t captureWidth = 0, uint32_t captureHeight = 0);

  const std::string& lastError() const { return lastError_; }

  uint32_t baseWidth() const { return baseWidth_.load(); }
  uint32_t baseHeight() const { return baseHeight_.load(); }
  std::vector<MonitorInfo> monitors() const;

  // The adapter everything runs on; only changes when a lost device is
  // recreated.
  GraphicsAdapterInfo graphicsAdapter() const;
  gpu::Device* device() const { return device_.get(); }
  gpu::PriorityResult gpuPriority() const { return gpuPriority_.load(); }
  bool graphicsLost() const { return !pipeline_.running() || pipeline_.deviceLost(); }

  VideoPipeline& pipeline() { return pipeline_; }
  const VideoPipeline& pipeline() const { return pipeline_; }
  Scene& scene() { return pipeline_.scene(); }

  struct VideoInfo {
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    uint32_t fpsNum = 60;
    uint32_t fpsDen = 1;
  };
  bool videoInfo(VideoInfo& out) const;
  // An encoder is taking frames.
  bool videoActive() const { return pipeline_.encoding(); }

private:
  bool createDevice();

  Config& config_;
  Events& events_;
  std::string lastError_;
  std::atomic<uint32_t> baseWidth_{1920};
  std::atomic<uint32_t> baseHeight_{1080};
  mutable std::mutex adapterMutex_;
  GraphicsAdapterInfo adapter_;
  std::atomic<gpu::PriorityResult> gpuPriority_{gpu::PriorityResult::Unknown};
  std::unique_ptr<gpu::Device> device_;
  VideoPipeline pipeline_; // stops before the device goes
};

} // namespace shard
