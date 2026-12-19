// The render thread: composes the scene once per output frame and hands the
// result to the encoder.
//
// Output frames sit on a fixed grid of 1/fps on the media clock. A frame that
// cannot be made in time is skipped before any GPU work is spent on it, so a
// saturated GPU never builds up a backlog (docs/DECISIONS.md D4).
#pragma once

#include "capture_geometry.h"
#include "compositor/compositor.h"
#include "compositor/scene.h"
#include "gpu/device.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace shard {

class FramePacer;

// Where composed frames go. Called on the render thread; must not block.
class FrameConsumer {
public:
  virtual ~FrameConsumer() = default;
  // A free NV12 surface, or false when the encoder still holds all of them.
  virtual bool acquireSurface(RenderTarget& target) = 0;
  // The surface is drawn but not flushed: add GPU work that belongs to it.
  virtual void surfaceDrawn() {}
  // The surface from the last acquireSurface() now holds output frame `tick`.
  virtual void submitSurface(int64_t tick) = 0;
};

// Samples frames for health checks. Called on the render thread.
class FrameObserver {
public:
  virtual ~FrameObserver() = default;
  // True when onFrame() wants this frame; composition then keeps its canvas.
  virtual bool due(int64_t nowUs) = 0;
  virtual void onFrame(Compositor& compositor, int64_t nowUs) = 0;
};

class VideoPipeline {
public:
  struct Format {
    CaptureSize canvas; // layer coordinates
    CaptureSize output; // encoded size
    int fps = 60;
    bool operator==(const Format&) const = default;
  };

  // Monotonic since start(). Every tick is exactly one of: composed, lagged,
  // gpuBlocked or stalled.
  struct Counters {
    uint64_t ticks = 0;
    uint64_t lagged = 0;     // the render thread woke up too late
    uint64_t gpuBlocked = 0; // the GPU had not finished earlier frames
    uint64_t stalled = 0;    // the encoder held every surface
    uint64_t composed = 0;
    double frameTimeMs = 0; // CPU time of one composition, smoothed
  };

  VideoPipeline() = default;
  ~VideoPipeline();
  VideoPipeline(const VideoPipeline&) = delete;
  VideoPipeline& operator=(const VideoPipeline&) = delete;

  bool start(gpu::Device& device, const Format& format, std::string& error);
  void stop();
  bool running() const { return thread_.joinable(); }

  // No consumer may be attached while the format changes.
  void setFormat(const Format& format);
  Format format() const;

  Scene& scene() { return scene_; }

  // Returns once the render thread has stopped using the previous consumer.
  void setConsumer(FrameConsumer* consumer);
  void setObserver(FrameObserver* observer);

  bool encoding() const { return encoding_.load(); }
  Counters counters() const;
  // The GPU device was reset or removed; nothing is composed until restart.
  bool deviceLost() const { return deviceLost_.load(); }

private:
  void run();
  // `fps` is the grid `tick` belongs to, 0 while idle.
  void renderFrame(int64_t tick, int fps, int64_t nowUs);

  Scene scene_;
  gpu::Device* device_ = nullptr;
  std::unique_ptr<Compositor> compositor_;
  std::thread thread_;

  // Held while a frame renders, so switching consumer, observer or format
  // waits for that frame. Taken before mutex_.
  std::mutex frameMutex_;
  FrameConsumer* consumer_ = nullptr;
  FrameObserver* observer_ = nullptr;

  mutable std::mutex mutex_;
  Format format_;
  Counters counters_;
  bool stop_ = false;
  FramePacer* pacer_ = nullptr; // lives on the render thread's stack

  std::atomic<bool> encoding_{false};
  std::atomic<bool> deviceLost_{false};

  std::vector<Scene::Layer> layers_;  // render thread scratch
  std::vector<DrawLayer> drawLayers_; // render thread scratch
};

} // namespace shard
