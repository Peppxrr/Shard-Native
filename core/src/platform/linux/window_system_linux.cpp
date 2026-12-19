// Window information on KDE Plasma (Wayland) through a KWin script.
//
// Wayland gives clients no view of other clients' windows. KWin's scripting
// API does, so the core loads a small generated script into the running KWin
// (org.kde.KWin /Scripting loadScript + run). The script pushes the complete
// window list and output layout to the core over the session bus with
// callDBus(<core unique name>, kObjectPath, kInterface, "Update", json)
// whenever windows appear, disappear, activate or change caption, minimized,
// fullscreen state or geometry. The core owns one sd-bus connection and a
// thread that serves the Update method; calls from anyone but KWin's own bus
// name are rejected. Without KWin (or when the script fails to load)
// windowInfoAvailable() stays false.
#include "platform/window_system.h"

#include "log.h"
#include "platform/linux/kwin_windows.h"

#include <systemd/sd-bus.h>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace shard::platform {

namespace {

constexpr const char* kObjectPath = "/dev/shard/KWinBridge";
constexpr const char* kInterface = "dev.shard.KWinBridge";

// %SERVICE% is replaced with the core's unique bus name.
constexpr const char* kScriptTemplate = R"JS(
(function () {
  var service = "%SERVICE%";
  function rect(r) {
    return r ? [Math.round(r.x), Math.round(r.y), Math.round(r.width), Math.round(r.height)] : [0, 0, 0, 0];
  }
  function onCurrentDesktop(w) {
    if (w.onAllDesktops) return true;
    var current = workspace.currentDesktop, desktops = w.desktops || [];
    for (var i = 0; i < desktops.length; i++)
      if (desktops[i] && current && desktops[i].id === current.id) return true;
    return false;
  }
  function push() {
    var windows = [], outputs = [], list = workspace.windowList(), active = workspace.activeWindow;
    for (var i = 0; i < list.length; i++) {
      var w = list[i];
      if (!w || w.deleted || w.popupWindow || w.desktopWindow) continue;
      windows.push({
        id: String(w.internalId), pid: w.pid || 0, caption: w.caption || "", cls: w.resourceClass || "",
        frame: rect(w.frameGeometry), client: rect(w.clientGeometry), minimized: !!w.minimized,
        fullScreen: !!w.fullScreen, normal: !!w.normalWindow, special: !!w.specialWindow, dialog: !!w.dialog,
        skipTaskbar: !!w.skipTaskbar, hidden: !!w.hidden, desktop: onCurrentDesktop(w), active: w === active
      });
    }
    var screens = workspace.screens || [];
    for (var j = 0; j < screens.length; j++)
      outputs.push({name: screens[j].name, geometry: rect(screens[j].geometry), scale: screens[j].devicePixelRatio || 1});
    callDBus(service, "/dev/shard/KWinBridge", "dev.shard.KWinBridge", "Update",
             JSON.stringify({windows: windows, outputs: outputs}));
  }
  function on(signal, handler) {
    try { if (signal) signal.connect(handler); } catch (e) {}
  }
  function watch(w) {
    if (!w) return;
    on(w.captionChanged, push);
    on(w.minimizedChanged, push);
    on(w.fullScreenChanged, push);
    on(w.desktopsChanged, push);
    // Interactive moves/resizes report once when finished, not per frame.
    on(w.frameGeometryChanged, function () { if (!w.move && !w.resize) push(); });
    on(w.interactiveMoveResizeFinished, push);
  }
  var initial = workspace.windowList();
  for (var i = 0; i < initial.length; i++) watch(initial[i]);
  on(workspace.windowAdded, function (w) { watch(w); push(); });
  on(workspace.windowRemoved, push);
  on(workspace.windowActivated, push);
  on(workspace.currentDesktopChanged, push);
  on(workspace.screensChanged, push);
  push();
})();
)JS";

struct State {
  std::mutex mutex;
  std::condition_variable updated;
  bool available = false;  // KWin script reported at least once
  bool bridgeDone = false; // bridge thread exited (or failed to start)
  kwin::Report report;
  kwin::WindowHandles handles;
  std::string kwinOwner; // unique name owning org.kde.KWin
};

