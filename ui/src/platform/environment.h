// Questions about the system the app runs on.
#pragma once

#include "shard/media/previews.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::platform {

std::string executablePath();
// Where a new file for the user goes by default: the desktop, else home.
std::string desktopFolder();
std::string documentsFolder();

struct RunningProgram {
  std::string exe; // lower-case file name
  int pid = 0;
  std::string title; // of its first visible window; empty on Wayland
};
// One entry per program name, sorted. Blocks for a moment.
std::vector<RunningProgram> runningPrograms();
std::string programPath(int pid); // empty when it is gone or protected

// "de-DE": the region whose formats the user chose, not the display language.
std::string regionName();
struct LocalTime {
  std::string date;     // "16 Dec 2026" in the region's order
  std::string monthDay; // "16 Dec"
  std::string time;     // "14:05"
  int year = 0;
};
LocalTime formatLocalTime(int64_t epochMs);

// The icon inside a program file, 64 pixels. Nothing when it has none: the
// system's stand-in is not returned. Alpha is straight.
std::optional<media::Image> programIcon(const std::string& path);
// The icon a running program put on its window, at the size it gave, often 32
// pixels. A game run by Java or Python names itself only there. Nothing when
// the program set none or has no window. Alpha is straight.
std::optional<media::Image> windowIcon(const std::string& path);

// Starts this program once more, on its own.
bool relaunch(const std::vector<std::string>& args, std::string& error);

// Linux: game capture for every Vulkan and Proton game, through the session's
// environment; works from the next login on. Nothing to do on Windows.
void setVkcaptureEnvironment(bool enabled);
bool vkcaptureActive(); // in this session

} // namespace shard::ui::platform
