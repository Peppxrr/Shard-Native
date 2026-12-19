// Notifications through org.freedesktop.Notifications; sleep and shutdown
// through logind; the tray icon is in tray_linux.cpp.
#include "platform/desktop.h"

#include "platform/linux/tray_linux.h"
#include "platform/threads.h"

#include <systemd/sd-bus.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace shard::ui::platform {

namespace {

constexpr const char* kLogin = "org.freedesktop.login1";
constexpr const char* kLoginPath = "/org/freedesktop/login1";
constexpr const char* kLoginManager = "org.freedesktop.login1.Manager";

class LinuxDesktop final : public Desktop {
public:
  explicit LinuxDesktop(DesktopOptions options) : options_(std::move(options))
  {
    thread_ = std::thread([this] { run(); });
  }

  ~LinuxDesktop() override
  {
    quit_ = true;
    wake();
    thread_.join();
    close(wake_);
  }

  void notify(const std::string& title, const std::string& text) override
  {
    {
      const std::lock_guard lock(mutex_);
      notes_.emplace_back(title, text);
    }
    wake();
  }
  void setRecording(bool recording) override
  {
    recording_ = recording;
    wake();
  }
  void setBusyReason(const std::string&) override {}
  bool hasTray() const override { return tray_.there(); }

private:
  void wake()
  {
    const uint64_t one = 1;
    [[maybe_unused]] const ssize_t written = write(wake_, &one, sizeof(one));
  }

  // Until it is closed, logind waits for us a few seconds before shutting down.
  void takeDelayLock()
  {
    if (!system_ || lock_ >= 0)
      return;
    sd_bus_message* reply = nullptr;
    int fd = -1;
    if (sd_bus_call_method(system_, kLogin, kLoginPath, kLoginManager, "Inhibit", nullptr, &reply, "ssss", "shutdown:sleep",
                           "Shard", "Finishing clips and recordings", "delay") >= 0 &&
        sd_bus_message_read(reply, "h", &fd) >= 0 && fd >= 0)
      lock_ = fcntl(fd, F_DUPFD_CLOEXEC, 3); // the message owns its copy
    sd_bus_message_unref(reply);
  }
  void releaseDelayLock()
  {
    if (lock_ >= 0)
      close(std::exchange(lock_, -1));
  }

  static int onSleep(sd_bus_message* message, void* self, sd_bus_error*)
  {
    auto& desktop = *static_cast<LinuxDesktop*>(self);
    int starting = 0;
    if (sd_bus_message_read(message, "b", &starting) < 0)
      return 0;
    if (starting) {
      desktop.releaseDelayLock();
    } else {
      desktop.takeDelayLock();
      desktop.options_.resumed();
    }
    return 0;
  }

  static int onShutdown(sd_bus_message* message, void* self, sd_bus_error*)
  {
    auto& desktop = *static_cast<LinuxDesktop*>(self);
    int starting = 0;
    if (sd_bus_message_read(message, "b", &starting) < 0)
      return 0;
    if (starting) {
      desktop.options_.sessionEnding();
      desktop.releaseDelayLock();
    } else {
      desktop.takeDelayLock(); // called off
    }
    return 0;
  }

  static int onAction(sd_bus_message* message, void* self, sd_bus_error*)
  {
    auto& desktop = *static_cast<LinuxDesktop*>(self);
    uint32_t id = 0;
    const char* action = nullptr;
    if (sd_bus_message_read(message, "us", &id, &action) >= 0 && id == desktop.shown_ && action &&
        std::string(action) == "default")
      desktop.options_.open();
    return 0;
  }

