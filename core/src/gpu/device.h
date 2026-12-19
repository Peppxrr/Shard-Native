// The core's one GPU device.
//
// Windows: gpu/windows/d3d11_device.h exposes the ID3D11Device5 behind it.
// Linux: gpu/linux/egl_device.h exposes the EGL display/context.
//
// The device is created once per process on the adapter chosen by
// platform::selectGraphicsAdapter() and is only replaced after device loss.
#pragma once

#include "system_info.h"

#include <functional>
#include <memory>
#include <string>

namespace shard::gpu {

// Result of raising this process' GPU scheduling priority. Reported as
// PerfSession.gpuPriority: "unknown" | "set" | "failed".
enum class PriorityResult { Unknown, Success, Failed };

class Device {
public:
  virtual ~Device() = default;
  static std::unique_ptr<Device> create(const GraphicsAdapterInfo& adapter, std::string& error);

  virtual const GraphicsAdapterInfo& adapter() const = 0;
  virtual PriorityResult gpuPriority() const = 0;
  // True once the driver reset or removed the device. Sources keep returning
  // no frame; VideoPipeline recreates the device and calls rebuild listeners.
  virtual bool lost() const = 0;
};

} // namespace shard::gpu