State& state()
{
  static State instance;
  return instance;
}

std::thread gThread;
std::atomic<bool> gRun{false};

void applyUpdate(const char* json)
{
  auto& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  auto report = kwin::parseReport(json ? json : "", s.handles);
  if (!report) {
    logFormat("[kwin] a window report could not be read");
    return;
  }
  s.report = std::move(*report);
  if (!s.available)
    logFormat("[kwin] window bridge active (%zu windows, %zu outputs)", s.report.windows.size(),
              s.report.outputs.size());
  s.available = true;
  s.updated.notify_all();
}

int onUpdate(sd_bus_message* message, void*, sd_bus_error* error)
{
  auto& s = state();
  const char* sender = sd_bus_message_get_sender(message);
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!sender || s.kwinOwner != sender)
      return sd_bus_error_set(error, SD_BUS_ERROR_ACCESS_DENIED, "only KWin may update the window list");
  }
  const char* json = nullptr;
  int r = sd_bus_message_read(message, "s", &json);
  if (r < 0)
    return r;
  applyUpdate(json);
  return sd_bus_reply_method_return(message, "");
}

const sd_bus_vtable kVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Update", "s", "", onUpdate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

std::string busError(int r, const sd_bus_error& error)
{
  if (error.message)
    return error.message;
  return std::string("errno ") + std::to_string(-r);
}

bool callKWin(sd_bus* bus, const char* path, const char* interface, const char* method, sd_bus_message** reply,
              std::string& failure, const char* types = nullptr, const char* a = nullptr, const char* b = nullptr)
{
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int r = 0;
  if (!types)
    r = sd_bus_call_method(bus, "org.kde.KWin", path, interface, method, &error, reply, "");
  else if (b)
    r = sd_bus_call_method(bus, "org.kde.KWin", path, interface, method, &error, reply, types, a, b);
  else
    r = sd_bus_call_method(bus, "org.kde.KWin", path, interface, method, &error, reply, types, a);
  if (r < 0)
    failure = busError(r, error);
  sd_bus_error_free(&error);
  return r >= 0;
}

void bridgeThread(std::string pluginName, std::string scriptPath)
{
  sd_bus* bus = nullptr;
  sd_bus_slot* slot = nullptr;
  bool loaded = false;
  auto fail = [](const std::string& what) {
    logFormat("[kwin] window information unavailable: %s", what.c_str());
  };

  int r = sd_bus_open_user(&bus);
  if (r < 0) {
    fail("no session bus (errno " + std::to_string(-r) + ")");
    std::lock_guard<std::mutex> lock(state().mutex);
    state().bridgeDone = true;
    state().updated.notify_all();
    return;
  }
  do {
    std::string failure;
    sd_bus_message* reply = nullptr;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    r = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                           "GetNameOwner", &error, &reply, "s", "org.kde.KWin");
    const char* owner = nullptr;
    if (r < 0 || sd_bus_message_read(reply, "s", &owner) < 0 || !owner) {
      sd_bus_error_free(&error);
      sd_bus_message_unref(reply);
      fail("KWin is not running on the session bus (not a KDE Plasma session)");
      break;
    }
    {
      std::lock_guard<std::mutex> lock(state().mutex);
      state().kwinOwner = owner;
    }
    sd_bus_message_unref(reply);
    reply = nullptr;

    const char* unique = nullptr;
    if (sd_bus_get_unique_name(bus, &unique) < 0 || !unique) {
      fail("no unique bus name");
      break;
    }
    r = sd_bus_add_object_vtable(bus, &slot, kObjectPath, kInterface, kVtable, nullptr);
    if (r < 0) {
      fail("cannot export the bridge object (errno " + std::to_string(-r) + ")");
      break;
    }

    std::string script = kScriptTemplate;
    script.replace(script.find("%SERVICE%"), 9, unique);
    {
      std::ofstream out(scriptPath, std::ios::trunc);
      out << script;
      if (!out) {
        fail("cannot write " + scriptPath);
        break;
      }
    }

    // A previous core that crashed may have left its script loaded.
    callKWin(bus, "/Scripting", "org.kde.kwin.Scripting", "unloadScript", nullptr, failure, "s", pluginName.c_str());
    if (!callKWin(bus, "/Scripting", "org.kde.kwin.Scripting", "loadScript", &reply, failure, "ss",
                  scriptPath.c_str(), pluginName.c_str())) {
      fail("loadScript failed: " + failure);
      break;
    }
    int32_t id = -1;
    sd_bus_message_read(reply, "i", &id);
    sd_bus_message_unref(reply);
    reply = nullptr;
    if (id < 0) {
      fail("KWin refused the script (loadScript returned " + std::to_string(id) + ")");
      break;
    }
    loaded = true;
    const std::string objectPath = "/Scripting/Script" + std::to_string(id);
    if (!callKWin(bus, objectPath.c_str(), "org.kde.kwin.Script", "run", nullptr, failure) &&
        !callKWin(bus, "/Scripting", "org.kde.kwin.Scripting", "start", nullptr, failure)) {
      fail("running the script failed: " + failure);
      break;
    }
    logFormat("[kwin] window bridge script %s loaded (id %d, service %s)", pluginName.c_str(), id, unique);

    while (gRun.load()) {
      r = sd_bus_process(bus, nullptr);
      if (r < 0) {
        logFormat("[kwin] session bus failed (errno %d)", -r);
        break;
      }
      if (r > 0)
        continue;
      sd_bus_wait(bus, 200 * 1000);
    }
  } while (false);

  if (loaded) {
    std::string failure;
    callKWin(bus, "/Scripting", "org.kde.kwin.Scripting", "unloadScript", nullptr, failure, "s", pluginName.c_str());
  }
  std::remove(scriptPath.c_str());
  sd_bus_slot_unref(slot);
  sd_bus_flush_close_unref(bus);
  {
    std::lock_guard<std::mutex> lock(state().mutex);
    state().available = false;
    state().bridgeDone = true;
    state().report = {};
  }
  state().updated.notify_all();
}

} // namespace

