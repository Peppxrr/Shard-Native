// Tries the Linux side of the core on the real desktop, one part at a time, and
// prints what works. For a machine on which Shard does not record, so the part
// at fault shows without the rest of the app. Not run by CTest.
//
//   shard_linux_probe [--out DIR] [gpu] [windows] [desktop] [game EXE]
//
// EXE is the lowercase file name of a program, "vkcube" or "eldenring.exe".
// Without a part named: gpu, windows and desktop. "gpu" and "desktop" write
// short MP4 files to DIR (default: the current directory).
#include "capture/capture_targets.h"
#include "capture/hook_source.h"
#include "capture/window_source.h"
#include "compositor/video_pipeline.h"
#include "encode/video_encoder.h"
#include "gpu/linux/egl_device.h"
#include "log.h"
#include "media/clock.h"
#include "platform/linux/process_list.h"
#include "platform/platform.h"
#include "platform/window_system.h"
#include "record/mp4_writer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace shard;

namespace {

int failures = 0;

void result(bool ok, const std::string& what)
{
  std::printf("%s  %s\n", ok ? "  OK" : "FAIL", what.c_str());
  std::fflush(stdout);
  failures += !ok;
}

void wait(int milliseconds) { std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds)); }

// Red, green, blue and white quarters, so swapped colors, a mirrored or an
// upside-down picture show at a glance.
class Quarters final : public VideoSource {
public:
  static constexpr uint32_t kWidth = 1280, kHeight = 720;

  explicit Quarters(gpu::EglDevice& device) : device_(device)
  {
    gpu::EglDevice::Use use(device_);
    const uint8_t colors[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}};
    std::vector<uint8_t> pixels(size_t{kWidth} * kHeight * 4);
    for (uint32_t y = 0; y < kHeight; y++)
      for (uint32_t x = 0; x < kWidth; x++)
        std::memcpy(&pixels[(size_t{y} * kWidth + x) * 4], colors[(y >= kHeight / 2) * 2 + (x >= kWidth / 2)], 4);
    texture_ = device_.gl().texture(GL_RGBA8, kWidth, kHeight);
    device_.gl().BindTexture(GL_TEXTURE_2D, texture_);
    device_.gl().TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kWidth, kHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    device_.gl().BindTexture(GL_TEXTURE_2D, 0);
  }
  ~Quarters() override
  {
    gpu::EglDevice::Use use(device_);
    device_.gl().DeleteTextures(1, &texture_);
  }

  CaptureSize size() const override { return {kWidth, kHeight}; }
  void renderTick(int64_t) override {}
  bool acquire(SourceFrame& frame) override
  {
    frame = {};
    frame.texture = gpu::textureView(texture_);
    frame.width = kWidth;
    frame.height = kHeight;
    frame.serial = 1;
    frame.captureUs = mediaNowUs();
    return texture_ != 0;
  }
  void releaseGpu() override {}

private:
  gpu::EglDevice& device_;
  GLuint texture_ = 0;
};

