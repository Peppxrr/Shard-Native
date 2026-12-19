#pragma once

#include "app.h"
#include "config.h"
#include "encode/encode_hub.h"
#include "gpu_engines.h"
#include "lag_source.h"
#include "perf_analysis.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace shard {

class SourceManager;

// Samples the pipeline's frame accounting four times per second and GPU engine utilization once per second, classifies
// the cause of lost frames, emits `perf.stats`, writes `[perf]` diagnostics,
// and keeps a bounded history so saved clips can carry their lag markers.
class PerfMonitor final : public LagSource {
public:
  PerfMonitor(App& app, Config& config, Events& events, SourceManager& sources, EncodeHub& hub);
  ~PerfMonitor() override;
  PerfMonitor(const PerfMonitor&) = delete;
  PerfMonitor& operator=(const PerfMonitor&) = delete;

  void start();
  void stop();

  void setLaunchMode(std::string mode);
  // Which outputs use the shared encode session right now. Set before start().
  void setOutputs(std::function<bool()> replayActive, std::function<bool()> recordingActive);

  nlohmann::json lagJson(int64_t startUs, int64_t endUs) const override;
  nlohmann::json stateJson() const;

  static uint64_t nowUs();

private:
  void run();
  void sessionStarted(const EncoderPath& path);
  FrameCounters readCounters() const;
  nlohmann::json sessionJsonLocked() const;
  std::vector<uint32_t> targetPids() const;
  void logSessionLocked(const char* reason);

  App& app_;
  Config& config_;
  Events& events_;
  SourceManager& sources_;
  EncodeHub& hub_;
  std::function<bool()> replayActive_;
  std::function<bool()> recordingActive_;

  std::thread thread_;
  std::mutex wakeMutex_;
  std::condition_variable wake_;
  bool running_ = false;
  // Opened by start(); afterwards used only by the sampler thread.
  GpuEngineMonitor gpu_;

  // Fixed for the process lifetime.
  bool elevated_ = false;
  std::optional<bool> hags_;

  mutable std::mutex mutex_;
  std::deque<FrameSlice> slices_;
  nlohmann::json latest_ = nullptr;
  std::string launchMode_ = "normal";
  std::optional<EncoderPath> path_; // of the last encode session
  bool gpuCountersAvailable_ = false;
  std::string gpuCountersError_;
  std::atomic<bool> texturePath_{false};
  PerfCause cause_ = PerfCause::Ok;
  uint64_t causeSinceUs_ = 0;
  uint64_t warmupUntilUs_ = 0;
};

} // namespace shard
