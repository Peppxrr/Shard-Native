// The app's standing in the desktop: tray icon, system notifications, and the
// system's own events (sleep, log-off).
#pragma once

#include <functional>
#include <memory>
#include <string>

namespace shard::ui::platform {

struct DesktopOptions {
  std::string icon; // .ico on Windows, icon name or file on Linux
  std::string tooltip;
  // All on the desktop's own thread.
  std::function<void()> open;            // click on the icon or a notification
  std::function<void()> toggleRecording;
  std::function<void()> quit;
  std::function<void()> resumed;         // after sleep
  // Linux: half a minute has passed without a tray. Not every desktop has one,
  // and it can go away: a window hidden there would be out of reach.
  std::function<void()> withoutTray;
  // The user logs off or the computer shuts down. The system waits for this
  // call, but only a few seconds: finish what must not be lost, then return.
  std::function<void()> sessionEnding;
};

class Desktop {
public:
  virtual ~Desktop() = default;
  // Any thread.
  virtual void notify(const std::string& title, const std::string& text) = 0;
  virtual void setRecording(bool recording) = 0; // names the menu entry
  // Told to the user when the system wants to shut down meanwhile; empty for
  // "nothing to wait for".
  virtual void setBusyReason(const std::string& reason) = 0;
  // An icon in the tray that brings the window back. Without one, closing the
  // window has to end the app. On Linux it can come and go. Any thread.
  virtual bool hasTray() const { return true; }
};

// Null when the system has no place for it.
std::unique_ptr<Desktop> createDesktop(DesktopOptions options);

} // namespace shard::ui::platform
