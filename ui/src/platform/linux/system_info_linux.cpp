#include "platform/system_info.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include <sys/sysinfo.h>
#include <sys/utsname.h>

namespace shard::ui::platform {

namespace fs = std::filesystem;

namespace {

std::string firstLine(const fs::path& path)
{
  std::ifstream in(path);
  std::string line;
  std::getline(in, line);
  return line;
}

// "KEY=value" or "key : value" lines.
std::string field(const fs::path& path, const std::string& key, char separator)
{
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    const size_t at = line.find(separator);
    if (at == std::string::npos || line.compare(0, key.size(), key) != 0)
      continue;
    std::string value = line.substr(at + 1);
    value.erase(0, value.find_first_not_of(" \t\""));
    value.erase(value.find_last_not_of(" \t\"") + 1);
    return value;
  }
  return {};
}

uint32_t hexValue(const fs::path& path)
{
  return static_cast<uint32_t>(std::strtoul(firstLine(path).c_str(), nullptr, 16));
}

} // namespace

// The kernel's connectors: works the same on X11 and Wayland. It knows neither
// the desktop's scale nor its primary display, so the first connected one
// counts as primary.
std::vector<DisplayInfo> listDisplays()
{
  std::vector<DisplayInfo> displays;
  std::error_code ec;
  for (fs::directory_iterator it("/sys/class/drm", ec), end; !ec && it != end; it.increment(ec)) {
    const std::string connector = it->path().filename().string();
    if (connector.find('-') == std::string::npos || firstLine(it->path() / "status") != "connected" ||
        firstLine(it->path() / "enabled") == "disabled")
      continue;
    DisplayInfo display;
    display.id = connector;
    display.name = connector.substr(connector.find('-') + 1);
    std::istringstream mode(firstLine(it->path() / "modes")); // preferred mode first: "2560x1440"
    char x = 0;
    mode >> display.width >> x >> display.height;
    displays.push_back(std::move(display));
  }
  std::sort(displays.begin(), displays.end(), [](const DisplayInfo& a, const DisplayInfo& b) { return a.id < b.id; });
  if (!displays.empty())
    displays.front().primary = true;
  return displays;
}

SystemInfo readSystemInfo()
{
  SystemInfo out;
  out.platform = "linux";
  utsname name{};
  if (uname(&name) == 0) {
    out.release = name.release;
    out.arch = std::string(name.machine) == "x86_64" ? "x64" : name.machine;
  }
  out.version = field("/etc/os-release", "PRETTY_NAME", '=');
  out.cpu = field("/proc/cpuinfo", "model name", ':');
  out.logicalCores = static_cast<int>(std::thread::hardware_concurrency());
  struct sysinfo info{};
  if (sysinfo(&info) == 0) {
    out.uptimeSec = static_cast<uint64_t>(info.uptime);
    out.totalMb = static_cast<uint64_t>(info.totalram) * info.mem_unit >> 20;
  }
  out.freeMb = std::strtoull(field("/proc/meminfo", "MemAvailable", ':').c_str(), nullptr, 10) / 1024;
  std::error_code ec;
  for (fs::directory_iterator it("/sys/class/drm", ec), end; !ec && it != end; it.increment(ec)) {
    const std::string card = it->path().filename().string();
    if (card.rfind("card", 0) != 0 || card.find('-') != std::string::npos)
      continue;
    GpuInfo gpu;
    const fs::path device = it->path() / "device";
    gpu.vendorId = hexValue(device / "vendor");
    gpu.deviceId = hexValue(device / "device");
    gpu.name = fs::read_symlink(device / "driver", ec).filename().string();
    gpu.driver = firstLine(device / "driver/module/version");
    gpu.dedicatedMb = std::strtoull(firstLine(device / "mem_info_vram_total").c_str(), nullptr, 10) >> 20;
    out.gpus.push_back(std::move(gpu));
    ec.clear();
  }
  out.displays = listDisplays();
  return out;
}

} // namespace shard::ui::platform
