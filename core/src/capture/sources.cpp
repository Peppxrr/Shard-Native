// Ported from the old core/src/sources.cpp: the selection, health and recovery
// policy is unchanged, and libobs sources and scene items became VideoSource
// and Scene layers.
#include "capture/sources.h"

#include "capture/capture_targets.h"
#include "capture_resilience.h"
#include "log.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace shard {

namespace {

bool subjectWindowMinimized(const CaptureSubject& subject)
{
  return capture::windowMinimized(capture::findSubjectWindow(subject));
}

} // namespace

SourceManager::SourceManager(App& app, Config& config, Events& events, audio::AudioEngine& audio)
    : app_(app), config_(config), events_(events), audio_(audio)
{
}

SourceManager::~SourceManager()
{
  stopWatchdog();
  removeVideoSources();
}

// ---------------------------------------------------------------- video ----

void SourceManager::removeVideoSources()
{
  resetFrameProbeLocked();
  for (Scene::LayerId* item : {&monitorItem_, &gameItem_, &windowItem_}) {
    if (*item) app_.scene().remove(*item);
    *item = 0;
  }
  monitorSource_.reset();
  gameSource_.reset();
  windowSource_.reset();
  windowClientSize_ = {};
}

void SourceManager::releaseAll()
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  removeVideoSources();
}


void SourceManager::applyVideoSource()
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  healthRecovery_.resetEvidence();
  videoRecoveryRequested_ = false;
  applyVideoSourceLocked();
}

void SourceManager::applyVideoSourceLocked()
{
  removeVideoSources();

  // Bottom to top: desktop, WGC window, hook. The hook is preferred while
  // healthy and covers the window capture, which keeps running underneath so it
  // can take over without waiting for a new session. The watchdog raises the
  // window layer above a hook that delivers an opaque broken picture.
  // Layers start hidden, so no session is opened before its target is known.
  if (gpu::Device* device = app_.device()) {
    monitorSource_ = WindowSource::create(*device);
    if (monitorSource_) {
      monitorItem_ = app_.scene().add(monitorSource_);
      app_.scene().setVisible(monitorItem_, false);
      monitorDisplay_ = 0;
      aimMonitorLocked();
    }
  }
  createWindowCaptureLocked();
  createGameCaptureLocked();

  if (!monitorSource_ && !windowSource_ && !gameSource_) {
    events_.emit("error", {{"code", "CAPTURE_INIT_FAILED"}, {"message", "Could not create capture sources"}});
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  captureHealthyAt_ = now;
  lastWindowRetry_ = now;
  lastHookRetry_ = now;
  hookRetryCount_ = 0;
  wgcRetryCount_ = 0;
  lastHookAction_ = "none";
  lastHookActionMs_ = 0;
  lastWindowAction_ = "none";
  lastWindowActionMs_ = 0;
  windowNoFramesReported_ = false;
  windowSuppressedForMinimize_ = false;
  hookSuppressedForMinimize_ = false;
  app_.scene().setRendered(gameItem_, true);
  rejectedHookRetries_ = 0;
  rejectedHookRetriesExhausted_ = false;
  minimizedDesktopFallback_.reset();
  setDesktopFallbackLocked(false);
  hookOnSecondaryWindow_ = false;
  activeBackend_ = ActiveBackend::None;

  // Re-evaluate the subject for the current mode. GameSystem's primary game
  // survives screen-mode periods, so returning to auto/game resumes it.
  const std::string mode = config_.read(&Config::capture).mode;
  if (mode == "screen") {
    subject_ = Subject{Subject::Kind::Monitor, "", "", "", "Desktop", 0};
  } else if (requestedGame_.kind == Subject::Kind::Window && pidAlive(requestedGame_.pid)) {
    if (subject_.pid != requestedGame_.pid) targetWindow_ = 0;
    subject_ = requestedGame_;
  } else if (mode == "auto") {
    subject_ = Subject{Subject::Kind::Monitor, "", "", "", "Desktop", 0};
  } else {
    subject_ = Subject{};
  }
  applySubjectLocked();
  emitSubjectChanged();
}

void SourceManager::createWindowCaptureLocked()
{
  gpu::Device* device = app_.device();
  if (!device) return;
  windowSource_ = WindowSource::create(*device);
  if (!windowSource_) return;
  windowItem_ = app_.scene().add(windowSource_);
  app_.scene().setVisible(windowItem_, false);
}

void SourceManager::createGameCaptureLocked()
{
  gpu::Device* device = app_.device();
  if (!device) return;
  // Null when the signed payload failed verification; WGC then does the work.
  gameSource_ = HookSource::create(*device, capture::hookPayloadDir(config_.coreBinDir));
  if (!gameSource_) return;
  // Changing the frame rate resets the pipeline, which lands here again.
  gameSource_->setOutputFrameRate(static_cast<uint32_t>(config_.video.fps), 1);
  gameItem_ = app_.scene().add(gameSource_);
  // The display query is throttled, so a rebuilt hook takes the known state now
  // rather than reading an HDR10 game as sRGB until the next one.
  hookColorSpaceHdr_ = false;
  gameSource_->setDisplayHdr(false);
  applyHookColorSpaceLocked();
}

bool SourceManager::pidAlive(uint32_t pid)
{
  if (pid == 0)
    return false;
  return capture::processAlive(pid);
}

CaptureSize SourceManager::captureSize() const
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  if (subject_.kind == Subject::Kind::Monitor)
    return monitorSource_ ? monitorSource_->size() : CaptureSize{};
  if (subject_.kind != Subject::Kind::Window) return {};
  if (activeBackend_ == ActiveBackend::Hook) return gameSource_ ? gameSource_->size() : CaptureSize{};
  if (!windowSource_ || subjectWindowMinimized(subject_)) return {};
  const CaptureSize size = windowSource_->size();
  if (!size.valid()) return {};
  if (windowClientSize_.valid()) return windowClientSize_;
  const LayerCrop crop = app_.scene().state(windowItem_).crop;
  const uint32_t horizontal = crop.left + crop.right, vertical = crop.top + crop.bottom;
  return size.width > horizontal && size.height > vertical
      ? CaptureSize{size.width - horizontal, size.height - vertical} : CaptureSize{};
}

bool SourceManager::resizeCanvas(CaptureSize size)
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  const CaptureSize previous{app_.baseWidth(), app_.baseHeight()};
  if (!app_.resetVideo(size.width, size.height)) {
    // Keep an encoder-rejected size from leaving the video mix unavailable.
    app_.resetVideo(previous.width, previous.height);
    return false;
  }
  fillFrame(monitorItem_, monitorSource_.get());
  fillFrame(gameItem_, gameSource_.get());
  fillWindowFrameLocked();
  return true;
}

void SourceManager::refreshTargetWindowLocked()
{
  const uintptr_t identity = capture::findSubjectWindow(subject_);
  if (!identity || capture::windowMinimized(identity)) return;
  if (identity == targetWindow_) return;
  const bool replaced = targetWindow_ != 0;
  targetWindow_ = identity;
  if (!replaced) return;
  // Launchers/splash screens can replace the HWND without changing PID,
  // title or class. The old hook texture can remain acquired indefinitely.
  if (const auto names = capture::windowIdentity(identity)) {
    subject_.title = names->title;
    subject_.cls = names->cls;
  }
  logRecoveryLocked("target_window_replaced", "recreate_game_and_wgc", 2, duration_ms_now());
  healthRecovery_.resetEvidence();
  resetFrameProbeLocked();
  recreateGameCaptureLocked();
  recreateWindowCaptureLocked();
  setWindowTargetLocked(subject_);
  logFormat("capture: game window replaced for pid=%lu; reacquiring capture",
            static_cast<unsigned long>(subject_.pid));
}

