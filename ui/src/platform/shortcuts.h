// Global shortcuts through the desktop's own service, for systems without a
// keyboard hook: the XDG GlobalShortcuts portal (GNOME, Hyprland and others).
// On KDE the core registers with the desktop itself and this is not used.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui::platform {

struct Shortcut {
  std::string id;
  std::string accelerator; // "Ctrl+Shift+F8"
  std::string description; // shown by the desktop's settings
};

struct ShortcutResult {
  std::string id;
  std::string error; // empty: registered
};

class ShortcutPortal {
public:
  virtual ~ShortcutPortal() = default;
  // Replaces all shortcuts. `done` runs on the portal's thread. The desktop
  // may ask the user, so it can take a while; a newer call replaces this one.
  virtual void bind(std::vector<Shortcut> shortcuts, std::function<void(std::vector<ShortcutResult>)> done) = 0;
};

// `pressed` runs on the portal's thread. Null where there is no portal.
std::unique_ptr<ShortcutPortal> createShortcutPortal(std::function<void(const std::string& id)> pressed);

} // namespace shard::ui::platform
