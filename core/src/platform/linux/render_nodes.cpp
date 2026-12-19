#include "platform/linux/render_nodes.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace shard::platform {

namespace fs = std::filesystem;

namespace {

std::string firstLine(const fs::path& path)
{
  std::ifstream in(path);
  std::string line;
  std::getline(in, line);
  while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
    line.pop_back();
  return line;
}

uint32_t readHex(const fs::path& path)
{
  return static_cast<uint32_t>(std::strtoul(firstLine(path).c_str(), nullptr, 16));
}

} // namespace

std::vector<RenderNode> renderNodes(const fs::path& drmClass)
{
  std::vector<RenderNode> nodes;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(drmClass, ec)) {
    const std::string name = entry.path().filename().string();
    if (name.rfind("renderD", 0) != 0)
      continue;
    const fs::path device = entry.path() / "device";
    RenderNode node;
    node.minor = static_cast<uint32_t>(std::strtoul(name.c_str() + 7, nullptr, 10));
    node.vendorId = readHex(device / "vendor");
    node.deviceId = readHex(device / "device");
    node.bootVga = firstLine(device / "boot_vga") == "1";
    std::ifstream uevent(device / "uevent");
    for (std::string line; std::getline(uevent, line);)
      if (line.rfind("PCI_SLOT_NAME=", 0) == 0)
        node.pciSlot = line.substr(14);
    if (node.minor)
      nodes.push_back(std::move(node));
  }
  std::sort(nodes.begin(), nodes.end(), [](const RenderNode& a, const RenderNode& b) { return a.minor < b.minor; });
  return nodes;
}

const RenderNode* preferredRenderNode(const std::vector<RenderNode>& nodes)
{
  const auto boot = std::find_if(nodes.begin(), nodes.end(), [](const RenderNode& node) { return node.bootVga; });
  if (boot != nodes.end())
    return &*boot;
  return nodes.empty() ? nullptr : &nodes.front();
}

std::string pciDeviceName(const fs::path& file, uint32_t vendorId, uint32_t deviceId)
{
  std::ifstream in(file);
  char vendorKey[8], deviceKey[8];
  std::snprintf(vendorKey, sizeof(vendorKey), "%04x  ", vendorId & 0xffff);
  std::snprintf(deviceKey, sizeof(deviceKey), "\t%04x  ", deviceId & 0xffff);
  std::string vendor;
  for (std::string line; std::getline(in, line);) {
    if (vendor.empty()) {
      if (line.rfind(vendorKey, 0) == 0)
        vendor = line.substr(6);
      continue;
    }
    if (!line.empty() && line[0] != '\t' && line[0] != '#')
      break; // the next vendor
    if (line.rfind(deviceKey, 0) == 0)
      return vendor + " " + line.substr(7);
  }
  return vendor;
}

} // namespace shard::platform
