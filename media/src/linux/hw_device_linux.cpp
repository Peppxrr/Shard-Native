// VAAPI decoding. Decoded surfaces leave as DMA-BUFs, which EGL imports as
// textures without a copy.
#include "hw_device.h"

extern "C" {
#include <libavutil/hwcontext_drm.h>
}

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace shard::media::hw {

namespace fs = std::filesystem;

namespace {

std::string vendorName(const fs::path& node)
{
  std::ifstream file("/sys/class/drm/" + node.filename().string() + "/device/vendor");
  std::string id;
  file >> id;
  if (id == "0x10de")
    return "nvidia";
  if (id == "0x1002" || id == "0x1022")
    return "amd";
  if (id == "0x8086")
    return "intel";
  return "";
}

ff::BufferRef openNode(const std::string& node, std::string& error)
{
  AVBufferRef* raw = nullptr;
  const int result =
      av_hwdevice_ctx_create(&raw, AV_HWDEVICE_TYPE_VAAPI, node.empty() ? nullptr : node.c_str(), nullptr, 0);
  if (result < 0) {
    error = "Hardware decoding is not available: " + ff::errorText(result);
    return {};
  }
  return ff::BufferRef(raw);
}

} // namespace

std::vector<Adapter> adapters()
{
  std::vector<Adapter> result;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator("/dev/dri", ec)) {
    const std::string name = entry.path().filename().string();
    if (name.rfind("renderD", 0) != 0)
      continue;
    result.push_back({vendorName(entry.path()), entry.path().string(), std::atoll(name.c_str() + 7)});
  }
  std::sort(result.begin(), result.end(), [](const Adapter& a, const Adapter& b) { return a.id < b.id; });
  return result;
}

ff::BufferRef wrapDevice(const GpuContext& gpu, std::string& error)
{
  if (!gpu.eglDisplay) {
    error = "No GPU device";
    return {};
  }
  // libva opens its own connection to the GPU. Surfaces cross over as
  // DMA-BUFs, so the decoder does not need the renderer's context.
  return openNode("", error);
}

ff::BufferRef createDevice(const Adapter& adapter, std::string& error)
{
  return openNode("/dev/dri/renderD" + std::to_string(adapter.id), error);
}

AVPixelFormat pixelFormat(const ff::BufferRef&) { return AV_PIX_FMT_VAAPI; }
const char* deviceName(const ff::BufferRef&) { return "vaapi"; }

void preparePool(AVHWFramesContext*, bool) {}

bool exportFrame(const std::shared_ptr<AVFrame>& frame, VideoFrame& out)
{
  if (frame->format != AV_PIX_FMT_VAAPI || !frame->hw_frames_ctx)
    return false;
  const auto* pool = reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data);
  if (pool->sw_format != AV_PIX_FMT_NV12 && pool->sw_format != AV_PIX_FMT_P010)
    return false;
  ff::FramePtr mapped = ff::makeFrame();
  mapped->format = AV_PIX_FMT_DRM_PRIME;
  if (av_hwframe_map(mapped.get(), frame.get(), AV_HWFRAME_MAP_READ) < 0)
    return false;
  const auto* drm = reinterpret_cast<const AVDRMFrameDescriptor*>(mapped->data[0]);
  // Drivers describe NV12 either as one layer with two planes or as two
  // single-plane layers (R8 + GR88). Flatten both to a plane list.
  int planes = 0;
  for (int layer = 0; layer < drm->nb_layers; layer++) {
    for (int plane = 0; plane < drm->layers[layer].nb_planes && planes < 2; plane++, planes++) {
      const AVDRMPlaneDescriptor& source = drm->layers[layer].planes[plane];
      out.dmabufFd[planes] = drm->objects[source.object_index].fd;
      out.dmabufOffset[planes] = static_cast<uint32_t>(source.offset);
      out.dmabufPitch[planes] = static_cast<uint32_t>(source.pitch);
    }
  }
  if (planes != 2)
    return false;
  out.dmabufModifier = drm->objects[0].format_modifier;
  out.format = pool->sw_format == AV_PIX_FMT_P010 ? FrameFormat::P010 : FrameFormat::Nv12;
  struct Keep {
    std::shared_ptr<AVFrame> surface;
    ff::FramePtr mapping; // owns the file descriptors
  };
  out.hold = std::make_shared<Keep>(Keep{frame, std::move(mapped)});
  return true;
}

} // namespace shard::media::hw