// Encodes whatever the pipeline shows and saves it.
void record(gpu::Device& device, VideoPipeline& pipeline, const EncoderCatalogEntry& entry, const std::string& path)
{
  const auto format = pipeline.format();
  VideoEncodeSettings settings;
  settings.width = static_cast<int>(format.output.width);
  settings.height = static_cast<int>(format.output.height);
  settings.fps = format.fps;
  std::string error;
  auto encoder = VideoEncoder::open(device, entry, settings, error);
  if (!encoder)
    return result(false, std::string(entry.id) + ": " + error);

  std::mutex mutex;
  std::vector<EncodedPacket> packets;
  std::string failure;
  const auto before = pipeline.counters();
  encoder->start(
      [&](const EncodedPacket& packet) {
        std::lock_guard<std::mutex> lock(mutex);
        packets.push_back(packet);
      },
      [&](const std::string& message) {
        std::lock_guard<std::mutex> lock(mutex);
        failure = message;
      });
  pipeline.setConsumer(encoder.get());
  wait(3000);
  pipeline.setConsumer(nullptr);
  const auto after = pipeline.counters();
  wait(200);
  encoder->stop();

  MediaFormat media;
  media.video = encoder->stream();
  if (failure.empty() && packets.empty())
    failure = "no packets";
  if (failure.empty()) {
    const auto writer = Mp4Writer::create();
    if (writer->open(path, media, Mp4Writer::Mode::Clip, packets.front().dtsUs, failure)) {
      for (const auto& packet : packets)
        if (!writer->write(packet, failure))
          break;
      std::string closing;
      if (!writer->finish(closing) && failure.empty())
        failure = closing;
    }
  }
  if (!failure.empty())
    return result(false, std::string(entry.id) + ": " + failure);
  char text[256];
  std::snprintf(text, sizeof(text), "%s: %zu frames, %s, skipped: %llu late, %llu GPU busy, %llu encoder busy; %s", entry.id,
                packets.size(), encoder->zeroCopy() ? "on the GPU" : "through system memory",
                static_cast<unsigned long long>(after.lagged - before.lagged),
                static_cast<unsigned long long>(after.gpuBlocked - before.gpuBlocked),
                static_cast<unsigned long long>(after.stalled - before.stalled), path.c_str());
  // Three seconds at 60 fps, less what a slow start may cost.
  result(packets.size() > 120, text);
}

const EncoderCatalogEntry* firstEncoder(gpu::Device& device)
{
  for (const char* id : {"ffmpeg_vaapi_tex", "obs_x264"}) {
    const auto* entry = findEncoder(id);
    std::string reason;
    if (entry && VideoEncoder::probe(&device, *entry, reason))
      return entry;
  }
  return nullptr;
}

void probeEncoders(gpu::Device& device, const std::string& out)
{
  std::printf("\n== Encoders: each file shows red, green / blue, white\n");
  VideoPipeline pipeline;
  std::string error;
  const CaptureSize size{Quarters::kWidth, Quarters::kHeight};
  if (!pipeline.start(device, {size, size, 60}, error))
    return result(false, "compositor: " + error);
  result(true, "compositor");
  pipeline.scene().add(std::make_shared<Quarters>(gpu::egl(device)));
  for (const auto& entry : encoderCatalog()) {
    const std::string vendor = entry.vendor;
    if (vendor != "cpu" && vendor != "vaapi" && vendor != "nvidia")
      continue;
    std::string reason;
    if (!VideoEncoder::probe(&device, entry, reason)) {
      std::printf("   -  %s: not available%s%s\n", entry.id, reason.empty() ? "" : ": ", reason.c_str());
      continue;
    }
    record(device, pipeline, entry, out + "/shard-probe-" + entry.id + ".mp4");
  }
  pipeline.scene().clear();
  pipeline.stop();
}

void probeWindows()
{
  std::printf("\n== Monitors and windows\n");
  const auto monitors = platform::listMonitors();
  for (const auto& monitor : monitors)
    std::printf("      monitor %d: %s, %s, %ux%u%s\n", monitor.index, monitor.id.c_str(), monitor.name.c_str(),
                monitor.width, monitor.height, monitor.primary ? ", primary" : "");
  result(!monitors.empty(), "monitors");
  if (!platform::windowInfoAvailable()) {
    std::printf("   -  this desktop gives no window list (expected outside KDE Plasma)\n");
    return;
  }
  const auto windows = platform::listWindows();
  for (const auto& window : windows)
    std::printf("      pid %-7u %5dx%-5d at %d,%d%s%s  %s  \"%s\"\n", window.pid, window.width, window.height, window.x,
                window.y, window.fullscreen ? " fullscreen" : "", window.minimized ? " minimized" : "",
                window.cls.c_str(), window.title.c_str());
  result(!windows.empty(), "window list of KWin");
}

