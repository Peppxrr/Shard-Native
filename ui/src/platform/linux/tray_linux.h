// The tray icon: a StatusNotifierItem with a com.canonical.dbusmenu menu, the
// D-Bus protocols every Linux tray speaks. Not SDL's tray: that one needs GTK 3
// and an appindicator library, wakes the app twenty times a second, and has
// neither a tooltip nor a click that opens the window.
#pragma once

#include "platform/desktop.h"
#include "platform/tray_menu.h"

#include <systemd/sd-bus.h>

#include <atomic>
#include <chrono>

namespace shard::ui::platform {

// On the desktop's thread, except there().
class Tray {
public:
  using Clock = std::chrono::steady_clock;

  explicit Tray(const DesktopOptions& options) : options_(options) {}

  void start(sd_bus* bus);
  void stop(); // the bus is gone
  void setRecording(bool recording);

  // Whether an icon is on screen. Any thread.
  bool there() const { return there_; }

  // When tick() has something to do; max() for never.
  Clock::time_point due() const { return giveUpAt_; }
  void tick();

private:
  static int property(sd_bus* bus, const char* path, const char* interface, const char* name, sd_bus_message* reply,
                      void* self, sd_bus_error* error);
  static int activate(sd_bus_message* message, void* self, sd_bus_error* error);
  static int menuProperty(sd_bus* bus, const char* path, const char* interface, const char* name, sd_bus_message* reply,
                          void* self, sd_bus_error* error);
  static int getLayout(sd_bus_message* message, void* self, sd_bus_error* error);
  static int getGroupProperties(sd_bus_message* message, void* self, sd_bus_error* error);
  static int getProperty(sd_bus_message* message, void* self, sd_bus_error* error);
  static int event(sd_bus_message* message, void* self, sd_bus_error* error);
  static int aboutToShow(sd_bus_message* message, void* self, sd_bus_error* error);
  static int watcherChanged(sd_bus_message* message, void* self, sd_bus_error* error);
  static int hostChanged(sd_bus_message* message, void* self, sd_bus_error* error);
  static int registered(sd_bus_message* message, void* self, sd_bus_error* error);
  static int hostKnown(sd_bus_message* message, void* self, sd_bus_error* error);

  static const sd_bus_vtable kItem[];
  static const sd_bus_vtable kMenu[];

  void announce();
  void askForHost();
  void setThere(bool there);

  // Longer than D-Bus waits for an answer, and than a desktop needs to start.
  static constexpr std::chrono::seconds kPatience{30};

  const DesktopOptions& options_;
  sd_bus* bus_ = nullptr;
  bool recording_ = false;
  std::atomic<bool> there_{false};
  Clock::time_point giveUpAt_ = Clock::now() + kPatience;
};

} // namespace shard::ui::platform
