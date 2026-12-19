// Facts about the machine for diagnostics and for settings pages that must
// work without the core.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace shard::ui::platform {

struct GpuInfo {
  std::string name;
  uint32_t vendorId = 0;
  uint32_t deviceId = 0;
  std::string driver;
  uint64_t dedicatedMb = 0;
};

struct DisplayInfo {
  std::string id;
  std::string name;
  int width = 0; // physical pixels
  int height = 0;
  double refreshHz = 0;
  double scale = 1;
  bool primary = false;
};

struct SystemInfo {
  std::string platform; // "windows" | "linux"
  std::string release;  // "10.0.26200", kernel version
  std::string version;  // "Windows 11 Home", "Fedora Linux 43"
  std::string arch;
  uint64_t uptimeSec = 0;
  std::string cpu;
  int logicalCores = 0;
  uint64_t totalMb = 0;
  uint64_t freeMb = 0;
  std::vector<GpuInfo> gpus;
  std::vector<DisplayInfo> displays;
};

// Primary display first, which matches the core's own order in the usual case.
std::vector<DisplayInfo> listDisplays();
// Takes a moment; call it off the UI thread.
SystemInfo readSystemInfo();

} // namespace shard::ui::platform
