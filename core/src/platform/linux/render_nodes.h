// The GPUs of the machine as the kernel lists them in /sys/class/drm.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace shard::platform {

struct RenderNode {
  uint32_t minor = 0; // /dev/dri/renderD<minor>
  uint32_t vendorId = 0;
  uint32_t deviceId = 0;
  bool bootVga = false; // the firmware showed its picture on this one
  std::string pciSlot;  // "0000:03:00.0", empty without PCI
};

// Sorted by minor number.
std::vector<RenderNode> renderNodes(const std::filesystem::path& drmClass = "/sys/class/drm");

// The one Shard composes on. On laptops with two GPUs the desktop runs on the
// boot GPU, and only there can its picture be used without a copy. Null
// without any GPU.
const RenderNode* preferredRenderNode(const std::vector<RenderNode>& nodes);

// "Advanced Micro Devices, Inc. [AMD/ATI] Navi 31 ..." from the pci.ids text
// in `file`; the vendor alone when the device is not listed.
std::string pciDeviceName(const std::filesystem::path& file, uint32_t vendorId, uint32_t deviceId);

} // namespace shard::platform
