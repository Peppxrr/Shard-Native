#include "app.h"

#include "encode/encoders.h"
#include "log.h"

#include <algorithm>

namespace shard {

App::App(Config& config, Events& events) : config_(config), events_(events) {}

App::~App() { shutdown(); }

bool App::init() { return resetVideo(); }

void App::shutdown()
{
  pipeline_.stop();
  device_.reset();
}

bool App::createDevice()
{
  pipeline_.stop();
  device_.reset();
  const GraphicsAdapterInfo adapter = platform::selectGraphicsAdapter();
  {
    std::lock_guard<std::mutex> lock(adapterMutex_);
    adapter_ = adapter;
  }
  device_ = gpu::Device::create(adapter, lastError_);
  if (!device_) {
    logFormat("[gpu][error] %s", lastError_.c_str());
    return false;
  }
  gpuPriority_.store(device_->gpuPriority());
  return true;
}

GraphicsAdapterInfo App::graphicsAdapter() const
{
  std::lock_guard<std::mutex> lock(adapterMutex_);
  return adapter_;
}

std::vector<MonitorInfo> App::monitors() const
{
  std::vector<MonitorInfo> result = platform::listMonitors();
  if (result.empty())
    result.push_back(MonitorInfo{0, "", "Display 1", baseWidth(), baseHeight(), true});
  return result;
}

bool App::resetVideo(uint32_t captureWidth, uint32_t captureHeight)
{
  if ((!device_ || device_->lost()) && !createDevice())
    return false;

  uint32_t width = captureWidth, height = captureHeight;
  if (!width || !height) {
    // Match the canvas to the configured monitor, so desktop capture is not
    // rescaled on systems with several resolutions.
    const auto displays = monitors();
    auto selected = std::find_if(displays.begin(), displays.end(), [this](const MonitorInfo& display) {
      return display.index == config_.capture.monitor;
    });
    if (selected == displays.end())
      selected = std::find_if(displays.begin(), displays.end(), [](const MonitorInfo& display) { return display.primary; });
    width = selected != displays.end() && selected->width ? selected->width : 1920;
    height = selected != displays.end() && selected->height ? selected->height : 1080;
  }
  baseWidth_.store(width);
  baseHeight_.store(height);

  int outputWidth = 0, outputHeight = 0, fps = 0, bitrate = 0;
  EncoderManager(config_).effectiveVideoParams(static_cast<int>(width), static_cast<int>(height), outputWidth,
                                               outputHeight, fps, bitrate);
  VideoPipeline::Format format;
  format.canvas = {width, height};
  format.output = {static_cast<uint32_t>(outputWidth), static_cast<uint32_t>(outputHeight)};
  format.fps = std::max(1, fps);
  if (pipeline_.running()) {
    pipeline_.setFormat(format);
  } else if (!pipeline_.start(*device_, format, lastError_)) {
    logFormat("[video][error] %s", lastError_.c_str());
    return false;
  }
  logFormat("[video][info] canvas=%ux%u output=%ux%u fps=%d", width, height, format.output.width, format.output.height,
            format.fps);
  return true;
}

bool App::videoInfo(VideoInfo& out) const
{
  if (!pipeline_.running())
    return false;
  const auto format = pipeline_.format();
  out = {format.output.width, format.output.height, static_cast<uint32_t>(format.fps), 1};
  return true;
}

} // namespace shard
