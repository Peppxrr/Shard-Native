// The D3D11 device behind gpu::Device on Windows.
#pragma once

#include "gpu/device.h"

#include <d3d11_4.h>

namespace shard::gpu {

class D3D11Device : public Device {
public:
  // Multithread-protected: the encoder and WGC call it from other threads.
  virtual ID3D11Device5* device() const = 0;
  // Render thread only. Encoders reach the same context through FFmpeg, which
  // relies on the multithread protection.
  virtual ID3D11DeviceContext4* context() const = 0;
};

inline D3D11Device& d3d11(Device& device) { return static_cast<D3D11Device&>(device); }

} // namespace shard::gpu
