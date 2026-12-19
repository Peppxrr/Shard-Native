#pragma once

#include "app.h"
#include "audio/audio_engine.h"
#include "capture/hook_source.h"
#include "capture/window_source.h"
#include "compositor/video_pipeline.h"
#include "config.h"
#include "capture_resilience.h"
#include "capture_geometry.h"
#include "capture_display.h"
#include "capture_subject.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace shard {

inline uint64_t duration_ms_now()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// Manages the capture subject: desktop capture, or for games a window capture
// with the injected Game Capture hook layered on top. The hook is preferred
// while healthy; the window capture is promoted when the hook fails. Also
// forwards the configured audio rows to the audio engine.
//
// Subject model: GameSystem selects the primary game (focus swaps between
// running games are debounced there); SourceManager only follows it. Swaps
// retarget the live sources in place, so replay history and audio continue.
class SourceManager final : private FrameObserver {
public:
  using Subject = CaptureSubject;

  SourceManager(App& app, Config& config, Events& events, audio::AudioEngine& audio);
  ~SourceManager() override;

  SourceManager(const SourceManager&) = delete;
  SourceManager& operator=(const SourceManager&) = delete;

  // (Re)create the monitor + layered game capture sources from
  // config_.capture and re-evaluate the subject. Safe to call repeatedly.
  void applyVideoSource();
  // Apply config_.audioSources to the running mix.
  void applyAudioSources();

  // Audio devices: [{id,name,isInput,isVoicemeeter}]
  nlohmann::json listDevices() const;
  // Desktop displays: [{index,name,width,height,primary}].
  nlohmann::json listMonitors() const;

  // GameSystem session callback: the primary game session changed. Switches
  // the capture subject to that game's layered WGC + game-hook sources; a
  // repeat call with the same pid refreshes the window descriptor. The request
  // is retained across capture-mode changes (screen -> auto/game).
  void setGameSubject(const std::string& exe, const std::string& name, const std::string& title,
                      const std::string& cls, uint32_t pid);
  // The primary session ended; fall back to the desktop (auto mode) or
  // nothing (game-only mode).
  void clearGameSubject();

  // The watchdog feeds live capture activity into this callback every tick;
  // main wires it to the replay ring so buffering stops (and RAM is freed)
  // ~15 s after the capture subject disappears.
  void setCaptureActivityCb(std::function<void(bool)> cb) { captureActivityCb_ = std::move(cb); }

  void startWatchdog();
  void stopWatchdog();

  // Drop every video layer and source (before shutdown or a video reset).
  void releaseAll();
  CaptureSize captureSize() const;
  // Outputs/watchdog stopped by the caller. Keep live capture sessions intact
  // while changing the canvas and fitting the layers to it.
  bool resizeCanvas(CaptureSize size);
  // Consumed on the RPC/main lifecycle thread; never reset outputs in a render
  // callback or the watchdog (which the reset must join).
  bool consumeVideoRecoveryRequest();

  // Current capture subject (RPC thread reads this for state.get).
  Subject subject() const
  {
    std::lock_guard<std::mutex> lock(sourceMutex_);
    return subject_;
  }

  // Active capture method and why it is active, for diagnostics.
  struct CaptureStatus {
    std::string subject = "none"; // monitor | game | none
    std::string name;
    uint32_t pid = 0;
    std::string method = "none"; // game_capture | wgc_window | wgc_monitor | none
    std::string reason;
    uint32_t hookWidth = 0;
    uint32_t hookHeight = 0;
    std::string hookApi;  // "" = unknown
    std::string hookMode; // "shared_texture" | "shared_memory" | ""
  };
  CaptureStatus captureStatus() const;

private:
  void watchdogLoop();
  static bool pidAlive(uint32_t pid);
  // Requires sourceMutex_ held.
  void applySubjectLocked();
  void setWindowTargetLocked(const Subject& s);
  // `target` stretches the layer into that canvas rectangle instead of fitting it.
  void fillFrame(Scene::LayerId item, const VideoSource* source, LayerCrop crop = {},
                 const CaptureRect* target = nullptr);
  // Crop the full WGC surface at the scene layer. Invalid Win32 geometry
  // deliberately falls back to the uncropped live surface. While the hook is
  // the visible top layer, WGC is confined to the hook's rectangle so it never
  // shows in the hook's letterbox bars.
  void fillWindowFrameLocked();
  void retryMonitorCaptureLocked();
  // Displays come and go: look the chosen one up again before showing it.
  // True when the capture moved to another one.
  bool aimMonitorLocked();
  void showMonitorLocked(bool visible);
  // Start a new window capture session on the subject's current window.
  void retryWindowCaptureLocked();
  // Clear a latched hook failure and try to attach again.
  void retryGameCaptureLocked();
  void createGameCaptureLocked();
  void createWindowCaptureLocked();
  void refreshTargetWindowLocked();
  void refreshCaptureDisplayLocked(uint64_t nowMs);
  // Re-apply the game_capture 10-bit color-space hint when the target display
  // changes between SDR and HDR. The hook source is not recreated.
  void refreshHookWindowLocked();
  void applyMinimizedLayersLocked(bool minimized, bool hookRejected);
  void setDesktopFallbackLocked(bool on);
  void applyRememberedHookRejectionLocked();
  void applyHookColorSpaceLocked();
  std::string colorDiagnosticsLocked() const;
  void recreateGameCaptureLocked();
  void recreateWindowCaptureLocked();
  void applyVideoSourceLocked();
  void logRecoveryLocked(const char* reason, const char* action, int level, uint64_t nowMs);
  void repairSceneLocked();
  void recoverCaptureLocked(bool eligible, bool monitor, uint64_t nowMs);
  std::string probeDiagnosticsLocked(uint64_t nowMs) const;
  void resetFrameProbeLocked();
  void emitSubjectChanged();
  void removeVideoSources();

