// Windows, displays and system events behind capture/capture_targets.h. Window
// facts come from KWin's script (platform/linux/window_system_linux.cpp);
// without them every window query answers "unknown" and the whole desktop is
// recorded.
#include "capture/capture_targets.h"

#include "capture/linux/desktop_feed.h"
#include "capture/linux/vulkan_layer.h"
#include "capture_resilience.h"
#include "log.h"
#include "platform/linux/kwin_windows.h"
#include "platform/platform.h"

#include <systemd/sd-bus.h>

#include <signal.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace shard::capture {

namespace fs = std::filesystem;

namespace {

fs::path dataHome()
{
  if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data)
    return data;
  const char* home = std::getenv("HOME");
  return home && *home ? fs::path(home) / ".local" / "share" : fs::path();
}

std::optional<platform::TopLevelWindow> windowOf(uintptr_t handle)
{
  platform::TopLevelWindow window;
  if (!handle || !platform::queryWindow(handle, window))
    return std::nullopt;
  return window;
}

// Displays are numbers here: the index in listMonitors() plus one, so that 0
// stays "none".
uintptr_t displayOf(int index) { return index >= 0 ? static_cast<uintptr_t>(index) + 1 : 0; }

} // namespace

const MethodNames& methodNames()
{
  static constexpr MethodNames kNames{"pipewire_desktop", "pipewire_desktop_window", "vkcapture", "window capture"};
  // Without window information nothing can be cropped to the game.
  static constexpr MethodNames kWholeDesktop{"pipewire_desktop", "pipewire_desktop", "vkcapture", "desktop capture"};
  return platform::windowInfoAvailable() ? kNames : kWholeDesktop;
}

void setStateDirectory(const std::string& directory) { DesktopFeed::instance().setStateDirectory(directory); }

bool windowSourceIsIndependent() { return false; }

bool hookRecreationResets() { return false; }

std::string hookPayloadDir(const std::string& coreBinDir) { return (fs::path(coreBinDir) / "vkcapture").string(); }

bool registerVulkanLayer(const std::string& payloadDir, std::string& error)
{
  const fs::path data = dataHome();
  if (data.empty()) {
    error = "HOME is not set";
    return false;
  }
  return vkcapture::installLayer(payloadDir, data, {"/usr/share/vulkan/implicit_layer.d", "/etc/vulkan/implicit_layer.d"},
                                 error);
}

void unregisterVulkanLayer(const std::string&)
{
  if (const fs::path data = dataHome(); !data.empty())
    vkcapture::removeLayer(data);
}

uintptr_t findSubjectWindow(const CaptureSubject& subject)
{
  if (!subject.pid)
    return 0;
  uintptr_t best = 0;
  int bestScore = -1;
  long bestArea = -1;
  for (const auto& window : platform::listWindows(subject.pid)) {
    int score = 0;
    if (!subject.cls.empty() && window.cls == subject.cls)
      score += 2;
    if (!subject.title.empty() && window.title == subject.title)
      score += 1;
    if (score > bestScore || (score == bestScore && window.area > bestArea)) {
      best = window.handle;
      bestScore = score;
      bestArea = window.area;
    }
  }
  return best;
}

bool windowMinimized(uintptr_t handle)
{
  const auto window = windowOf(handle);
  return window && window->minimized;
}

bool windowLiveForPid(uintptr_t handle, uint32_t pid)
{
  const auto window = windowOf(handle);
  return window && window->pid == pid;
}

std::optional<WindowIdentity> windowIdentity(uintptr_t handle)
{
  const auto window = windowOf(handle);
  if (!window)
    return std::nullopt;
  return WindowIdentity{window->title, window->cls};
}

std::optional<CaptureSize> windowClientSize(uintptr_t handle)
{
  const auto window = windowOf(handle);
  if (!window)
    return std::nullopt;
  return platform::kwin::clientSize(platform::kwin::sortedOutputs(platform::kwin::outputs()), *window);
}

WindowSceneCrop windowSceneCrop(uintptr_t handle, uint32_t sourceWidth, uint32_t sourceHeight)
{
  const auto window = windowOf(handle);
  if (!window)
    return {};
  return platform::kwin::streamCrop(platform::kwin::sortedOutputs(platform::kwin::outputs()),
                                    DesktopFeed::instance().monitor(), *window, sourceWidth, sourceHeight);
}

uintptr_t displayForTarget(bool windowSubject, uintptr_t handle, int monitorIndex)
{
  return selectCaptureMonitor(
      windowSubject, handle, monitorIndex,
      [](uintptr_t subject) -> uintptr_t {
        const auto window = windowOf(subject);
        return window ? displayOf(platform::kwin::outputOf(platform::kwin::sortedOutputs(platform::kwin::outputs()),
                                                           *window))
                      : 0;
      },
      displayOf);
}

CaptureDisplayState queryCaptureDisplay(uintptr_t display)
{
  CaptureDisplayState state;
  state.monitor = display;
  const auto monitors = display ? platform::listMonitors() : std::vector<MonitorInfo>();
  if (display && display <= monitors.size()) {
    const auto& monitor = monitors[display - 1];
    state.name = monitor.id.empty() ? monitor.name : monitor.id;
  }
  // The portal delivers 8-bit SDR pictures whatever the monitor shows, so HDR
  // stays unknown.
  return state;
}

bool processAlive(uint32_t pid)
{
  if (!pid || (kill(static_cast<pid_t>(pid), 0) != 0 && errno != EPERM))
    return false;
  // A zombie still has its number. Its state follows the name, which may
  // itself hold brackets.
  std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
  std::string stat;
  std::getline(in, stat);
  const size_t name = stat.rfind(')');
  if (name == std::string::npos || name + 2 >= stat.size())
    return true;
  const char state = stat[name + 2];
  return state != 'Z' && state != 'X';
}

// logind announces sleep with PrepareForSleep(true) and the wake-up with
// PrepareForSleep(false).
struct SystemEventSubscription::Impl {
  CaptureRecoveryState& state;
  std::atomic<bool> running{true};
  std::thread thread;

  static int onSleep(sd_bus_message* message, void* impl, sd_bus_error*)
  {
    int sleeping = 1;
    if (sd_bus_message_read_basic(message, 'b', &sleeping) >= 0 && !sleeping)
      static_cast<Impl*>(impl)->state.onResume();
    return 0;
  }

  void run()
  {
    sd_bus* bus = nullptr;
    int r = sd_bus_open_system(&bus);
    if (r >= 0)
      r = sd_bus_match_signal(bus, nullptr, "org.freedesktop.login1", "/org/freedesktop/login1",
                              "org.freedesktop.login1.Manager", "PrepareForSleep", onSleep, this);
    if (r < 0)
      logFormat("capture: wake-ups are not reported (errno %d); the watchdog notices them by the clock", -r);
    while (r >= 0 && running) {
      r = sd_bus_process(bus, nullptr);
      if (r == 0)
        r = sd_bus_wait(bus, 250'000);
      if (r == -EINTR)
        r = 0;
    }
    sd_bus_flush_close_unref(bus);
  }
};

SystemEventSubscription::SystemEventSubscription(CaptureRecoveryState& state) : impl_(new Impl{state, true, {}})
{
  impl_->thread = std::thread([impl = impl_.get()] { impl->run(); });
}

SystemEventSubscription::~SystemEventSubscription()
{
  impl_->running = false;
  impl_->thread.join();
}

} // namespace shard::capture
