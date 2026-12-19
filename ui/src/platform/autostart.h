// Starting with the system.
#pragma once

#include <string>
#include <vector>

namespace shard::ui::platform {

struct Autostart {
  std::string program;
  std::vector<std::string> args; // "--minimized"
  // Where the entry goes, for tests. Windows: a key below HKEY_CURRENT_USER
  // instead of Software\Microsoft\Windows\CurrentVersion. Linux: a folder
  // instead of ~/.config/autostart.
  std::string location;
};

// Writes or removes the entry. Throws std::runtime_error. `byUser`: the user
// just switched it on, which also clears a "disabled" mark from the system's
// own startup settings; at a normal start that mark is respected.
void setAutostart(const Autostart& entry, bool enabled, bool byUser);
bool autostartEnabled(const Autostart& entry);

} // namespace shard::ui::platform