void SourceManager::refreshHookWindowLocked()
{
  const std::optional<uintptr_t> hooked = gameSource_ ? gameSource_->hookedWindow() : std::nullopt;
  const uintptr_t hookedWindow = hooked.value_or(0);
  const auto area = [](uintptr_t window) -> uint64_t {
    const auto size = window ? capture::windowClientSize(window) : std::nullopt;
    return size ? uint64_t{size->width} * size->height : 0;
  };
  const bool secondary = hookedWindow && targetWindow_ && hookedWindow != targetWindow_ &&
                         captureHookOnSecondaryWindow(hookedWindow, targetWindow_, area(hookedWindow),
                                                      area(targetWindow_));
  if (secondary == hookOnSecondaryWindow_) return;
  hookOnSecondaryWindow_ = secondary;
  logFormat("[GC] ts_ms=%llu stage=HookWindow pid=%lu target_hwnd=0x%llx hooked_hwnd=0x%llx secondary=%s",
            static_cast<unsigned long long>(duration_ms_now()), static_cast<unsigned long>(subject_.pid),
            static_cast<unsigned long long>(targetWindow_), static_cast<unsigned long long>(hookedWindow),
            secondary ? "true" : "false");
}

void SourceManager::applyMinimizedLayersLocked(bool minimized, bool hookRejected)
{
  const CaptureSubjectLayers layers = captureSubjectLayers(minimized, hookRejected);
  const bool changed = windowSuppressedForMinimize_ != !layers.wgc || hookSuppressedForMinimize_ != !layers.hook;
  windowSuppressedForMinimize_ = !layers.wgc;
  hookSuppressedForMinimize_ = !layers.hook;
  if (windowItem_ && app_.scene().state(windowItem_).visible != layers.wgc)
    app_.scene().setVisible(windowItem_, layers.wgc);
  // Disable rendering rather than hiding the scene item: a hidden game_capture
  // stops capturing, which would drop the hook and the hooked-window evidence
  // that keeps a secondary-window hook rejected.
  app_.scene().setRendered(gameItem_, layers.hook);
  if (!changed) return;
  logFormat("[GC] ts_ms=%llu stage=MinimizedLayers minimized=%s hook_rejected=%s hook_visible=%s wgc_visible=%s pid=%lu",
            static_cast<unsigned long long>(duration_ms_now()), minimized ? "true" : "false",
            hookRejected ? "true" : "false", layers.hook ? "true" : "false", layers.wgc ? "true" : "false",
            static_cast<unsigned long>(subject_.pid));
}

void SourceManager::setDesktopFallbackLocked(bool on)
{
  if (desktopFallbackForMinimize_ == on) return;
  desktopFallbackForMinimize_ = on;
  if (monitorItem_) {
    // Raise the desktop over the game layers rather than disabling the hook:
    // a disabled source renders nothing, so its probe could not see it recover.
    if (on) app_.scene().moveToTop(monitorItem_);
    showMonitorLocked(on || subject_.kind == Subject::Kind::Monitor);
    fillFrame(monitorItem_, monitorSource_.get());
  }
  logFormat("[GC] ts_ms=%llu stage=MinimizedDesktopFallback active=%s pid=%lu",
            static_cast<unsigned long long>(duration_ms_now()), on ? "true" : "false",
            static_cast<unsigned long>(subject_.pid));
}

void SourceManager::applyRememberedHookRejectionLocked()
{
  hookRejectionMemory_.prune([this](uint32_t pid) { return pidAlive(pid); });
  if (subject_.kind != Subject::Kind::Window || !targetWindow_) return;
  const auto kind = hookRejectionMemory_.find(subject_.pid, subject_.exe, targetWindow_);
  if (kind == CaptureBackendHealth::Rejection::None) return;
  backendHealth_.rememberRejection(kind, duration_ms_now());
  rejectedHookRetries_ = kRejectedHookRetries;
  rejectedHookRetriesExhausted_ = true;
  logFormat("[GC] ts_ms=%llu stage=HookRejectionRemembered pid=%lu hwnd=0x%llx reason=%s",
            static_cast<unsigned long long>(duration_ms_now()), static_cast<unsigned long>(subject_.pid),
            static_cast<unsigned long long>(targetWindow_), backendHealth_.rejectionReason());
}

void SourceManager::applyHookColorSpaceLocked()
{
  if (!gameSource_) {
    hookColorSpaceHdr_.reset();
    return;
  }
  // A failed display query is unknown, not SDR. Keep the last working hint
  // rather than misreading a PQ surface as sRGB on a transient API failure.
  if (!captureDisplay_.hdr.has_value())
    return;
  const bool hdr = *captureDisplay_.hdr;
  if (hookColorSpaceHdr_.has_value() && *hookColorSpaceHdr_ == hdr)
    return;
  gameSource_->setDisplayHdr(hdr);
  hookColorSpaceHdr_ = hdr;
}

void SourceManager::refreshCaptureDisplayLocked(uint64_t nowMs)
{
  if (subject_.kind == Subject::Kind::None) {
    captureDisplay_ = {};
    captureDisplayWindow_ = 0;
    lastDisplayQueryMs_ = 0;
    applyHookColorSpaceLocked();
    return;
  }
  captureDisplayWindow_ = 0;
  if (subject_.kind == Subject::Kind::Window) {
    captureDisplayWindow_ = windowSource_ ? windowSource_->capturedWindow() : 0;
    if (!captureDisplayWindow_) captureDisplayWindow_ = targetWindow_;
  }
  const uintptr_t monitor = capture::displayForTarget(subject_.kind == Subject::Kind::Window,
      captureDisplayWindow_, config_.capture.monitor);
  if (monitor == captureDisplay_.monitor && lastDisplayQueryMs_ && nowMs - lastDisplayQueryMs_ < 5000) return;
  captureDisplay_ = capture::queryCaptureDisplay(monitor);
  lastDisplayQueryMs_ = nowMs;
  applyHookColorSpaceLocked();
  // WGC surfaces are always BGRA8, so moving between displays or toggling HDR
  // never changes their format; no source or output needs a reset.
}

std::string SourceManager::colorDiagnosticsLocked() const
{
  const auto state = [](std::optional<bool> value) { return value ? (*value ? "true" : "false") : "unknown"; };
  std::ostringstream line;
  line << " target_monitor_hwnd=0x" << std::hex << captureDisplayWindow_ << std::dec
       << " target_monitor=" << captureDisplay_.name
       << " target_monitor_hdr=" << state(captureDisplay_.hdr)
       << " target_monitor_advanced_color=" << state(captureDisplay_.advancedColor)
       << " hook_rgb10a2_space=" << (!gameSource_ ? "n/a" : hookColorSpaceHdr_.value_or(false) ? "2100pq" : "srgb")
       << " output_color_space=Rec709/SDR";
  return line.str();
}

void SourceManager::applySubjectLocked()
{
  const bool showMonitor = subject_.kind == Subject::Kind::Monitor;
  const bool showGame = subject_.kind == Subject::Kind::Window;
  if (showGame) {
    setWindowTargetLocked(subject_);
    targetWindow_ = capture::findSubjectWindow(subject_);
    applyRememberedHookRejectionLocked();
  } else {
    // The hook lets go of the game, and cannot end up in another program that
    // gets the same process id later.
    if (gameSource_) gameSource_->setTarget(subject_);
    minimizedDesktopFallback_.reset();
    setDesktopFallbackLocked(false);
  }
  lastDisplayQueryMs_ = 0;
  refreshCaptureDisplayLocked(duration_ms_now());
  if (monitorItem_) {
    showMonitorLocked(showMonitor);
    fillFrame(monitorItem_, monitorSource_.get());
  }
  if (gameItem_) {
    app_.scene().setVisible(gameItem_, showGame);
    fillFrame(gameItem_, gameSource_.get());
  }
  if (windowItem_) {
    app_.scene().setVisible(windowItem_, showGame);
    fillWindowFrameLocked();
  }
}

