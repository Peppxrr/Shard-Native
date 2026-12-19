#include "services/core_messages.h"

#include <utility>

namespace shard::ui::services {

CoreErrorText describeCoreError(const std::string& code, const std::string& message)
{
  static constexpr std::pair<const char*, const char*> kStorage[] = {
      {"STORAGE_SLOW", "The recordings drive is too slow. Parts of this recording are missing."},
      {"STORAGE_FAILED", "Recording stopped because the drive could not be written. What was recorded before that is kept."},
      {"STORAGE_FULL", "The recordings drive is full. Free some space or choose another folder in Settings."},
      {"STORAGE_DENIED", "Shard can't write to this folder. Choose another one in Settings."},
  };
  for (const auto& [name, text] : kStorage)
    if (code == name)
      return {text, message, true};
  if (code == "CAPTURE_NO_FRAMES")
    return {"The picture is missing. Shard keeps trying to capture it.", message};
  if (!message.empty())
    return {message, {}};
  if (code == "ENCODER_FAIL")
    return {"The video encoder failed.", {}};
  if (code == "CAPTURE_INIT_FAILED")
    return {"Capture could not start.", {}};
  return {"The capture core reported a problem.", code};
}

CoreErrorText describeMissingPicture(const std::string& reason)
{
  struct Entry {
    const char* reason;
    const char* text;
    const char* detail;
  };
  static constexpr const char* kAskAgain =
      "Restart Shard to be asked again, or choose another display in Settings \xe2\x80\xba Capture.";
  static constexpr Entry kEntries[] = {
      {"portal_waiting", "Your desktop is asking which screen Shard may record. Choose one there.",
       "Shard remembers the choice if you allow it to."},
      {"portal_denied", "Nothing is recorded, because sharing the screen was declined.", kAskAgain},
      {"portal_stopped", "Nothing is recorded, because the screen sharing was stopped from the desktop.", kAskAgain},
      {"portal_unavailable", "Nothing is recorded, because this desktop offers no screen sharing.",
       "Install xdg-desktop-portal and the portal of your desktop, for example xdg-desktop-portal-kde or "
       "xdg-desktop-portal-gnome, then log out and in again."},
      {"portal_failed", "The desktop could not share the screen. Shard keeps trying.", ""},
      {"pipewire_unavailable", "Nothing is recorded, because PipeWire is not running.",
       "Shard needs it for picture and sound."},
      {"pipewire_failed", "The picture of the desktop stopped arriving. Shard keeps trying.", ""},
  };
  for (const auto& entry : kEntries)
    if (reason == entry.reason)
      return {entry.text, entry.detail};
  return {};
}

std::string captureMethodLabel(const std::string& method)
{
  static constexpr std::pair<const char*, const char*> kLabels[] = {
      {"game_capture", "Game capture"},        {"vkcapture", "Game capture"},
      {"wgc_window", "Window capture"},        {"wgc_monitor", "Desktop capture"},
      {"pipewire_desktop", "Desktop capture"}, {"pipewire_desktop_window", "Screen capture"},
  };
  for (const auto& [name, label] : kLabels)
    if (method == name)
      return label;
  return {};
}

} // namespace shard::ui::services
