// GPU drawing for VideoPipeline: scene layers to an NV12 encoder surface, plus
// the tiny readbacks behind capture health checks. Render thread only.
//
// Nothing here waits for the GPU. Work is submitted and tracked with a fence;
// the pipeline skips a frame while too many are unfinished.
#pragma once

#include "capture/video_source.h"
#include "capture_geometry.h"
#include "compositor/scene.h"
#include "gpu/device.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace shard {

struct DrawLayer {
  SourceFrame frame;
  LayerCrop crop;   // source pixels; smaller than the frame
  CaptureRect rect; // canvas units
};

// NV12 surface owned by the encoder.
struct RenderTarget {
  void* texture = nullptr; // Windows: ID3D11Texture2D*, Linux: gpu::Nv12Target*
  uint32_t slice = 0;
  uint32_t width = 0;
  uint32_t height = 0;
};

class Compositor {
public:
  static constexpr uint32_t kProbeWidth = 64;
  static constexpr uint32_t kProbeHeight = 36;
  static constexpr int kProbeSlots = 3;

  static std::unique_ptr<Compositor> create(gpu::Device& device, std::string& error);
  virtual ~Compositor() = default;

  // Draw layers bottom to top over black. A null target with keepCanvas only
  // prepares the canvas for probeCanvas(). keepCanvas forbids the shortcut
  // that converts a single full-canvas layer straight to NV12.
  virtual bool compose(const DrawLayer* layers, size_t count, CaptureSize canvas, CaptureSize output,
                       const RenderTarget* target, bool keepCanvas) = 0;
  // The encoder's surfaces are about to be freed: drop cached views of them.
  virtual void forgetTargets() = 0;
  // Submit this frame's commands to the GPU and count it as in flight.
  virtual void submit() = 0;
  virtual unsigned framesInFlight() = 0;

  // Queue a kProbeWidth x kProbeHeight copy of a source or of the last canvas
  // into `slot`, replacing what was there.
  virtual bool probeSource(int slot, const SourceFrame& frame) = 0;
  virtual bool probeCanvas(int slot) = 0;
  // Calls `read` with RGBA8 pixels when the queued copy has finished; false
  // when nothing is queued or the GPU is not done yet.
  using ProbeReader = std::function<void(const uint8_t* rgba, uint32_t stride)>;
  virtual bool readProbe(int slot, const ProbeReader& read) = 0;
};

} // namespace shard