// Fit a capture to the canvas without cropping its visible content. The window
// capture passes a validated crop that removes only the non-client frame.
void SourceManager::fillFrame(Scene::LayerId item, const VideoSource* source, LayerCrop crop, const CaptureRect* target)
{
  if (!item || !source) return;
  const CaptureSize size = source->size();
  if (!size.valid()) {
    app_.scene().setTransform(item, {}, {}); // fitted to the first frame when it arrives
    return;
  }
  if (crop.left + crop.right >= size.width || crop.top + crop.bottom >= size.height) crop = {};
  const uint32_t width = size.width - crop.left - crop.right, height = size.height - crop.top - crop.bottom;
  app_.scene().setTransform(item, crop, target && target->width > 0 && target->height > 0 ? *target
      : captureFitRect(width, height, static_cast<float>(app_.baseWidth()), static_cast<float>(app_.baseHeight())));
}

void SourceManager::fillWindowFrameLocked()
{
  LayerCrop sceneCrop;
  windowClientSize_ = {};
  if (windowItem_ && windowSource_ && subject_.kind == Subject::Kind::Window) {
    const CaptureSize size = windowSource_->size();
    const capture::WindowSceneCrop crop =
        capture::windowSceneCrop(capture::findSubjectWindow(subject_), size.width, size.height);
    if (crop.valid) {
      sceneCrop = {crop.left, crop.top, crop.right, crop.bottom};
      windowClientSize_ = crop.clientSize;
    }
  }
  // The hook (opaque, on top) is fitted to its own aspect ratio. When that
  // differs from WGC's surface (e.g. a 4:3 game presented stretched on a 16:9
  // window), a full-canvas WGC layer would show through the hook's letterbox
  // bars as a second, stretched copy of the game. Keep WGC under the hook.
  const CaptureSize hook = gameSource_ ? gameSource_->size() : CaptureSize{};
  const LayerState hookLayer = app_.scene().state(gameItem_);
  const bool underHook = activeBackend_ == ActiveBackend::Hook && gameItem_ && hook.valid() &&
                         hookLayer.visible && hookLayer.rendered;
  const CaptureRect hookRect = underHook
      ? captureFitRect(hook.width, hook.height, static_cast<float>(app_.baseWidth()), static_cast<float>(app_.baseHeight()))
      : CaptureRect{};
  fillFrame(windowItem_, windowSource_.get(), sceneCrop, underHook ? &hookRect : nullptr);
}

void SourceManager::setWindowTargetLocked(const Subject& s)
{
  windowClientSize_ = {};
  if (!windowSource_ && !gameSource_)
    return;
  resetFrameProbeLocked();
  if (windowSource_) windowSource_->captureWindow(capture::findSubjectWindow(s));
  if (gameSource_) gameSource_->setTarget(s);

  const auto now = std::chrono::steady_clock::now();
  captureHealthyAt_ = now;
  lastWindowRetry_ = now;
  lastHookRetry_ = now;
  hookRetryCount_ = 0;
  wgcRetryCount_ = 0;
  lastHookAction_ = "none";
  lastHookActionMs_ = 0;
  lastWindowAction_ = "none";
  lastWindowActionMs_ = 0;
  windowNoFramesReported_ = false;
  windowSuppressedForMinimize_ = false;
  hookSuppressedForMinimize_ = false;
  app_.scene().setRendered(gameItem_, true);
  rejectedHookRetries_ = 0;
  rejectedHookRetriesExhausted_ = false;
  minimizedDesktopFallback_.reset();
  setDesktopFallbackLocked(false);
  hookOnSecondaryWindow_ = false;
  activeBackend_ = ActiveBackend::None;
}

void SourceManager::recreateGameCaptureLocked()
{
  // Retrying the same target does not drop a texture that was already acquired.
  // Recreate only the failed hook, leaving WGC and audio uninterrupted.
  // Backends whose game connection outlives the source only get a re-target.
  if (!capture::hookRecreationResets()) {
    retryGameCaptureLocked();
    return;
  }
  probeHookPending_ = false;
  hookObservation_ = {};
  if (gameItem_) {
    app_.scene().remove(gameItem_);
    gameItem_ = 0;
  }
  gameSource_.reset();
  createGameCaptureLocked();
  if (gameSource_) {
    app_.scene().setRendered(gameItem_, !hookSuppressedForMinimize_);
    gameSource_->setTarget(subject_); // a new source knows no game yet
    fillFrame(gameItem_, gameSource_.get());
  }
  if (windowItem_) app_.scene().moveToTop(windowItem_);
  activeBackend_ = windowItem_ ? ActiveBackend::Wgc : ActiveBackend::None;
  fillWindowFrameLocked();
  lastHookAction_ = "recreate";
  lastHookActionMs_ = duration_ms_now();
  logFormat("capture: recreated stalled game hook for pid=%lu; keeping WGC fallback",
            static_cast<unsigned long>(subject_.pid));
}

void SourceManager::recreateWindowCaptureLocked()
{
  probeWindowPending_ = false;
  windowObservation_ = {};
  if (windowItem_) app_.scene().remove(windowItem_);
  windowItem_ = 0;
  windowSource_.reset();
  createWindowCaptureLocked();
  retryWindowCaptureLocked();
  if (windowItem_) app_.scene().setVisible(windowItem_, !windowSuppressedForMinimize_);
  fillWindowFrameLocked();
  if (activeBackend_ == ActiveBackend::Hook && gameItem_)
    app_.scene().moveToTop(gameItem_);
  lastWindowAction_ = "recreate";
  lastWindowActionMs_ = duration_ms_now();
}

void SourceManager::resetFrameProbeLocked()
{
  backendHealth_ = {};
  probeHookPending_ = probeWindowPending_ = probeScenePending_ = false;
  lastProbeMs_ = 0;
  hookObservation_ = windowObservation_ = monitorObservation_ = sceneObservation_ = {};
  diagnosticSchedule_.reset();
}

bool SourceManager::due(int64_t nowUs)
{
  // Never block the render thread on a watchdog source update or teardown.
  std::unique_lock<std::mutex> lock(sourceMutex_, std::try_to_lock);
  return lock && subject_.kind != Subject::Kind::None && static_cast<uint64_t>(nowUs) / 1000 - lastProbeMs_ >= 500;
}

void SourceManager::onFrame(Compositor& compositor, int64_t nowUs)
{
  std::unique_lock<std::mutex> lock(sourceMutex_, std::try_to_lock);
  if (!lock || subject_.kind == Subject::Kind::None) return;
  const uint64_t now = static_cast<uint64_t>(nowUs) / 1000;
  const uint64_t stagedMs = lastProbeMs_;
  lastProbeMs_ = now;
  // A minimized target has no WGC surface, and the composed output may be the
  // auto-mode desktop. Keep observing only the hook, which can keep presenting
  // while minimized; its observations decide the desktop fallback. A sample
  // with unknown WGC can never create a new hook rejection.
  const bool window = subject_.kind == Subject::Kind::Window;
  const bool minimizedWindow = window && windowSuppressedForMinimize_;
  if (minimizedWindow) {
    probeWindowPending_ = probeScenePending_ = false;
    windowObservation_ = sceneObservation_ = {};
  }

  // Read the previous sample: the GPU had half a second to finish a tiny copy,
  // so nothing waits here.
  const auto read = [&](int slot, bool pending, CaptureFrameObservation& observation) {
    // A scheduling or sleep gap must not relabel an old frame as fresh.
    if (!pending || !stagedMs || now - stagedMs > 1500) return;
    compositor.readProbe(slot, [&](const uint8_t* pixels, uint32_t stride) {
      observation.observePixels(pixels, Compositor::kProbeWidth, Compositor::kProbeHeight, stride, stagedMs);
    });
  };
  read(kProbePrimary, probeHookPending_, window ? hookObservation_ : monitorObservation_);
  if (window) read(kProbeWindow, probeWindowPending_, windowObservation_);
  read(kProbeScene, probeScenePending_, sceneObservation_);

  const auto stage = [&](VideoSource* source, int slot) {
    SourceFrame frame;
    return source && source->acquire(frame) && compositor.probeSource(slot, frame);
  };
  // A suppressed hook is not shown; leave it unobserved.
  if (minimizedWindow && hookSuppressedForMinimize_) {
    probeHookPending_ = false;
    hookObservation_ = {};
  } else {
    probeHookPending_ = stage(window ? static_cast<VideoSource*>(gameSource_.get()) : monitorSource_.get(), kProbePrimary);
  }
  probeWindowPending_ = window && !minimizedWindow && stage(windowSource_.get(), kProbeWindow);
  // Observe the composed picture itself, not another drawing of the scene.
  probeScenePending_ = !minimizedWindow && compositor.probeCanvas(kProbeScene);
}

