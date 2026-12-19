// The menu of the tray icon, the same on every system.
#pragma once

#include "platform/desktop.h"

#include <array>

namespace shard::ui::platform {

struct TrayItem {
  int id; // from 1
  std::function<void()> DesktopOptions::*action;
  const char* label; // null: a line between entries
};

inline std::array<TrayItem, 4> trayMenu(bool recording)
{
  return {{
      {1, &DesktopOptions::open, "Open Shard"},
      {2, &DesktopOptions::toggleRecording, recording ? "Stop recording" : "Start recording"},
      {3, nullptr, nullptr},
      {4, &DesktopOptions::quit, "Quit"},
  }};
}

inline void runTrayItem(int id, const DesktopOptions& options)
{
  for (const TrayItem& item : trayMenu(false))
    if (item.id == id && item.action)
      (options.*item.action)();
}

} // namespace shard::ui::platform
