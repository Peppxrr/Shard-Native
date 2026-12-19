// Hardware decoding devices: D3D11VA on Windows, VAAPI on Linux. Implemented
// in windows/ and linux/.
#pragma once

#include "ff.h"

#include "shard/media/player.h"

#include <cstdint>
#include <string>
#include <vector>

namespace shard::media::hw {

struct Adapter {
  std::string vendor; // "nvidia" | "amd" | "intel" | ""
  std::string name;
  int64_t id = 0; // Windows: LUID. Linux: render node number
};

// GPUs in system order, so the first one drives the main display. Software
// adapters are left out.
std::vector<Adapter> adapters();

// A decoding device on the renderer's own GPU device. Empty with `error` when
// it cannot decode video (WARP, or no device given).
ff::BufferRef wrapDevice(const GpuContext& gpu, std::string& error);

// A decoding device of its own on `adapter`.
ff::BufferRef createDevice(const Adapter& adapter, std::string& error);

// Pixel format of decoded frames on `device`.
AVPixelFormat pixelFormat(const ff::BufferRef& device);
const char* deviceName(const ff::BufferRef& device); // "d3d11va" | "vaapi"

// Adjusts a decoder frame pool before it is initialised. `sampled`: the frames
// are drawn by the renderer directly.
void preparePool(AVHWFramesContext* pool, bool sampled);

// Fills the GPU part of `out` from a decoded hardware frame and stores what
// must stay alive in out.hold. False when the frame cannot be shared.
bool exportFrame(const std::shared_ptr<AVFrame>& frame, VideoFrame& out);

} // namespace shard::media::hw