void SourceManager::retryMonitorCaptureLocked()
{
  if (!monitorSource_ || subject_.kind != Subject::Kind::Monitor)
    return;
  if (!aimMonitorLocked())
    monitorSource_->restart();
}

bool SourceManager::aimMonitorLocked()
{
  const uintptr_t display = capture::displayForTarget(false, 0, config_.capture.monitor);
  if (!monitorSource_ || !display || display == monitorDisplay_)
    return false;
  monitorDisplay_ = display;
  monitorSource_->captureDisplay(display);
  return true;
}

void SourceManager::showMonitorLocked(bool visible)
{
  if (!monitorItem_)
    return;
  if (visible && !app_.scene().state(monitorItem_).visible)
    aimMonitorLocked();
  app_.scene().setVisible(monitorItem_, visible);
}

void SourceManager::retryWindowCaptureLocked()
{
  if (!windowSource_ || subject_.kind != Subject::Kind::Window)
    return;
  const uintptr_t window = capture::findSubjectWindow(subject_);
  if (window && windowSource_->capturedWindow() == window) windowSource_->restart();
  else windowSource_->captureWindow(window);
  lastWindowAction_ = "retry";
  lastWindowActionMs_ = duration_ms_now();
}

void SourceManager::retryGameCaptureLocked()
{
  if (!gameSource_ || subject_.kind != Subject::Kind::Window)
    return;
  gameSource_->retry();
  lastHookAction_ = "retry";
  lastHookActionMs_ = duration_ms_now();
  const char* diagnostics = std::getenv("SHARD_GAME_CAPTURE_DIAGNOSTICS");
  if (diagnostics && *diagnostics && std::string(diagnostics) != "0") {
    logFormat("[GC] ts_ms=%llu stage=HookRetry pid=%lu attempt=%d exe=%s class=\"%s\"",
              static_cast<unsigned long long>(duration_ms_now()),
              static_cast<unsigned long>(subject_.pid), hookRetryCount_ + 1, subject_.exe.c_str(),
              subject_.cls.c_str());
  }
}

void SourceManager::emitSubjectChanged()
{
  switch (subject_.kind) {
    case Subject::Kind::Monitor:
      events_.emit("capture.subject", {{"kind", "monitor"}, {"name", "Desktop"}});
      break;
    case Subject::Kind::Window:
      events_.emit("capture.subject", {{"kind", "game"}, {"name", subject_.name}});
      break;
    default:
      events_.emit("capture.subject", {{"kind", "none"}, {"name", nullptr}});
      break;
  }
}

void SourceManager::setGameSubject(const std::string& exe, const std::string& name, const std::string& title,
                                   const std::string& cls, uint32_t pid)
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  Subject cand{Subject::Kind::Window, exe, title, cls, name.empty() ? exe : name, pid};
  requestedGame_ = cand;
  if (config_.read(&Config::capture).mode == "screen")
    return; // monitor capture always wins in screen mode
  if (subject_ == cand)
    return;

  const bool visibleIdentityChanged =
      subject_.kind != Subject::Kind::Window || subject_.pid != cand.pid || subject_.name != cand.name;
  // Games rewrite their titles (FPS counters, level names). The same HWND
  // needs no retarget: a new descriptor would restart the hook and the WGC
  // session. The title only chooses among this exe's windows.
  if (subject_.kind == Subject::Kind::Window && subject_.pid == cand.pid && subject_.exe == cand.exe &&
      targetWindow_ && capture::findSubjectWindow(cand) == targetWindow_) {
    subject_ = std::move(cand);
    if (visibleIdentityChanged)
      emitSubjectChanged();
    return;
  }
  if (subject_.pid != cand.pid) targetWindow_ = 0;
  healthRecovery_.resetEvidence();
  videoRecoveryRequested_ = false;
  subject_ = std::move(cand);
  applySubjectLocked();
  if (visibleIdentityChanged)
    emitSubjectChanged();
}

void SourceManager::clearGameSubject()
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  requestedGame_ = {};
  if (subject_.kind != Subject::Kind::Window)
    return;
  healthRecovery_.resetEvidence();
  videoRecoveryRequested_ = false;
  if (config_.read(&Config::capture).mode == "auto") {
    subject_ = Subject{Subject::Kind::Monitor, "", "", "", "Desktop", 0};
  } else {
    subject_ = Subject{};
  }
  // A pending hook surface must not become the first monitor observation
  // when the probe's shared staging slot changes subjects.
  resetFrameProbeLocked();
  applySubjectLocked();
  emitSubjectChanged();
}

void SourceManager::startWatchdog()
{
  if (watchdogRun_.exchange(true))
    return;
  app_.pipeline().setObserver(this);
  watchdogThread_ = std::thread([this] { watchdogLoop(); });
}

void SourceManager::stopWatchdog()
{
  if (!watchdogRun_.exchange(false))
    return;
  if (watchdogThread_.joinable())
    watchdogThread_.join();
  app_.pipeline().setObserver(nullptr);
}

bool SourceManager::consumeVideoRecoveryRequest()
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  const bool requested = videoRecoveryRequested_;
  videoRecoveryRequested_ = false;
  return requested;
}

SourceManager::CaptureStatus SourceManager::captureStatus() const
{
  std::lock_guard<std::mutex> lock(sourceMutex_);
  CaptureStatus status;
  status.subject = subject_.kind == Subject::Kind::Monitor ? "monitor"
                   : subject_.kind == Subject::Kind::Window ? "game" : "none";
  status.name = subject_.name;
  status.pid = subject_.pid;
  status.method = captureMethod_;
  status.reason = captureMethodReason_;
  if (gameSource_) {
    const CaptureSize size = gameSource_->size();
    const HookFacts facts = gameSource_->facts();
    status.hookWidth = size.width;
    status.hookHeight = size.height;
    status.hookApi = facts.api;
    status.hookMode = facts.mode;
  }
  return status;
}

void SourceManager::noteCaptureMethodLocked(const char* method, const std::string& reason)
{
  if (captureMethod_ == method && captureMethodReason_ == reason) return;
  const std::string previous = captureMethod_;
  captureMethod_ = method;
  captureMethodReason_ = reason;
  const CaptureSize hook = gameSource_ ? gameSource_->size() : CaptureSize{};
  const CaptureSize wgc = windowSource_ ? windowSource_->size() : CaptureSize{};
  const HookFacts facts = gameSource_ ? gameSource_->facts() : HookFacts{};
  std::ostringstream line;
  line << "[capture-method][info] method=" << method << " reason=" << reason << " previous=" << previous
       << " subject=" << (subject_.kind == Subject::Kind::Monitor ? "monitor"
                          : subject_.kind == Subject::Kind::Window ? "game" : "none")
       << " exe=" << (subject_.exe.empty() ? "-" : subject_.exe) << " pid=" << subject_.pid
       << " hook_size=" << hook.width << 'x' << hook.height << " wgc_size=" << wgc.width << 'x' << wgc.height
       << " hook_api=" << (facts.api.empty() ? "unknown" : facts.api)
       << " hook_mode=" << (facts.mode.empty() ? "none" : facts.mode);
  logLine(line.str());
  events_.emit("capture.method", {{"method", method}, {"reason", reason}});
}