  // One message at a time: a newer one replaces what is still on screen.
  void send(const std::string& title, const std::string& text)
  {
    sd_bus_message* call = nullptr;
    sd_bus_message* reply = nullptr;
    const bool built =
        sd_bus_message_new_method_call(session_, &call, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                       "org.freedesktop.Notifications", "Notify") >= 0 &&
        sd_bus_message_append(call, "susss", "Shard", shown_, "com.shard.app", title.c_str(), text.c_str()) >= 0 &&
        sd_bus_message_append(call, "as", 2, "default", "Open Shard") >= 0 &&
        sd_bus_message_append(call, "a{sv}", 2, "desktop-entry", "s", "com.shard.app", "suppress-sound", "b", 1) >= 0 &&
        sd_bus_message_append(call, "i", 4000) >= 0;
    if (built && sd_bus_call(session_, call, 2 * 1000 * 1000, nullptr, &reply) >= 0)
      sd_bus_message_read(reply, "u", &shown_);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(call);
  }

  // Handles everything that has arrived. False: the connection is lost.
  static bool process(sd_bus*& bus)
  {
    int result = 0;
    while (bus && (result = sd_bus_process(bus, nullptr)) > 0)
      ;
    if (result < 0)
      bus = sd_bus_flush_close_unref(bus); // a lost one would keep poll() from waiting
    return result >= 0;
  }

  // Milliseconds until something is due, -1 for never.
  int waitTime() const
  {
    using Clock = Tray::Clock; // sd-bus counts the same one, in microseconds
    auto due = tray_.due();
    for (sd_bus* bus : {session_, system_}) {
      uint64_t at = UINT64_MAX;
      if (bus && sd_bus_get_timeout(bus, &at) >= 0 && at != UINT64_MAX)
        due = std::min(due, Clock::time_point(std::chrono::microseconds(at)));
    }
    if (due == Clock::time_point::max())
      return -1;
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(due - Clock::now());
    return static_cast<int>(std::max<int64_t>(0, left.count()));
  }

  void run()
  {
    setThreadName("desktop");
    sd_bus_open_user(&session_);
    sd_bus_open_system(&system_);
    if (session_) {
      sd_bus_match_signal(session_, nullptr, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                          "org.freedesktop.Notifications", "ActionInvoked", onAction, this);
      tray_.start(session_);
    }
    if (system_) {
      sd_bus_match_signal(system_, nullptr, kLogin, kLoginPath, kLoginManager, "PrepareForSleep", onSleep, this);
      sd_bus_match_signal(system_, nullptr, kLogin, kLoginPath, kLoginManager, "PrepareForShutdown", onShutdown, this);
      takeDelayLock();
    }
    while (!quit_) {
      std::deque<std::pair<std::string, std::string>> notes;
      {
        const std::lock_guard lock(mutex_);
        notes.swap(notes_);
      }
      for (const auto& [title, text] : notes)
        if (session_)
          send(title, text);
      tray_.setRecording(recording_);
      if (!process(session_))
        tray_.stop();
      process(system_);
      tray_.tick();
      pollfd waiting[3] = {{wake_, POLLIN, 0}};
      nfds_t count = 1;
      for (sd_bus* bus : {session_, system_})
        if (bus)
          waiting[count++] = {sd_bus_get_fd(bus), static_cast<short>(sd_bus_get_events(bus)), 0};
      poll(waiting, count, waitTime());
      uint64_t wakes = 0;
      [[maybe_unused]] const ssize_t got = read(wake_, &wakes, sizeof(wakes));
    }
    releaseDelayLock();
    sd_bus_flush_close_unref(session_);
    sd_bus_flush_close_unref(system_);
  }

  const DesktopOptions options_;
  Tray tray_{options_};
  const int wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  sd_bus* session_ = nullptr;
  sd_bus* system_ = nullptr;
  int lock_ = -1;
  uint32_t shown_ = 0;
  std::mutex mutex_;
  std::deque<std::pair<std::string, std::string>> notes_;
  std::atomic<bool> recording_{false};
  std::atomic<bool> quit_{false};
  std::thread thread_;
};

} // namespace

std::unique_ptr<Desktop> createDesktop(DesktopOptions options)
{
  return std::make_unique<LinuxDesktop>(std::move(options));
}

} // namespace shard::ui::platform