void startWindowSystem()
{
  if (gRun.exchange(true))
    return;
  const char* runtime = std::getenv("XDG_RUNTIME_DIR");
  const std::string dir = runtime && *runtime ? runtime : "/tmp";
  // Fixed plugin name: a crashed core's script (still loaded in KWin and
  // calling a dead bus name) is unloaded by the next core's start.
  const std::string pluginName = "shard-window-bridge";
  const std::string scriptPath = dir + "/" + pluginName + "-" + std::to_string(getpid()) + ".js";
  if (gThread.joinable())
    gThread.join();
  auto& s = state();
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.bridgeDone = false;
  }
  gThread = std::thread(bridgeThread, pluginName, scriptPath);

  // Give the first report a moment so detection starts with real windows.
  std::unique_lock<std::mutex> lock(s.mutex);
  s.updated.wait_for(lock, std::chrono::seconds(3), [&] { return s.available || s.bridgeDone; });
}

void stopWindowSystem()
{
  gRun.store(false);
  if (gThread.joinable())
    gThread.join();
}

bool windowInfoAvailable()
{
  std::lock_guard<std::mutex> lock(state().mutex);
  return state().available;
}

std::vector<TopLevelWindow> listWindows(uint32_t pid)
{
  auto& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  std::vector<TopLevelWindow> out;
  for (const auto& window : s.report.windows)
    if (!pid || window.pid == pid)
      out.push_back(window);
  return out;
}

std::vector<uint32_t> visibleWindowPids()
{
  auto& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  std::vector<uint32_t> out;
  for (const auto& window : s.report.windows)
    if (window.pid && !window.minimized && std::find(out.begin(), out.end(), window.pid) == out.end())
      out.push_back(window.pid);
  return out;
}

uint32_t foregroundPid()
{
  std::lock_guard<std::mutex> lock(state().mutex);
  return state().report.foregroundPid;
}

bool queryWindow(uintptr_t handle, TopLevelWindow& out)
{
  auto& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  for (const auto& window : s.report.windows) {
    if (window.handle == handle) {
      out = window;
      return true;
    }
  }
  return false;
}

namespace kwin {

std::vector<Output> outputs()
{
  std::lock_guard<std::mutex> lock(state().mutex);
  return state().report.outputs;
}

} // namespace kwin

} // namespace shard::platform