std::string SourceManager::probeDiagnosticsLocked(uint64_t nowMs) const
{
  std::ostringstream text;
  const auto append = [&](const char* name, const CaptureFrameObservation& frame) {
    text << ' ' << name << "_pixels_observed=" << (frame.hasPixels ? "true" : "false")
         << ' ' << name << "_probe_fresh=" << (frame.fresh(nowMs) ? "true" : "false")
         << ' ' << name << "_frame_changed=" << (frame.frameChanged && frame.fresh(nowMs) ? "true" : "false")
         << ' ' << name << "_changing=" << (frame.changing(nowMs) ? "true" : "false")
         << ' ' << name << "_health=" << (frame.healthy(nowMs) ? "content" : frame.fresh(nowMs) &&
                                          frame.content == CaptureFrameContent::Black ? "black" : "degraded_unknown")
         << ' ' << name << "_probe_age_ms=" << (frame.hasPixels ? std::to_string(nowMs - frame.observedMs) : "never")
         << ' ' << name << "_unchanged_age_ms=" << (frame.hasPixels ? std::to_string(frame.unchangedAge(nowMs)) : "never");
  };
  append("hook", hookObservation_);
  append("wgc", windowObservation_);
  append("scene", sceneObservation_);
  text << " scene_content=" << captureFrameContentName(sceneObservation_.content);
  if (subject_.kind == Subject::Kind::Monitor) {
    append("monitor", monitorObservation_);
    text << " monitor_content=" << captureFrameContentName(monitorObservation_.content);
  }
  return text.str();
}

void SourceManager::logRecoveryLocked(const char* reason, const char* action, int level, uint64_t nowMs)
{
  refreshCaptureDisplayLocked(nowMs);
  std::ostringstream line;
  const char* backend = subject_.kind == Subject::Kind::Monitor ? "monitor" :
      activeBackend_ == ActiveBackend::Hook ? "hook" : activeBackend_ == ActiveBackend::Wgc ? "wgc" : "none";
  line << "[capture-recovery][warn] ts_ms=" << nowMs << " reason=" << reason
       << " recovery_level=" << level << " action=" << action << " selected_backend_before=" << backend
       << " pid=" << subject_.pid << " hwnd=0x" << std::hex << targetWindow_ << std::dec
       << " hook_retry_count=" << hookRetryCount_ << " wgc_retry_count=" << wgcRetryCount_
       << " hook_reject_reason=" << backendHealth_.rejectionReason()
       << " previous_recovery_age_ms=" << (lastRecoveryMs_ ? std::to_string(nowMs - lastRecoveryMs_) : "never");
  const auto observation = [&](const char* name, const CaptureFrameObservation& frame, bool present, CaptureSize size) {
    line << ' ' << name << "_source=" << (present ? "present" : "missing")
         << ' ' << name << "_size=" << size.width << 'x' << size.height
         << ' ' << name << "_content=" << captureFrameContentName(frame.content)
         << ' ' << name << "_pixels_observed=" << frame.hasPixels
         << ' ' << name << "_frame_changed=" << frame.frameChanged
         << ' ' << name << "_changing=" << frame.changing(nowMs)
         << ' ' << name << "_healthy=" << frame.healthy(nowMs)
         << ' ' << name << "_probe_age_ms=" << (frame.observedMs ? std::to_string(nowMs - frame.observedMs) : "never")
         << ' ' << name << "_unchanged_age_ms=" << (frame.hasPixels ? std::to_string(frame.unchangedAge(nowMs)) : "never");
  };
  line << colorDiagnosticsLocked();
  const auto sizeOf = [](const auto& source) { return source ? source->size() : CaptureSize{}; };
  observation("hook", hookObservation_, gameSource_ != nullptr, sizeOf(gameSource_));
  observation("wgc", windowObservation_, windowSource_ != nullptr, sizeOf(windowSource_));
  observation("scene", sceneObservation_, true, {app_.baseWidth(), app_.baseHeight()});
  if (subject_.kind == Subject::Kind::Monitor) observation("monitor", monitorObservation_, monitorSource_ != nullptr, sizeOf(monitorSource_));
  logLine(line.str());
  lastRecoveryMs_ = nowMs;
}

void SourceManager::repairSceneLocked()
{
  // Repair visibility, transforms and order without reacquiring a
  // healthy target or disturbing audio, replay packets or recording outputs.
  const bool monitor = subject_.kind == Subject::Kind::Monitor;
  showMonitorLocked(monitor || desktopFallbackForMinimize_);
  if (gameItem_) app_.scene().setVisible(gameItem_, !monitor && subject_.kind == Subject::Kind::Window);
  if (windowItem_) app_.scene().setVisible(windowItem_, !monitor && !windowSuppressedForMinimize_);
  fillFrame(monitorItem_, monitorSource_.get());
  fillFrame(gameItem_, gameSource_.get());
  fillWindowFrameLocked();
  if (activeBackend_ == ActiveBackend::Wgc && windowItem_) app_.scene().moveToTop(windowItem_);
  else if (activeBackend_ == ActiveBackend::Hook && gameItem_) app_.scene().moveToTop(gameItem_);
  if (desktopFallbackForMinimize_ && monitorItem_) app_.scene().moveToTop(monitorItem_);
}

void SourceManager::recoverCaptureLocked(bool eligible, bool monitor, uint64_t nowMs)
{
  const bool hookHealthy = gameSource_ && gameSource_->size().width && gameSource_->size().height &&
                           hookObservation_.healthy(nowMs) && !backendHealth_.hookRejected() &&
                           !hookOnSecondaryWindow_;
  const bool wgcHealthy = windowSource_ && windowSource_->size().width && windowSource_->size().height &&
                          windowObservation_.healthy(nowMs);
  const bool sourceHealthy = monitor ? monitorSource_ && monitorObservation_.healthy(nowMs) : hookHealthy || wgcHealthy;
  const auto& selected = monitor ? monitorObservation_ : activeBackend_ == ActiveBackend::Wgc
                                                    ? windowObservation_ : hookObservation_;
  const bool sceneFrozen = sceneObservation_.fresh(nowMs) && sceneObservation_.hasPixels &&
      sceneObservation_.unchangedAge(nowMs) >= 30000 && selected.changing(nowMs);
  const bool downstream = sourceHealthy && (!sceneObservation_.healthy(nowMs) || sceneFrozen);
  const bool healthy = sourceHealthy && sceneObservation_.healthy(nowMs) && !sceneFrozen;
  CaptureHealthRecovery::Input input;
  input.eligible = eligible && !videoRecoveryRequested_;
  input.healthy = healthy;
  input.downstream = downstream;
  input.unusable = !healthy;
  input.stalePipeline = !sceneObservation_.fresh(nowMs);
  input.monitor = monitor;
  const auto action = healthRecovery_.update(input, nowMs);
  if (action == CaptureRecoveryAction::None) return;
  const char* reason = downstream ? "source_content_scene_unusable" : input.stalePipeline
      ? "persistent_stale_or_missing_probes" : "persistent_unusable_capture";
  logRecoveryLocked(reason, captureRecoveryActionName(action), static_cast<int>(action), nowMs);
  switch (action) {
    case CaptureRecoveryAction::Retry:
      if (monitor) retryMonitorCaptureLocked();
      else { retryGameCaptureLocked(); retryWindowCaptureLocked(); }
      lastHookRetry_ = lastWindowRetry_ = std::chrono::steady_clock::now();
      if (!monitor) ++hookRetryCount_;
      ++wgcRetryCount_;
      break;
    case CaptureRecoveryAction::RecreateHook:
      recreateGameCaptureLocked();
      lastHookRetry_ = std::chrono::steady_clock::now();
      ++hookRetryCount_;
      break;
    case CaptureRecoveryAction::RecreateWgc:
      // A window source aliasing the desktop session (Linux) gains nothing
      // from recreation; re-apply its target instead.
      if (capture::windowSourceIsIndependent()) recreateWindowCaptureLocked();
      else retryWindowCaptureLocked();
      lastWindowRetry_ = std::chrono::steady_clock::now();
      ++wgcRetryCount_;
      break;
    case CaptureRecoveryAction::RebuildSources:
      applyVideoSourceLocked();
      break;
    case CaptureRecoveryAction::RebindScene:
      repairSceneLocked();
      break;
    case CaptureRecoveryAction::ResetVideo:
      videoRecoveryRequested_ = true;
      break;
    default: break;
  }
}