// Shows `source` for a while and records it once it has a picture.
void probeSource(gpu::Device& device, const std::shared_ptr<VideoSource>& source, const std::string& name,
                 const std::function<std::string()>& reason, int patienceMs, const std::string& path)
{
  VideoPipeline pipeline;
  std::string error;
  if (!pipeline.start(device, {{1920, 1080}, {1920, 1080}, 60}, error))
    return result(false, "compositor: " + error);
  const auto layer = pipeline.scene().add(source);
  pipeline.scene().setVisible(layer, true);
  std::string said;
  for (int waited = 0; waited < patienceMs && !source->size().valid(); waited += 100) {
    if (const std::string now = reason(); now != said) {
      std::printf("      %s: %s\n", name.c_str(), now.empty() ? "waiting for the first picture" : now.c_str());
      std::fflush(stdout);
      said = now;
    }
    wait(100);
  }
  const auto size = source->size();
  if (!size.valid()) {
    result(false, name + ": no picture" + (said.empty() ? "" : ", " + said));
  } else {
    result(true, name + ": " + std::to_string(size.width) + "x" + std::to_string(size.height));
    if (const auto* encoder = firstEncoder(device))
      record(device, pipeline, *encoder, path);
    else
      result(false, "no encoder works");
  }
  pipeline.scene().remove(layer);
  pipeline.stop();
}

} // namespace

int main(int argc, char** argv)
{
  std::set<std::string> parts;
  std::string out = ".", game;
  for (int i = 1; i < argc; i++) {
    const std::string argument = argv[i];
    if (argument == "--out" && i + 1 < argc)
      out = argv[++i];
    else if (argument == "game" && i + 1 < argc)
      game = argv[++i];
    else if (argument == "gpu" || argument == "windows" || argument == "desktop")
      parts.insert(argument);
    else
      return std::fprintf(stderr, "usage: shard_linux_probe [--out DIR] [gpu] [windows] [desktop] [game EXE]\n"), 2;
  }
  if (parts.empty() && game.empty())
    parts = {"gpu", "windows", "desktop"};

  // Line by line into a pipe as well: the output also says what to do next.
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  logStart();
  capture::setStateDirectory(out);
  platform::startWindowSystem();
  wait(1500); // KWin answers a moment after its script was loaded
  if (parts.count("windows"))
    probeWindows();

  std::printf("\n== GPU\n");
  std::string error;
  const auto device = gpu::Device::create(platform::selectGraphicsAdapter(), error);
  result(device != nullptr, device ? device->adapter().name + ", " + gpu::egl(*device).renderNode() : "GPU: " + error);
  if (device) {
    if (parts.count("gpu"))
      probeEncoders(*device, out);
    if (parts.count("desktop")) {
      std::printf("\n== Desktop: choose the monitor in the dialog, then move a window about\n");
      const std::shared_ptr<WindowSource> source = WindowSource::create(*device);
      source->captureDisplay(capture::displayForTarget(false, 0, 0));
      source->setVisible(true);
      probeSource(*device, source, "desktop", [&] { return source->unavailableReason(); }, 60000,
                  out + "/shard-probe-desktop.mp4");
    }
    if (!game.empty()) {
      std::printf("\n== Game: start %s now, with OBS_VKCAPTURE=1\n", game.c_str());
      std::fflush(stdout);
      CaptureSubject subject;
      subject.kind = CaptureSubject::Kind::Window;
      subject.exe = game;
      platform::ProcessList processes;
      for (int waited = 0; waited < 60000 && !subject.pid; waited += 500) {
        for (const auto& process : processes.take())
          if (process.exe == game)
            subject.pid = process.pid;
        wait(500);
      }
      const std::shared_ptr<HookSource> source = HookSource::create(*device, {});
      if (!source || !subject.pid) {
        result(false, "game: no process of that name");
      } else {
        source->setTarget(subject);
        probeSource(*device, source, "game", [&] { return source->unavailableReason(subject.pid); }, 20000,
                    out + "/shard-probe-game.mp4");
      }
    }
  }
  platform::stopWindowSystem();
  logStop();
  std::printf("\n%s\n", failures ? "Something does not work; see the FAIL lines." : "Everything that was tried works.");
  return failures ? 1 : 0;
}
