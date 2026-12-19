#include "../gpu_frames.h"

namespace shard::exporter {

// NVENC, AMF and Quick Sync cannot read VAAPI pictures directly. Exports decode
// on the GPU and go through system memory, like the old app's did.
std::unique_ptr<GpuFrames> GpuFrames::create(const ff::BufferRef&, const std::string&, Size, std::string& error)
{
  error = "not available on Linux";
  return nullptr;
}

} // namespace shard::exporter
