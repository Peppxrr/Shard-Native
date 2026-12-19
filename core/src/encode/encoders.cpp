#include "encode/encoders.h"

#include "app.h"
#include "capture_geometry.h"
#include "encode/video_encoder.h"
#include "log.h"
#include "media/clock.h"
#include "system_info.h"

#include <algorithm>
#include <cstring>

namespace shard {

namespace {

// VA-API serves the Intel and AMD drivers.
bool vendorMatchesGpu(const char* vendor, const std::string& gpuVendor)
{
  if (std::strcmp(vendor, "vaapi") == 0)
    return gpuVendor == "intel" || gpuVendor == "amd";
  return gpuVendor == vendor;
}

// Widest picture every hardware H.264 encoder accepts. Larger ones (5120x1440
// ultrawide, 8K) need HEVC.
constexpr int kMaxHardwareH264 = 4096;

} // namespace

EncoderManager::EncoderManager(const Config& config, App* app) : config_(config), app_(app) {}

void EncoderManager::probe(Probe& probe) const
{
  const EncoderCatalogEntry* entry = findEncoder(probe.id);
  std::string reason;
  probe.ok = entry && (!app_ || VideoEncoder::probe(app_->device(), *entry, reason));
  // Without a reason there is no such GPU or FFmpeg lacks the encoder.
  probe.retry = !probe.ok && !reason.empty();
  probe.atUs = mediaNowUs();
  if (probe.retry)
    logFormat("[encoder][info] %s unavailable: %s", probe.id, reason.c_str());
}

bool EncoderManager::available(const char* id) const
{
  constexpr int64_t kRetryUs = 10'000'000;
  std::lock_guard<std::mutex> lock(probeMutex_);
  if (probes_.empty()) {
    const int64_t start = mediaNowUs();
    std::string list;
    for (const auto& entry : encoderCatalog()) {
      probe(probes_.emplace_back(Probe{entry.id}));
      if (probes_.back().ok)
        list += std::string(list.empty() ? "" : ",") + entry.id;
    }
    logFormat("[encoder][info] available=%s probe_ms=%lld", list.c_str(),
              static_cast<long long>((mediaNowUs() - start) / 1000));
  }
  const auto known = std::find_if(probes_.begin(), probes_.end(), [&](const Probe& probe) { return std::strcmp(probe.id, id) == 0; });
  if (known == probes_.end())
    return false;
  if (!known->ok && known->retry && mediaNowUs() - known->atUs >= kRetryUs) {
    probe(*known);
    if (known->ok)
      logFormat("[encoder][info] %s is available now", id);
  }
  return known->ok;
}

std::vector<VideoEncoderInfo> EncoderManager::availableVideoEncoders() const
{
  std::vector<VideoEncoderInfo> out;
  for (const auto& entry : encoderCatalog())
    if (available(entry.id))
      out.push_back({entry.id, entry.label, entry.codec, entry.vendor, entry.hardware});
  return out;
}

std::vector<std::string> EncoderManager::videoEncoderCandidates(const std::string& requested, int width,
                                                                int height) const
{
  std::vector<std::string> out;
  const auto append = [&](const char* id) {
    if (available(id) && std::find(out.begin(), out.end(), id) == out.end())
      out.emplace_back(id);
  };
  if (!requested.empty() && requested != "auto") {
    append(requested.c_str());
  } else {
    const std::string gpu = app_ ? gpuVendorName(app_->graphicsAdapter().vendorId) : std::string();
    // The GPU Shard composes on first: only its encoders take frames without a
    // copy through system memory. Then any other GPU, then the CPU.
    const auto appendHardware = [&](const char* codec) {
      for (const bool sameGpu : {true, false})
        for (const auto& entry : encoderCatalog())
          if (entry.hardware && std::strcmp(entry.codec, codec) == 0 && vendorMatchesGpu(entry.vendor, gpu) == sameGpu)
            append(entry.id);
    };
    if (width > kMaxHardwareH264 || height > kMaxHardwareH264)
      appendHardware("hevc");
    appendHardware("h264");
  }
  append("obs_x264");
  if (out.empty())
    out.emplace_back("obs_x264");
  return out;
}

std::string EncoderManager::resolveVideoEncoderId(const std::string& requested) const
{
  return videoEncoderCandidates(requested).front();
}

int EncoderManager::effectiveBitrateKbps() const
{
  const VideoSettings v = config_.read(&Config::video);
  if (v.preset == "low")
    return 4000;
  if (v.preset == "high")
    return 16000;
  if (v.preset == "custom" && v.bitrateKbps > 0)
    return v.bitrateKbps;
  return 8000; // medium (default)
}

void EncoderManager::effectiveVideoParams(int baseW, int baseH, int& width, int& height, int& fps,
                                          int& bitrateKbps) const
{
  const VideoSettings v = config_.read(&Config::video);
  const CaptureSize base{static_cast<uint32_t>(baseW), static_cast<uint32_t>(baseH)};
  CaptureSize output = base;
  fps = v.fps;
  bitrateKbps = effectiveBitrateKbps();
  if (v.preset == "low") {
    output = fitCaptureSize(base, {1280, 720});
    fps = std::min(fps, 30);
  } else if (v.preset == "custom" && v.width >= 16 && v.height >= 16) {
    output = fitCaptureSize(base, {static_cast<uint32_t>(v.width), static_cast<uint32_t>(v.height)});
  }
  // NV12 stores colour for 2x2 blocks.
  width = static_cast<int>(output.width & ~1u);
  height = static_cast<int>(output.height & ~1u);
}

} // namespace shard
