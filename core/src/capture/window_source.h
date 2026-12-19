// Desktop and window capture through the OS compositor.
// Windows: Windows.Graphics.Capture (capture/windows/wgc_source.cpp).
// Linux: xdg-desktop-portal ScreenCast; one portal session serves both roles
// because a portal cannot address another process' window.
#pragma once

#include "capture/video_source.h"
#include "gpu/device.h"

#include <cstdint>
#include <memory>
#include <string>

namespace shard {

class WindowSource : public VideoSource {
public:
  static std::unique_ptr<WindowSource> create(gpu::Device& device);

  // ---- control
  // Capture a window (0 = nothing yet) or a display. Keeps a live session on
  // the same target.
  virtual void captureWindow(uintptr_t window) = 0;
  virtual void captureDisplay(uintptr_t display) = 0;
  // Replace the session on the current target, also when it looks alive.
  virtual void restart() = 0;

  // ---- any thread
  // Window of the running session; 0 without one.
  virtual uintptr_t capturedWindow() const = 0;
  // Why there is no picture, as a reason for capture.method; "" when only the
  // first frame is missing. Linux: what became of the screen sharing request.
  virtual std::string unavailableReason() const { return {}; }
};

} // namespace shard
