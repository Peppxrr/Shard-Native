#include "compositor/video_pipeline.h"

#include "compositor/frame_pacer.h"
#include "log.h"
#include "media/clock.h"

#include <algorithm>
#include <future>

namespace shard {

namespace {

// Composed frames the GPU may still be working on. One is normal at 60 fps,
// because a frame is submitted just before the next begins. Three unfinished
// ones mean the GPU is more than two frames behind, and adding work would only
// lengthen the queue.
constexpr unsigned kMaxGpuFrames = 3;

// Without an encoder only the capture health checks need frames.
constexpr int kIdleFps = 10;
// The media clock runs on while the PC sleeps. A gap this long is that, not
// frames the GPU had no time for.
constexpr int64_t kPauseUs = 10'000'000;

int64_t tickAt(int64_t us, int fps) { return us * fps / 1000000; }
int64_t tickTimeUs(int64_t tick, int fps) { return (tick * 1000000 + fps - 1) / fps; }

} // namespace

VideoPipeline::~VideoPipeline() { stop(); }

bool VideoPipeline::start(gpu::Device& device, const Format& format, std::string& error)
{
  stop();
  auto compositor = Compositor::create(device, error);
  if (!compositor)
    return false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    device_ = &device;
    compositor_ = std::move(compositor);
    format_ = format;
    counters_ = {};
    stop_ = false;
  }
  deviceLost_.store(false);
  scene_.setRenderThreadRunning(true);
  std::promise<void> started;
  auto ready = started.get_future();
  thread_ = std::thread([this, &started] {
    auto pacer = FramePacer::create();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pacer_ = pacer.get();
    }
    started.set_value();
    run();
    std::lock_guard<std::mutex> lock(mutex_);
    pacer_ = nullptr;
  });
  ready.wait();
  return true;
}

void VideoPipeline::stop()
{
  if (!thread_.joinable())
    return;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
    if (pacer_)
      pacer_->wake();
  }
  thread_.join();
  scene_.setRenderThreadRunning(false);
  compositor_.reset();
  device_ = nullptr;
}

void VideoPipeline::setFormat(const Format& format)
{
  std::lock_guard<std::mutex> frame(frameMutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  format_ = format;
}

VideoPipeline::Format VideoPipeline::format() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return format_;
}

void VideoPipeline::setConsumer(FrameConsumer* consumer)
{
  std::lock_guard<std::mutex> frame(frameMutex_);
  consumer_ = consumer;
  encoding_.store(consumer != nullptr);
  if (compositor_)
    compositor_->forgetTargets();
  std::lock_guard<std::mutex> lock(mutex_);
  if (pacer_)
    pacer_->wake(); // leave the idle cadence now
}

void VideoPipeline::setObserver(FrameObserver* observer)
{
  std::lock_guard<std::mutex> frame(frameMutex_);
  observer_ = observer;
}

VideoPipeline::Counters VideoPipeline::counters() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return counters_;
}

void VideoPipeline::run()
{
  FramePacer* pacer = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pacer = pacer_;
  }
  bool wasEncoding = false;
  int fps = 0;
  int64_t next = 0; // tick to render next
  for (;;) {
    int wantedFps = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stop_)
        break;
      wantedFps = format_.fps;
    }
    const bool encoding = encoding_.load();
    if (!encoding)
      wantedFps = kIdleFps;
    if (encoding != wasEncoding || wantedFps != fps) {
      // Another grid: start at its next tick rather than counting the switch
      // as missed frames.
      wasEncoding = encoding;
      fps = wantedFps;
      next = tickAt(mediaNowUs(), fps) + 1;
    }
    const int64_t due = tickTimeUs(next, fps);
    if (mediaNowUs() < due) {
      pacer->sleepUntil(due);
      if (mediaNowUs() < due)
        continue; // woken to stop or switch
    }
    const int64_t now = mediaNowUs();
    const int64_t current = tickAt(now, fps);
    const uint64_t missed = static_cast<uint64_t>(std::max<int64_t>(0, current - next));
    if (encoding && now - due > kPauseUs) {
      logFormat("[video][info] continuing after a pause of %lld s", static_cast<long long>((now - due) / 1000000));
    } else if (encoding) {
      std::lock_guard<std::mutex> lock(mutex_);
      counters_.ticks += missed;
      counters_.lagged += missed;
    }
    renderFrame(current, encoding ? fps : 0, now);
    next = current + 1;
  }
  layers_.clear();
  scene_.drainRemoved();
}

