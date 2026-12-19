// Linux (Wayland) process/display boundary: signals, the GPU, the monitors and
// system_info queries.
#include "platform/platform.h"

#include "log.h"
#include "platform/linux/render_nodes.h"

#include <wayland-client.h>

#include <dirent.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <tuple>
#include <vector>

namespace shard {

namespace {

std::atomic<bool> gTerminationRequested{false};

void onTerminationSignal(int)
{
  gTerminationRequested.store(true);
}

// ------------------------------------------------------------- outputs ----

struct OutputState {
  uint32_t globalName = 0;
  wl_output* output = nullptr;
  std::string name;
  std::string description;
  std::string make, model;
  int32_t x = 0, y = 0;
  int32_t width = 0, height = 0; // current mode, physical pixels
};

void outputGeometry(void* data, wl_output*, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char* make,
                    const char* model, int32_t)
{
  auto* state = static_cast<OutputState*>(data);
  state->x = x;
  state->y = y;
  state->make = make ? make : "";
  state->model = model ? model : "";
}

void outputMode(void* data, wl_output*, uint32_t flags, int32_t width, int32_t height, int32_t)
{
  if (flags & WL_OUTPUT_MODE_CURRENT) {
    auto* state = static_cast<OutputState*>(data);
    state->width = width;
    state->height = height;
  }
}

void outputDone(void*, wl_output*) {}
void outputScale(void*, wl_output*, int32_t) {}

void outputName(void* data, wl_output*, const char* name)
{
  static_cast<OutputState*>(data)->name = name ? name : "";
}

void outputDescription(void* data, wl_output*, const char* description)
{
  static_cast<OutputState*>(data)->description = description ? description : "";
}

const wl_output_listener kOutputListener = {outputGeometry, outputMode,  outputDone,
                                            outputScale,    outputName, outputDescription};

void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
  if (std::strcmp(interface, wl_output_interface.name) != 0)
    return;
  auto* outputs = static_cast<std::deque<OutputState>*>(data);
  OutputState state;
  state.globalName = name;
  state.output = static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 4u)));
  outputs->push_back(std::move(state));
}

void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

const wl_registry_listener kRegistryListener = {registryGlobal, registryGlobalRemove};

} // namespace

namespace platform {

std::optional<int> runPreCoreEntry(int, char**)
{
  return std::nullopt;
}

void initCoreProcess()
{
  // The core never outlives the app that started it.
  prctl(PR_SET_PDEATHSIG, SIGTERM);
  // A closed stdout/stderr pipe or WebSocket peer must surface as EPIPE.
  signal(SIGPIPE, SIG_IGN);
  struct sigaction action = {};
  action.sa_handler = onTerminationSignal;
  sigemptyset(&action.sa_mask);
  sigaction(SIGTERM, &action, nullptr);
  sigaction(SIGINT, &action, nullptr);
}

bool terminationRequested()
{
  return gTerminationRequested.load();
}

GraphicsAdapterInfo selectGraphicsAdapter()
{
  const auto nodes = renderNodes();
  const RenderNode* node = preferredRenderNode(nodes);
  if (!node) {
    logLine("[gpu][warn] /sys/class/drm lists no GPU");
    return {};
  }
  GraphicsAdapterInfo info;
  info.index = node->minor;
  info.vendorId = node->vendorId;
  // hwdata (Fedora) and pciutils (Debian) keep the list in different places.
  for (const char* file : {"/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids"}) {
    info.name = pciDeviceName(file, node->vendorId, node->deviceId);
    if (!info.name.empty())
      break;
  }
  if (info.name.empty()) {
    char text[16];
    std::snprintf(text, sizeof(text), "%04x:%04x", node->vendorId, node->deviceId);
    info.name = text;
  }
  logFormat("[gpu] adapter: %s (renderD%u, %s)", info.name.c_str(), node->minor, node->pciSlot.c_str());
  return info;
}

bool gpuVendorPresent(const std::string& vendor)
{
  // Every hardware encoder is probed by opening it, so let the probe decide.
  return vendor == "vaapi" || vendor == "nvidia";
}

std::vector<MonitorInfo> listMonitors()
{
  std::vector<MonitorInfo> result;
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
    return result;
  std::deque<OutputState> outputs;
  wl_registry* registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &kRegistryListener, &outputs);
  wl_display_roundtrip(display); // globals
  for (auto& output : outputs)
    wl_output_add_listener(output.output, &kOutputListener, &output);
  wl_display_roundtrip(display); // output events
  // Wayland has no primary output and registry order is not stable; order by
  // desktop position, then connector name. The origin output is primary.
  std::sort(outputs.begin(), outputs.end(), [](const OutputState& a, const OutputState& b) {
    return std::tie(a.x, a.y, a.name) < std::tie(b.x, b.y, b.name);
  });
  bool primaryAssigned = false;
  for (size_t i = 0; i < outputs.size(); i++) {
    const auto& output = outputs[i];
    MonitorInfo info;
    info.index = static_cast<int>(i);
    info.id = output.name;
    info.name = !output.description.empty() ? output.description
              : !output.model.empty()        ? output.make + " " + output.model
                                             : output.name;
    info.width = output.width > 0 ? static_cast<uint32_t>(output.width) : 0;
    info.height = output.height > 0 ? static_cast<uint32_t>(output.height) : 0;
    info.primary = output.x == 0 && output.y == 0 && !primaryAssigned;
    primaryAssigned = primaryAssigned || info.primary;
    result.push_back(std::move(info));
  }
  if (!primaryAssigned && !result.empty())
    result.front().primary = true;
  for (auto& output : outputs)
    wl_output_destroy(output.output);
  wl_registry_destroy(registry);
  wl_display_disconnect(display);
  return result;
}

} // namespace platform

bool processElevated()
{
  return geteuid() == 0;
}

// Linux input has no integrity levels: hotkeys reach root and user windows
// alike (Wayland: through the desktop's shortcut service).
std::optional<bool> processElevated(uint32_t)
{
  return std::nullopt;
}

const char* processPriorityClassName()
{
  errno = 0;
  const int nice = getpriority(PRIO_PROCESS, 0);
  if (errno)
    return "unknown";
  if (nice <= -15)
    return "high";
  if (nice < 0)
    return "above_normal";
  if (nice == 0)
    return "normal";
  return nice < 10 ? "below_normal" : "idle";
}

std::optional<bool> hagsEnabled(uint64_t)
{
  return std::nullopt;
}

} // namespace shard