  // FrameObserver (render thread): content probes twice a second.
  bool due(int64_t nowUs) override;
  void onFrame(Compositor& compositor, int64_t nowUs) override;

  // Logs [capture-method] whenever the selected method or its reason changes.
  void noteCaptureMethodLocked(const char* method, const std::string& reason);

  App& app_;
  Config& config_;
  Events& events_;
  audio::AudioEngine& audio_;

  // Capture sources + scene items. Hook is the primary game backend (top
  // layer); WGC window_capture is the fallback beneath it. When the hook is
  // producing frames its texture covers the fallback; when the hook is not
  // ready the fallback's WGC frames are exposed. This ordering survives
  // minimization: WGC draws nothing while iconic, hook keeps updating. A
  // rejected hook is not rendered while minimized (captureSubjectLayers).
  std::shared_ptr<WindowSource> monitorSource_;
  Scene::LayerId monitorItem_ = 0;
  uintptr_t monitorDisplay_ = 0;
  std::shared_ptr<HookSource> gameSource_; // primary, top
  Scene::LayerId gameItem_ = 0;
  std::shared_ptr<WindowSource> windowSource_; // fallback, below the hook
  Scene::LayerId windowItem_ = 0;
  CaptureSize windowClientSize_; // Validated client geometry before cosmetic caption inset.

  Subject subject_; // what is currently captured/shown
  Subject requestedGame_; // GameSystem's current primary game, independent of mode

  // Hook-primary health + retry state. Verified black hook output can promote
  // WGC even while the hook still reports texture dimensions.
  std::chrono::steady_clock::time_point captureHealthyAt_{};
  std::chrono::steady_clock::time_point lastWindowRetry_{};
  std::chrono::steady_clock::time_point lastHookRetry_{};
  int hookRetryCount_ = 0;
  int wgcRetryCount_ = 0;
  bool windowNoFramesReported_ = false;
  bool windowSuppressedForMinimize_ = false;
  // A rejected hook's texture is not rendered while the target is minimized
  // (captureSubjectLayers); the source stays enabled otherwise.
  bool hookSuppressedForMinimize_ = false;
  // Retry/recreate actions taken while CaptureBackendHealth rejects the hook,
  // bounded by kRejectedHookRetries; reset by a new subject or a healthy hook.
  int rejectedHookRetries_ = 0;
  bool rejectedHookRetriesExhausted_ = false;
  CaptureHookRejectionMemory hookRejectionMemory_;
  // Auto mode: the desktop layer is raised over a minimized game that shows
  // no frames. The subject stays the game.
  CaptureMinimizedDesktopFallback minimizedDesktopFallback_;
  bool desktopFallbackForMinimize_ = false;
  // The hook latched another (smaller) window of the subject's process; WGC
  // stays selected until the hook reports the target window again.
  bool hookOnSecondaryWindow_ = false;
  // Which backend is currently exposed (scene layer order). Not persisted.
  enum class ActiveBackend { None, Hook, Wgc } activeBackend_ = ActiveBackend::None;
  // All probe state is under sourceMutex_; the render thread only tries to
  // take it and skips a sample otherwise.
  static constexpr int kProbePrimary = 0; // hook, or the desktop
  static constexpr int kProbeWindow = 1;
  static constexpr int kProbeScene = 2;
  CaptureBackendHealth backendHealth_;
  bool probeHookPending_ = false;
  bool probeWindowPending_ = false;
  bool probeScenePending_ = false;
  uint64_t lastProbeMs_ = 0;
  CaptureFrameObservation hookObservation_;
  CaptureFrameObservation windowObservation_;
  CaptureFrameObservation monitorObservation_;
  CaptureFrameObservation sceneObservation_;
  CaptureHealthRecovery healthRecovery_;
  bool videoRecoveryRequested_ = false;
  uint64_t lastRecoveryMs_ = 0;
  uint64_t lastDeviceRecoveryMs_ = 0;
  CaptureDiagnosticSchedule diagnosticSchedule_;
  uint64_t lastHookActionMs_ = 0;
  uint64_t lastWindowActionMs_ = 0;
  std::string lastHookAction_ = "none";
  std::string lastWindowAction_ = "none";
  uintptr_t targetWindow_ = 0;
  std::string captureMethod_ = "none";
  std::string captureMethodReason_;
  CaptureDisplayState captureDisplay_;
  uintptr_t captureDisplayWindow_ = 0;
  uint64_t lastDisplayQueryMs_ = 0;
  std::optional<bool> hookColorSpaceHdr_; // last value applied to gameSource_
  std::function<void(bool)> captureActivityCb_;

  std::thread watchdogThread_;
  std::atomic<bool> watchdogRun_{false};
  mutable std::mutex sourceMutex_;
};

} // namespace shard