void VideoPipeline::renderFrame(int64_t tick, int fps, int64_t nowUs)
{
  std::unique_lock<std::mutex> frame(frameMutex_);
  Format format;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    format = format_;
  }
  // A session may have started, or the frame rate changed, after the tick was
  // chosen. One of another grid is hours away from the next frame's and would
  // ruin the file, so this frame is not encoded.
  FrameConsumer* const consumer = fps == format.fps ? consumer_ : nullptr;
  const auto count = [this](uint64_t Counters::*counter) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++counters_.ticks;
    ++(counters_.*counter);
  };
  const auto finish = [&] {
    // Sources may be destroyed once drained, so drop our references first.
    layers_.clear();
    drawLayers_.clear();
    frame.unlock();
    scene_.drainRemoved();
  };
  if (device_->lost()) {
    if (!deviceLost_.exchange(true))
      logLine("[video][error] graphics device lost; waiting for the pipeline to restart");
    finish();
    return;
  }

  scene_.snapshot(layers_);
  for (const auto& layer : layers_)
    layer.source->renderTick(nowUs);

  const bool observe = observer_ && observer_->due(nowUs);
  if (!consumer && !observe) {
    finish();
    return;
  }
  if (compositor_->framesInFlight() >= kMaxGpuFrames) {
    if (consumer)
      count(&Counters::gpuBlocked);
    finish();
    return;
  }
  RenderTarget target;
  const bool encode = consumer && consumer->acquireSurface(target);
  if (consumer && !encode) {
    count(&Counters::stalled);
    if (!observe) {
      finish();
      return;
    }
  }

  const int64_t startUs = mediaNowUs();
  for (const auto& layer : layers_) {
    if (!layer.state.visible || !layer.state.rendered)
      continue;
    DrawLayer draw;
    if (!layer.source->acquire(draw.frame) || !draw.frame.texture || !draw.frame.width || !draw.frame.height)
      continue;
    // A crop computed for an earlier frame size can exceed this one.
    if (layer.state.crop.left + layer.state.crop.right < draw.frame.width &&
        layer.state.crop.top + layer.state.crop.bottom < draw.frame.height)
      draw.crop = layer.state.crop;
    draw.rect = layer.state.rect;
    if (draw.rect.width <= 0 || draw.rect.height <= 0)
      draw.rect = captureFitRect(draw.frame.width - draw.crop.left - draw.crop.right,
                                 draw.frame.height - draw.crop.top - draw.crop.bottom,
                                 static_cast<float>(format.canvas.width), static_cast<float>(format.canvas.height));
    drawLayers_.push_back(draw);
  }
  const bool composed = compositor_->compose(drawLayers_.data(), drawLayers_.size(), format.canvas, format.output,
                                             encode ? &target : nullptr, observe);
  if (encode && composed)
    consumer->surfaceDrawn();
  if (observe)
    observer_->onFrame(*compositor_, nowUs);
  compositor_->submit();
  if (encode && composed)
    consumer->submitSurface(tick);
  if (encode) {
    const double ms = static_cast<double>(mediaNowUs() - startUs) / 1000.0;
    std::lock_guard<std::mutex> lock(mutex_);
    ++counters_.ticks;
    ++(composed ? counters_.composed : counters_.stalled);
    counters_.frameTimeMs = counters_.frameTimeMs > 0 ? counters_.frameTimeMs * 0.95 + ms * 0.05 : ms;
  }
  finish();
}

} // namespace shard
