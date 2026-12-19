// Windows and displays a capture can point at, and the system events that
// invalidate captures. Implemented per platform (capture/<os>/).
//
// Called by SourceManager from its own threads with its source mutex held,
// never from the render thread.
#pragma once

#include "capture_display.h"
#include "capture_geometry.h"
#include "capture_subject.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace shard {

class CaptureRecoveryState;

namespace capture {

// Method names reported by [capture-method] logs and perf.stats
// (PerfSession.capture.method).
struct MethodNames {
  const char* desktop;     // "wgc_monitor" | "pipewire_desktop"
  const char* window;      // "wgc_window"  | "pipewire_desktop_window"
  const char* hook;        // "game_capture" | "vkcapture"
  const char* windowLabel; // the window fallback in error messages: "WGC" | "window capture"
};
const MethodNames& methodNames();

// Where Shard's settings live. Before the first source: Linux keeps the
// permission to record the desktop there, Windows needs nothing.
void setStateDirectory(const std::string& directory);

// True when recreating the window source yields a new capture session. False
// when it aliases the desktop session (Linux), so recovery skips that level.
bool windowSourceIsIndependent();
// True when recreating the hook source starts a new capture attempt (Windows
// re-injects). False when the game's connection outlives the source (Linux
// vkcapture), so recovery only re-targets it.
bool hookRecreationResets();

// HookSource::create()'s payloadDir for a core binary directory.
std::string hookPayloadDir(const std::string& coreBinDir);
// Per-user registration of the layer that lets the hook see Vulkan games.
bool registerVulkanLayer(const std::string& payloadDir, std::string& error);
void unregisterVulkanLayer(const std::string& payloadDir);

// Best visible window of subject.pid: class match (+2) and title match (+1)
// win, ties go to the larger window. 0 when the process has none.
uintptr_t findSubjectWindow(const CaptureSubject& subject);
bool windowMinimized(uintptr_t window);
// Window still exists, is visible and belongs to pid.
bool windowLiveForPid(uintptr_t window, uint32_t pid);
struct WindowIdentity {
  std::string title;
  std::string cls;
};
std::optional<WindowIdentity> windowIdentity(uintptr_t window);
std::optional<CaptureSize> windowClientSize(uintptr_t window);

// Layer crop removing the non-client frame from a window surface of
// sourceWidth x sourceHeight. clientSize is the validated client extent before
// the cosmetic caption inset. valid=false keeps the uncropped surface.
struct WindowSceneCrop {
  bool valid = false;
  uint32_t left = 0, top = 0, right = 0, bottom = 0;
  CaptureSize clientSize;
};
WindowSceneCrop windowSceneCrop(uintptr_t window, uint32_t sourceWidth, uint32_t sourceHeight);

// Display of a window subject (its window) or of the configured desktop index.
uintptr_t displayForTarget(bool windowSubject, uintptr_t window, int monitorIndex);
// Name/HDR/advanced-color state of a display from displayForTarget.
CaptureDisplayState queryCaptureDisplay(uintptr_t display);

// Process exists (a protected process that refuses queries counts as alive).
bool processAlive(uint32_t pid);

// Display power and suspend/resume notifications for the watchdog's lifetime.
// Created and destroyed on the watchdog thread.
class SystemEventSubscription {
public:
  explicit SystemEventSubscription(CaptureRecoveryState& state);
  ~SystemEventSubscription();
  SystemEventSubscription(const SystemEventSubscription&) = delete;
  SystemEventSubscription& operator=(const SystemEventSubscription&) = delete;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace capture
} // namespace shard