void SourceManager::watchdogLoop()
{
  constexpr auto kRetryDelay = std::chrono::seconds(3);
  constexpr auto kNoFramesDelay = std::chrono::seconds(10);
  CaptureRecoveryState recoveryState;
  CaptureRecoverySchedule recoverySchedule;
  // Display power and suspend/resume notifications.
  capture::SystemEventSubscription systemEvents(recoveryState);
  auto lastWatchdogTick = std::chrono::steady_clock::now();

  while (watchdogRun_.load()) {
    const auto tickNow = std::chrono::steady_clock::now();
    const bool resumedAfterLongPause = tickNow - lastWatchdogTick >= std::chrono::seconds(5);
    // Always consume the notification, even when the scheduling-gap fallback
    // fires on this tick. Short-circuiting here used to rebuild twice.
    const bool notified = recoveryState.consumeRecovery();
    const uint64_t tickMs = duration_ms_now();
    if (resumedAfterLongPause || notified) {
      recoverySchedule.request(tickMs);
      std::lock_guard<std::mutex> lock(sourceMutex_);
      healthRecovery_.resetEvidence();
      videoRecoveryRequested_ = false;
    }
    if (recoverySchedule.consumeDue(tickMs)) {
      // Recreate only video sources. Audio capture remains continuous, while
      // fresh WGC sessions and a fresh hook source replace stale black textures.
      std::lock_guard<std::mutex> lock(sourceMutex_);
      logRecoveryLocked("display_system_wake_or_graphics_reset", "rebuild_sources", 4, tickMs);
      healthRecovery_.externalRecovery(tickMs);
      videoRecoveryRequested_ = false;
      applyVideoSourceLocked();
    }
    const std::string mode = config_.read(&Config::capture).mode;
    bool active = false;
    {
      std::lock_guard<std::mutex> lock(sourceMutex_);
      if (app_.graphicsLost() && tickMs - lastDeviceRecoveryMs_ >= 2000) {
        // Every source and encoder belongs to the dead device: only a full
        // rebuild on the lifecycle thread helps. Retried while the driver
        // restarts.
        lastDeviceRecoveryMs_ = tickMs;
        videoRecoveryRequested_ = true;
      }
      if (subject_.kind == Subject::Kind::Window && !pidAlive(subject_.pid)) {
        if (requestedGame_.pid == subject_.pid) requestedGame_ = {};
        if (mode == "auto") {
          subject_ = Subject{Subject::Kind::Monitor, "", "", "", "Desktop", 0};
        } else {
          subject_ = Subject{};
        }
        resetFrameProbeLocked();
        applySubjectLocked();
        healthRecovery_.resetEvidence();
        videoRecoveryRequested_ = false;
        emitSubjectChanged();
      }

      if (subject_.kind == Subject::Kind::Monitor) {
        refreshCaptureDisplayLocked(tickMs);
        const auto now = std::chrono::steady_clock::now();
        const uint32_t monitorWidth = monitorSource_ ? monitorSource_->size().width : 0;
        const uint32_t monitorHeight = monitorSource_ ? monitorSource_->size().height : 0;
        const bool monitorReady = monitorWidth && monitorHeight;
        const bool monitorHealthy = monitorReady && monitorObservation_.healthy(tickMs);
        active = monitorReady;
        activeBackend_ = ActiveBackend::None;
        // Linux: the desktop may still be asking the user, or the user said no.
        const std::string monitorReason = monitorSource_ ? monitorSource_->unavailableReason() : std::string();
        noteCaptureMethodLocked(capture::methodNames().desktop, monitorReady            ? "desktop_subject"
                                                                : monitorReason.empty() ? "desktop_waiting_for_frames"
                                                                                        : monitorReason);
        if (!monitorReason.empty()) captureHealthyAt_ = now; // the wait for frames starts after the answer
        if (monitorHealthy) {
          captureHealthyAt_ = now;
          lastWindowRetry_ = now;
          windowNoFramesReported_ = false;
        } else {
          if (!monitorReady && !recoveryState.displaySleeping() && !recoverySchedule.pending() &&
              now - lastWindowRetry_ >= kRetryDelay) {
            logRecoveryLocked("monitor_dimensions_unavailable", "retry_monitor", 0, tickMs);
            retryMonitorCaptureLocked();
            lastWindowRetry_ = now;
          }
          if (!monitorReady && monitorReason.empty() && !recoveryState.displaySleeping() &&
              now - captureHealthyAt_ >= kNoFramesDelay && !windowNoFramesReported_) {
            events_.emit("error",
                         {{"code", "CAPTURE_NO_FRAMES"},
                          {"message", "Desktop capture is not producing frames; recovery is still retrying"}});
            windowNoFramesReported_ = true;
          }
        }
        if (monitorReady) fillFrame(monitorItem_, monitorSource_.get());
        std::ostringstream signature;
        signature << "mode=" << mode << "|subject=monitor|source=" << (monitorSource_ != nullptr) << '|'
                  << monitorWidth << 'x' << monitorHeight << "|ready=" << monitorReady << '|' << monitorHealthy
                  << '|' << captureFrameContentName(monitorObservation_.content) << '|'
                  << captureFrameContentName(sceneObservation_.content) << '|' << sceneObservation_.fresh(tickMs);
        const uint64_t diagnosticNowMs = duration_ms_now();
        signature << colorDiagnosticsLocked();
        if (diagnosticSchedule_.shouldLog(signature.str(), diagnosticNowMs)) {
          std::ostringstream line;
          line << "[capture-health][" << (monitorHealthy ? "info" : "warn") << "] ts_ms=" << diagnosticNowMs
               << " capture_mode=" << mode << " subject_kind=monitor selected_backend=monitor"
               << " monitor_source=" << (monitorSource_ ? "present" : "missing") << " monitor_size=" << monitorWidth
               << 'x' << monitorHeight << " monitor_size_ready=" << (monitorReady ? "true" : "false")
               << " backend_ready_active=" << (active ? "true" : "false")
               << " backend_healthy=" << (monitorHealthy ? "true" : "false")
               << " content_probe=64x36_interior source_dimensions_mean_frame_size_only=true"
               << colorDiagnosticsLocked() << probeDiagnosticsLocked(diagnosticNowMs);
          logLine(line.str());
        }
        recoverCaptureLocked(!recoveryState.displaySleeping() && !recoverySchedule.pending(), true, tickMs);
      } else if (subject_.kind == Subject::Kind::Window && pidAlive(subject_.pid)) {
        refreshTargetWindowLocked();
        refreshCaptureDisplayLocked(tickMs);
        const bool minimized = subjectWindowMinimized(subject_);
        const uint32_t windowWidth = windowSource_ ? windowSource_->size().width : 0;
        const uint32_t windowHeight = windowSource_ ? windowSource_->size().height : 0;
        const uint32_t gameWidth = gameSource_ ? gameSource_->size().width : 0;
        const uint32_t gameHeight = gameSource_ ? gameSource_->size().height : 0;
        const bool windowReady = windowWidth && windowHeight;
        const bool usableWindowReady = windowReady && !minimized;
        // Evaluate aging evidence even if the graphics callback stops. Only
        // successful maps update the observations feeding this policy.
        backendHealth_.sample(hookObservation_, windowObservation_, tickMs);
        refreshHookWindowLocked();
        const bool windowHealthy = usableWindowReady && windowObservation_.healthy(tickMs);
        // A hook on a secondary window is excluded like a rejected hook, but
        // it is not retried: re-injection keeps the hook's latched swap chain.
        const bool hookRejected = backendHealth_.hookRejected() || hookOnSecondaryWindow_;
        const char* const hookRejectReason =
            hookOnSecondaryWindow_ ? "hook_on_secondary_window" : backendHealth_.rejectionReason();
        applyMinimizedLayersLocked(minimized, hookRejected);
        // Auto mode: a minimized game whose hook shows no frames (rejected,
        // detached, black or unobserved) yields to the desktop until it does.
        const bool hookShowsFrames = !hookSuppressedForMinimize_ && !hookRejected && gameWidth && gameHeight &&
                                     hookObservation_.healthy(tickMs);
        setDesktopFallbackLocked(minimizedDesktopFallback_.update(mode == "auto", minimized, hookShowsFrames, tickMs));
        const bool hookHealthy = gameWidth && gameHeight && !hookRejected && hookObservation_.healthy(tickMs);
        const bool hookProbeStale = hookObservation_.hasPixels && !hookObservation_.fresh(tickMs) &&
                                   tickMs - hookObservation_.observedMs >= 15000;
        const bool gameReady = gameWidth && gameHeight && !hookRejected && !(hookProbeStale && windowHealthy);
        const bool downstreamFailure = (hookHealthy || windowHealthy) && !sceneObservation_.healthy(tickMs);
        const bool normalRecoveryAllowed = !minimized && !recoveryState.displaySleeping() &&
            !recoverySchedule.pending() && !videoRecoveryRequested_ && !downstreamFailure;
        const auto now = std::chrono::steady_clock::now();
        // A minimized live game is an expected WGC outage, not a dead capture
        // subject. Keep the replay lifecycle active so its existing packets
        // are never discarded; WGC retries resume after restore. Do not emit
        // CAPTURE_NO_FRAMES while minimized.
        if (minimized) {
          active = true;
          captureHealthyAt_ = now;
          windowNoFramesReported_ = false;
        }

        if (usableWindowReady || gameReady) {
          active = true;
          if (hookHealthy || windowHealthy) {
            captureHealthyAt_ = now;
            windowNoFramesReported_ = false;
          }
          if (gameReady)
            fillFrame(gameItem_, gameSource_.get());
          if (usableWindowReady)
            fillWindowFrameLocked();

          ActiveBackend desired = ActiveBackend::None;
          if (gameReady)
            desired = ActiveBackend::Hook;
          else if (usableWindowReady)
            desired = ActiveBackend::Wgc;

          if (desired != activeBackend_) {
            if (activeBackend_ != ActiveBackend::None)
              logRecoveryLocked(hookRejected ? hookRejectReason : "backend_readiness_changed",
                                desired == ActiveBackend::Wgc ? "select_wgc" : "select_hook", 0, tickMs);
            activeBackend_ = desired;
            // WGC is confined to the hook's rectangle only beneath the hook.
            if (usableWindowReady) fillWindowFrameLocked();
            // A black hook still has an opaque texture. Merely naming WGC
            // as the backend cannot expose it; change the actual layer order.
            if (desired == ActiveBackend::Wgc && windowItem_)
              app_.scene().moveToTop(windowItem_);
            else if (desired == ActiveBackend::Hook && gameItem_)
              app_.scene().moveToTop(gameItem_);
            if (desktopFallbackForMinimize_ && monitorItem_)
              app_.scene().moveToTop(monitorItem_);
            const char* backendStr = desired == ActiveBackend::Hook ? "hook" : "wgc";
            logFormat("[GC] ts_ms=%llu stage=BackendSwitch backend=%s game=%ux%u wgc=%ux%u pid=%lu black_hook=%s",
                      static_cast<unsigned long long>(duration_ms_now()), backendStr, gameWidth, gameHeight,
                      windowWidth, windowHeight, static_cast<unsigned long>(subject_.pid),
                      hookRejected ? "true" : "false");
          }
          if (desktopFallbackForMinimize_) {
            // The desktop fallback is noted below.
          } else if (desired == ActiveBackend::Hook)
            noteCaptureMethodLocked(capture::methodNames().hook, "hook_frames_ready");
          else
            noteCaptureMethodLocked(capture::methodNames().window,
                                    hookRejected ? std::string("hook_rejected_") + hookRejectReason
                                    : !gameWidth || !gameHeight ? [&] {
                                        // Platform-specific cause (Linux: game launched without vkcapture).
                                        const std::string why = gameSource_ ? gameSource_->unavailableReason(subject_.pid) : std::string("hook_payload_unavailable");
                                        return why.empty() ? std::string("hook_not_attached") : why;
                                      }()
                                    : hookProbeStale ? std::string("hook_probe_stale")
                                                     : std::string("hook_unavailable"));
        } else {
          if (captureHealthyAt_.time_since_epoch().count() == 0)
            captureHealthyAt_ = now;
          if (lastWindowRetry_.time_since_epoch().count() == 0)
            lastWindowRetry_ = now;
          if (lastHookRetry_.time_since_epoch().count() == 0)
            lastHookRetry_ = now;
          const std::string windowReason = windowSource_ ? windowSource_->unavailableReason() : std::string();
          if (!windowReason.empty()) captureHealthyAt_ = now;
          if (!desktopFallbackForMinimize_)
            noteCaptureMethodLocked("none", minimized              ? "game_minimized"
                                            : windowReason.empty() ? "waiting_for_first_frame"
                                                                   : windowReason);

          if (!minimized && windowReason.empty() && !recoveryState.displaySleeping() &&
              now - captureHealthyAt_ >= kNoFramesDelay && !windowNoFramesReported_) {
            std::string msg = "Capture for " + subject_.name + " is not producing frames through either game capture or " +
                              capture::methodNames().windowLabel + "; recovery is still retrying";
            events_.emit("error", {{"code", "CAPTURE_NO_FRAMES"}, {"message", msg}});
            windowNoFramesReported_ = true;
          }
        }
        if (desktopFallbackForMinimize_)
          noteCaptureMethodLocked(capture::methodNames().desktop, "game_minimized_no_frames");
        // Keep the fallback ready even while the hook works. OBS compatibility
        // JSON flags select which capture method a warning applies to; they
        // are not a list of titles that prohibit WGC.
        if (windowHealthy) {
          lastWindowRetry_ = now;
          wgcRetryCount_ = 0;
        } else if (!usableWindowReady && normalRecoveryAllowed && capture::windowSourceIsIndependent() &&
                   now - lastWindowRetry_ >= kRetryDelay) {
          logRecoveryLocked("wgc_dimensions_unavailable", "retry_wgc", 0, tickMs);
          retryWindowCaptureLocked();
          lastWindowRetry_ = now;
          wgcRetryCount_++;
        }
        // Recover the hook independently of WGC. A fallback with dimensions
        // can still be black (notably for protected titles), and must not
        // prevent the preferred backend from ever getting another attempt.
        if (hookHealthy) {
          lastHookRetry_ = now;
          hookRetryCount_ = 0;
          rejectedHookRetries_ = 0;
          rejectedHookRetriesExhausted_ = false;
        } else if (normalRecoveryAllowed && (!gameWidth || !gameHeight ||
                       backendHealth_.hookRetryJustified(windowObservation_, tickMs)) &&
                   !hookOnSecondaryWindow_ &&
                   (!gameSource_ || gameSource_->unavailableReason(subject_.pid) != HookSource::kOtherGpu) &&
                   now - lastHookRetry_ >= std::chrono::milliseconds(
                       hookRejected ? 15000 : captureHookRetryDelayMs(hookRetryCount_))) {
          // A rejected hook gets a bounded number of attempts. Afterwards it
          // stays attached and can only regain preference by showing content;
          // the window is remembered so switching back starts on WGC.
          const bool rejectedByHealth = backendHealth_.hookRejected();
          if (rejectedByHealth && !captureRejectedHookRetryAllowed(rejectedHookRetries_)) {
            if (!rejectedHookRetriesExhausted_) {
              rejectedHookRetriesExhausted_ = true;
              logRecoveryLocked(hookRejectReason, "hook_retries_exhausted", 0, tickMs);
              hookRejectionMemory_.remember(subject_.pid, subject_.exe, targetWindow_, backendHealth_.rejection());
            }
          } else {
            if ((hookRejected && gameWidth && gameHeight) ||
                (!gameWidth && !gameHeight && hookRetryCount_ > 0 && hookRetryCount_ % 5 == 0)) {
              logRecoveryLocked(hookRejected ? hookRejectReason : "hook_dimensions_unavailable",
                                "recreate_hook", 2, tickMs);
              recreateGameCaptureLocked();
            } else {
              logRecoveryLocked("hook_dimensions_unavailable", "retry_hook", 0, tickMs);
              retryGameCaptureLocked();
            }
            if (rejectedByHealth)
              ++rejectedHookRetries_;
            if (hookRetryCount_ < 1000000)
              hookRetryCount_++;
          }
          lastHookRetry_ = now;
        }

        const LayerCrop wgcCrop = app_.scene().state(windowItem_).crop;
        const uint32_t wgcVisibleWidth =
            windowWidth > wgcCrop.left + wgcCrop.right
                ? windowWidth - wgcCrop.left - wgcCrop.right
                : 0;
        const uint32_t wgcVisibleHeight =
            windowHeight > wgcCrop.top + wgcCrop.bottom
                ? windowHeight - wgcCrop.top - wgcCrop.bottom
                : 0;
        uint32_t clientWidth = 0, clientHeight = 0;
        if (const auto client = capture::windowClientSize(targetWindow_)) {
          clientWidth = client->width;
          clientHeight = client->height;
        }
        const char* selectedBackend = "none";
        if (activeBackend_ == ActiveBackend::Hook)
          selectedBackend = "hook";
        else if (activeBackend_ == ActiveBackend::Wgc)
          selectedBackend = "wgc";

        // The signature excludes timestamps and ages so a steady game emits a
        // heartbeat every ten seconds rather than a line on every watchdog tick.
        std::ostringstream signature;
        signature << subject_.exe << '|' << subject_.pid << '|' << targetWindow_ << '|'
                  << minimized << '|' << active << '|' << (gameSource_ != nullptr) << '|'
                  << (windowSource_ != nullptr) << '|'
                  << gameWidth << 'x' << gameHeight << '|' << captureFrameContentName(hookObservation_.content) << '|'
                  << windowWidth << 'x' << windowHeight << '|' << captureFrameContentName(windowObservation_.content) << '|'
                  << wgcCrop.left << ',' << wgcCrop.top << ',' << wgcCrop.right << ',' << wgcCrop.bottom << '|'
                  << clientWidth << 'x' << clientHeight << '|' << hookRejected << '|'
                  << rejectedHookRetries_ << '|' << desktopFallbackForMinimize_ << '|'
                  << selectedBackend << '|' << hookRetryCount_ << ':' << lastHookAction_ << '|'
                  << wgcRetryCount_ << ':' << lastWindowAction_ << '|'
                  << hookHealthy << '|' << windowHealthy << '|' << hookProbeStale << '|'
                  << captureFrameContentName(sceneObservation_.content) << '|' << sceneObservation_.fresh(tickMs);
        const uint64_t diagnosticNowMs = duration_ms_now();
        signature << colorDiagnosticsLocked();
        if (diagnosticSchedule_.shouldLog(signature.str(), diagnosticNowMs)) {
          const auto ageText = [diagnosticNowMs](uint64_t thenMs) {
            return thenMs ? std::to_string(diagnosticNowMs - thenMs) + "ms" : std::string("never");
          };
          const char* severity =
              hookRejected || (!minimized && ((!hookHealthy && !windowHealthy) || downstreamFailure)) ? "warn" : "info";
          std::ostringstream line;
          line << "[capture-health][" << severity << "] ts_ms=" << diagnosticNowMs
               << " subject_exe=" << subject_.exe << " pid=" << subject_.pid << " hwnd=0x"
               << std::hex << targetWindow_ << std::dec << " minimized=" << (minimized ? "true" : "false")
               << " backend_ready_active=" << (active ? "true" : "false")
               << " hook_source=" << (gameSource_ ? "present" : "missing") << " hook_size=" << gameWidth << 'x'
               << gameHeight << " hook_size_ready=" << (gameWidth && gameHeight ? "true" : "false")
               << " hook_content=" << captureFrameContentName(hookObservation_.content)
               << " hook_healthy=" << (hookHealthy ? "true" : "false")
               << " wgc_source=" << (windowSource_ ? "present" : "missing") << " wgc_size=" << windowWidth << 'x'
               << windowHeight << " wgc_size_ready=" << (windowReady ? "true" : "false")
               << " wgc_content=" << captureFrameContentName(windowObservation_.content)
               << " wgc_healthy=" << (windowHealthy ? "true" : "false")
               << " content_probe=64x36_interior probe_age_ms="
               << (hookObservation_.hasPixels && windowObservation_.hasPixels
                       ? std::to_string(diagnosticNowMs - std::min(hookObservation_.observedMs, windowObservation_.observedMs))
                       : "never")
               << " probe_callback_age_ms=" << (lastProbeMs_ ? std::to_string(diagnosticNowMs - lastProbeMs_) : "never")
               << " source_dimensions_mean_frame_size_only=true"
               << " win32_client=" << (clientWidth && clientHeight ? std::to_string(clientWidth) + 'x' +
                                                                  std::to_string(clientHeight)
                                                                : std::string("unknown"))
               << " wgc_crop=" << wgcCrop.left << ',' << wgcCrop.top << ',' << wgcCrop.right << ',' << wgcCrop.bottom
               << " wgc_visible=" << wgcVisibleWidth << 'x' << wgcVisibleHeight
               << " hook_rejected=" << (hookRejected ? "true" : "false")
               << " hook_reject_reason="
               << (hookRejected ? hookRejectReason : "none")
               << " rejected_hook_retries=" << rejectedHookRetries_
               << (rejectedHookRetriesExhausted_ ? "/exhausted" : "")
               << " desktop_fallback=" << (desktopFallbackForMinimize_ ? "true" : "false")
               << " selected_backend=" << selectedBackend << " hook_retry_count=" << hookRetryCount_
               << " hook_last_action=" << lastHookAction_ << " hook_last_action_age_ms="
               << ageText(lastHookActionMs_) << " wgc_retry_count=" << wgcRetryCount_
               << " wgc_last_action=" << lastWindowAction_ << " wgc_last_action_age_ms="
               << ageText(lastWindowActionMs_) << colorDiagnosticsLocked() << probeDiagnosticsLocked(diagnosticNowMs);
          logLine(line.str());
        }
        bool validWindow = false;
        validWindow = capture::windowLiveForPid(targetWindow_, subject_.pid);
        recoverCaptureLocked(validWindow && !minimized && !recoveryState.displaySleeping() &&
                             !recoverySchedule.pending(), false, tickMs);
      } else {
        refreshCaptureDisplayLocked(tickMs);
        noteCaptureMethodLocked("none", "no_capture_subject");
        std::ostringstream signature;
        signature << "mode=" << mode << "|subject=none|source=none|active=false";
        const uint64_t diagnosticNowMs = duration_ms_now();
        signature << colorDiagnosticsLocked();
        if (diagnosticSchedule_.shouldLog(signature.str(), diagnosticNowMs)) {
          std::ostringstream line;
          const char* severity = mode == "game" ? "info" : "warn";
          line << "[capture-health][" << severity << "] ts_ms=" << diagnosticNowMs
               << " capture_mode=" << mode << " subject_kind=none selected_backend=none"
               << " backend_ready_active=false frame_content_probe=unavailable" << colorDiagnosticsLocked();
          logLine(line.str());
        }
      }
    }

    if (captureActivityCb_)
      captureActivityCb_(active);
    // Source teardown/re-injection can itself take seconds. Do not mistake
    // our own recovery work for another sleep and continuously rebuild.
    lastWatchdogTick = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
  }
}

// ---------------------------------------------------------------- audio ----

void SourceManager::applyAudioSources() { audio_.setSources(config_.read(&Config::audioSources)); }

nlohmann::json SourceManager::listDevices() const { return audio::listAudioDevices(); }

nlohmann::json SourceManager::listMonitors() const
{
  nlohmann::json out = nlohmann::json::array();
  for (const auto& m : app_.monitors())
    out.push_back({{"index", m.index}, {"id", m.id}, {"name", m.name}, {"width", m.width}, {"height", m.height},
                   {"primary", m.primary}});
  return out;
}

} // namespace shard
