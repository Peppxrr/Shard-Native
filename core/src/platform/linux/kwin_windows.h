// What the script inside KWin reports: the window list and the output layout.
// Reading the report and the geometry on top of it need no OS, so the tests run
// on every platform.
#pragma once

#include "capture/capture_targets.h"
#include "platform/window_system.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace shard::platform::kwin {

struct Output {
  std::string name; // connector name, same as MonitorInfo::id (wl_output name)
  int x = 0, y = 0, width = 0, height = 0; // logical pixels
  double scale = 1.0;
};

// Gives every KWin window id a number that is never used for another one.
class WindowHandles {
public:
  uintptr_t of(const std::string& id) { return handles_.try_emplace(id, handles_.size() + 1).first->second; }

private:
  std::unordered_map<std::string, uintptr_t> handles_;
};

struct Report {
  std::vector<TopLevelWindow> windows; // KWin stacking order
  std::vector<Output> outputs;
  uint32_t foregroundPid = 0;
};

// Nothing when the text is not a report at all; entries that make no sense are
// left out.
std::optional<Report> parseReport(const std::string& json, WindowHandles& handles);

// Outputs from left to right, then top to bottom: the order of listMonitors().
std::vector<Output> sortedOutputs(std::vector<Output> outputs);
// The output under a window's centre, -1 outside all of them.
int outputOf(const std::vector<Output>& sorted, const TopLevelWindow& window);

// Client size in pixels of the output the window is on.
std::optional<CaptureSize> clientSize(const std::vector<Output>& sorted, const TopLevelWindow& window);

// Which part of a desktop stream of `streamOutput` shows the window. Only when
// the window is on that output, the stream really is that output (its size in
// pixels matches) and the window leaves something to crop away.
capture::WindowSceneCrop streamCrop(const std::vector<Output>& sorted, int streamOutput, const TopLevelWindow& window,
                                    uint32_t streamWidth, uint32_t streamHeight);

// Latest layout; empty until the script reported (or without KWin).
std::vector<Output> outputs();

} // namespace shard::platform::kwin
