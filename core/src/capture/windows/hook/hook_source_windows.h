// Windows Game Capture: attaches the signed OBS graphics hook to a game and
// hands its images to the compositor.
//
// A control thread owned by the source does everything that can block: finding
// the window, launching the inject helper, opening kernel objects and shared
// textures. It sleeps on the hook's events and wakes by itself only for
// retries and the 2 Hz liveness check. The render thread takes the finished
// surface with a try_lock.
#pragma once

#include "capture/hook_source.h"
#include "capture/windows/cursor_capture.h"
#include "capture/windows/hook/hook_handle.h"
#include "capture/windows/hook/hook_objects.h"
#include "capture/windows/hook/hook_offsets.h"
#include "capture/windows/hook/hook_payload.h"
#include "capture/windows/hook/hook_pipe.h"
#include "capture/windows/hook/hook_policy.h"
#include "capture/windows/hook/hook_surface.h"
#include "capture/windows/hook/hook_window.h"
#include "gpu/windows/d3d11_device.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace shard::hook {

struct HookOptions {
  // Copy through system memory even when textures could be shared ("SLI
  // compatibility" in OBS). The app never sets it; tests do.
  bool forceSharedMemory = false;
  HookTiming timing;
  // Where the graphics offsets come from; graphicsOffsets() when empty.
  std::function<OffsetsStatus(bool is64Bit)> offsets;
};

class WindowsHookSource final : public HookSource {
public:
  WindowsHookSource(gpu::D3D11Device& device, std::shared_ptr<HookPayload> payload, HookOptions options = {});
  ~WindowsHookSource() override;

  // VideoSource
  CaptureSize size() const override;
  void renderTick(int64_t nowUs) override;
  bool acquire(SourceFrame& frame) override;
  void releaseGpu() override;

  // HookSource
  void setTarget(const CaptureSubject& subject) override;
  void retry() override;
  void setDisplayHdr(bool hdr) override { displayHdr_ = hdr; }
  void setOutputFrameRate(uint32_t fpsNum, uint32_t fpsDen) override;
  std::optional<uintptr_t> hookedWindow() const override;
  HookFacts facts() const override;
  std::string unavailableReason(uint32_t pid) const override;

  // Inject helpers started so far: zero for a game that already had the hook.
  uint32_t helperLaunches() const { return helperLaunches_; }

private:
  // The process being attached to, from the moment its window was found.
  struct Target {
    TargetWindow window;
    UniqueHandle process;
    TargetObjects objects;
    ProcessKey key;
    std::string exe;
    bool is64Bit = true;
  };
  // What the render thread needs of a capture.
  struct Capture {
    std::shared_ptr<HookSurface> surface;
    HWND window = nullptr; // whose swap chain is captured
    uint32_t pid = 0;
  };

  // ---- control thread
  void run();
  void takeCommands(int64_t nowMs);
  void step(int64_t nowMs);
  bool openTarget(int64_t nowMs);
  void tryAttach(int64_t nowMs);
  // The offsets for the target, or nullopt when attaching has to wait.
  std::optional<GraphicsOffsets> offsetsForTarget(int64_t nowMs);
  void launchHelper(int64_t nowMs);
  bool attach(int64_t nowMs, UniqueHandle restartEvent, const GraphicsOffsets& offsets);
  void openCapture(int64_t nowMs);
  // The target's textures cannot be opened on our GPU.
  void textureNotShareable(int64_t nowMs, const std::string& error);
  void readHookLog();
  void onHelperExit(int64_t nowMs);
  void checkAlive(int64_t nowMs);
  void writeFrameInterval();
  // Frees the hook for the next client and forgets the target.
  void detach();
  bool publish(std::shared_ptr<HookSurface> surface, HWND window);
  void setUnavailable(uint32_t pid, const char* reason);
  // Logs a failure once per target until something else happens; retries of a
  // target that stays unavailable would otherwise repeat it every few seconds.
  void logFailure(const std::string& message);

  const std::shared_ptr<HookPayload> payload_;
  const HookOptions options_;
  UniqueHandle wake_; // auto-reset

  // Commands from the control interface to the control thread.
  std::mutex commandMutex_;
  CaptureSubject requested_;
  uint64_t requestedSerial_ = 0; // counts targets that are another process
  bool targetChanged_ = false;
  bool retryRequested_ = false;
  bool stopping_ = false;

  // Control thread only.
  CaptureSubject subject_;
  uint64_t subjectSerial_ = 0;
  AttachSchedule schedule_;
  HelperGate gate_;
  SharedMemoryFallback sharedMemory_;
  UniqueHandle helper_;
  std::optional<Target> target_;
  UniqueHandle keepalive_, restart_, stop_, init_, ready_;
  UniqueHandle hookInfoMap_;
  MappedView hookInfo_;
  HookPipe pipe_;
  bool attached_ = false;
  bool capturing_ = false;
  int64_t attachedMs_ = 0;
  int64_t nextAliveCheckMs_ = 0;
  std::string lastFailure_;

  // Control thread <-> render thread. Held for pointer exchanges only.
  std::mutex stateMutex_;
  Microsoft::WRL::ComPtr<ID3D11Device> gpuDevice_;
  Capture published_;
  uint64_t publishedSerial_ = 0; // bumped on every change of published_
  uint64_t targetSerial_ = 0;    // a surface of an older target is never published
  std::atomic<bool> reopenSurface_{false};

  // Any thread.
  std::atomic<uint64_t> size_{0};         // width << 32 | height
  std::atomic<uint32_t> hookedWindow_{0}; // truncated HWND
  std::atomic<uint64_t> frameRate_{uint64_t{60} << 32 | 1};
  std::atomic<bool> displayHdr_{false};
  std::atomic<uint32_t> helperLaunches_{0};
  mutable std::mutex factsMutex_;
  HookFacts facts_;
  uint32_t unavailablePid_ = 0;
  std::string unavailableReason_;

  // Render thread only.
  void updateCursor(int64_t nowUs);
  gpu::D3D11Device& device_;
  Capture current_;
  uint64_t currentSerial_ = 0;
  uint64_t frameSerial_ = 0;
  int64_t tickUs_ = 0;
  CursorCapture cursor_;
  CursorOverlay cursorOverlay_;
  bool targetForeground_ = false;
  int64_t foregroundCheckUs_ = 0;

  std::thread thread_; // last: starts when everything else exists
};

} // namespace shard::hook
