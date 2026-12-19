// Derived from OBS Studio 32.2.1 plugins/win-capture/game-capture.c
// (GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio contributors)
// and Shard's former patch to it. Behaviour is that of OBS's window mode with
// exe priority, anti-cheat hook, normal hook rate and captured cursor.
#include "capture/windows/hook/hook_source_windows.h"

#include "capture/windows/hook/hook_injector.h"
#include "capture/windows/hook/hook_protocol.h"
#include "log.h"
#include "media/clock.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <utility>

namespace shard {

std::unique_ptr<HookSource> HookSource::create(gpu::Device& device, const std::string& payloadDir)
{
  auto* d3d11 = dynamic_cast<gpu::D3D11Device*>(&device);
  if (!d3d11) {
    logLine("[game-capture] needs a Direct3D 11 device");
    return nullptr;
  }
  std::string error;
  auto payload = hook::HookPayload::open(std::filesystem::path(reinterpret_cast<const char8_t*>(payloadDir.c_str())), error);
  if (!payload) {
    logFormat("[game-capture] disabled, the OBS hook payload failed verification: %s", error.c_str());
    return nullptr;
  }
  // Measured now so that the first game does not have to wait for it.
  for (const bool is64Bit : {true, false})
    hook::graphicsOffsets(payload->directory(), is64Bit, mediaNowUs() / 1000);
  return std::make_unique<hook::WindowsHookSource>(*d3d11, std::move(payload));
}

namespace hook {

namespace {

constexpr char kOffsetsUnavailable[] = "hook_offsets_unavailable";

int64_t nowMs() { return mediaNowUs() / 1000; }

bool diagnosticsEnabled()
{
  static const bool enabled = [] {
    const char* value = std::getenv("SHARD_GAME_CAPTURE_DIAGNOSTICS");
    return value && *value && std::strcmp(value, "0") != 0;
  }();
  return enabled;
}

template <typename... Args> void diagnostic(const char* format, Args... args)
{
  if (diagnosticsEnabled())
    logFormat((std::string("[GC] ts_ms=%lld ") + format).c_str(), static_cast<long long>(nowMs()), args...);
}

bool sameProcess(const CaptureSubject& a, const CaptureSubject& b)
{
  return a.kind == b.kind && a.pid == b.pid && a.exe == b.exe;
}

bool sameTarget(const CaptureSubject& a, const CaptureSubject& b)
{
  return sameProcess(a, b) && a.title == b.title && a.cls == b.cls;
}

} // namespace

WindowsHookSource::WindowsHookSource(gpu::D3D11Device& device, std::shared_ptr<HookPayload> payload,
                                     HookOptions options)
    : payload_(std::move(payload)), options_(options), wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      schedule_(options.timing), gate_(options.timing), gpuDevice_(device.device()), device_(device)
{
  thread_ = std::thread([this] { run(); });
}

WindowsHookSource::~WindowsHookSource()
{
  {
    std::lock_guard<std::mutex> lock(commandMutex_);
    stopping_ = true;
  }
  SetEvent(wake_.get());
  thread_.join();
}

// ------------------------------------------------------------ control side --

void WindowsHookSource::setTarget(const CaptureSubject& subject)
{
  Capture withdrawn; // freed after the locks
  std::lock_guard<std::mutex> lock(commandMutex_);
  if (!sameProcess(requested_, subject)) {
    // Withdraw the old game's image before returning, so that the caller
    // cannot take it for the new target's.
    ++requestedSerial_;
    std::lock_guard<std::mutex> state(stateMutex_);
    targetSerial_ = requestedSerial_;
    withdrawn = std::exchange(published_, {});
    ++publishedSerial_;
    size_ = 0;
    hookedWindow_ = 0;
  }
  requested_ = subject;
  targetChanged_ = true;
  SetEvent(wake_.get());
}

void WindowsHookSource::retry()
{
  std::lock_guard<std::mutex> lock(commandMutex_);
  retryRequested_ = true;
  SetEvent(wake_.get());
}

void WindowsHookSource::setOutputFrameRate(uint32_t fpsNum, uint32_t fpsDen)
{
  if (fpsNum && fpsDen)
    frameRate_ = uint64_t{fpsNum} << 32 | fpsDen;
}

CaptureSize WindowsHookSource::size() const
{
  const uint64_t size = size_;
  return CaptureSize{static_cast<uint32_t>(size >> 32), static_cast<uint32_t>(size)};
}

std::optional<uintptr_t> WindowsHookSource::hookedWindow() const
{
  // HWNDs are 32-bit values sign-extended on 64-bit Windows (LongToHandle).
  const HWND window = reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(hookedWindow_.load())));
  if (!window || !IsWindow(window))
    return std::nullopt;
  const HWND root = GetAncestor(window, GA_ROOT);
  return reinterpret_cast<uintptr_t>(root ? root : window);
}

HookFacts WindowsHookSource::facts() const
{
  std::lock_guard<std::mutex> lock(factsMutex_);
  return facts_;
}

std::string WindowsHookSource::unavailableReason(uint32_t pid) const
{
  std::lock_guard<std::mutex> lock(factsMutex_);
  return pid && pid == unavailablePid_ ? unavailableReason_ : std::string();
}

// ---------------------------------------------------------- control thread --

void WindowsHookSource::run()
{
  SetThreadDescription(GetCurrentThread(), L"shard game-capture");
  for (;;) {
    HANDLE handles[5] = {wake_.get()};
    DWORD count = 1;
    const auto add = [&](HANDLE handle) {
      if (handle)
        handles[count++] = handle;
    };
    add(ready_.get());
    add(helper_.get());
    add(target_ ? target_->process.get() : nullptr);
    add(pipe_.event());

    const int64_t wakeMs = attached_ ? nextAliveCheckMs_ : schedule_.nextMs();
    const DWORD timeout = wakeMs == AttachSchedule::kNever
                              ? INFINITE
                              : static_cast<DWORD>(std::clamp<int64_t>(wakeMs - nowMs(), 0, 60'000));
    // Resets the auto-reset event it returns for, so that one is remembered
    // and the others are polled below.
    const DWORD result = WaitForMultipleObjects(count, handles, FALSE, timeout);
    const HANDLE woken = result < WAIT_OBJECT_0 + count ? handles[result - WAIT_OBJECT_0] : nullptr;
    const int64_t now = nowMs();

    {
      std::lock_guard<std::mutex> lock(commandMutex_);
      if (stopping_)
        break;
    }
    const bool surfaceReady = ready_ && (woken == ready_.get() || signalled(ready_.get()));

    readHookLog();
    if (helper_ && signalled(helper_.get()))
      onHelperExit(now);
    if (target_ && signalled(target_->process.get())) {
      if (attached_)
        logFormat("[game-capture] %s exited", target_->exe.c_str());
      detach();
      schedule_.requestNow(now);
    } else if (attached_ && (surfaceReady || (capturing_ && reopenSurface_.exchange(false)))) {
      openCapture(now);
    }
    takeCommands(now);
    step(now);
  }
  detach();
}

void WindowsHookSource::readHookLog()
{
  // The other end is the game's process: one that writes without pause must not
  // keep this thread here. What is left wakes it again at once.
  constexpr int kMaxLines = 64;
  std::string line;
  for (int i = 0; i < kMaxLines && pipe_.read(line); ++i) {
    logFormat("[game-capture] hook: %s", line.c_str());
    if (std::string api = hookApiFromLogLine(line); !api.empty()) {
      std::lock_guard<std::mutex> lock(factsMutex_);
      facts_.api = std::move(api);
    }
  }
}

void WindowsHookSource::takeCommands(int64_t now)
{
  CaptureSubject subject;
  uint64_t serial = 0;
  bool changed = false, again = false;
  {
    std::lock_guard<std::mutex> lock(commandMutex_);
    changed = std::exchange(targetChanged_, false);
    again = std::exchange(retryRequested_, false);
    if (changed)
      subject = requested_;
    serial = requestedSerial_;
  }
  if (!changed && !again)
    return;

  if (changed) {
    const bool sameSubject = serial == subjectSerial_ && sameTarget(subject, subject_);
    // Same process under another title or class: the hook stays unless the
    // game now has a better matching window.
    const bool keep = sameSubject || (serial == subjectSerial_ && target_ &&
                                      findTargetWindow(subject).window == target_->window.window);
    subject_ = std::move(subject);
    subjectSerial_ = serial;
    if (!keep) {
      detach();
      lastFailure_.clear();
    }
  }
  if (again) {
    detach();
    sharedMemory_.tryAgain();
  }
  if (subject_.kind != CaptureSubject::Kind::Window) {
    detach();
    schedule_.stop();
  } else if (!attached_) {
    schedule_.requestNow(now);
  }
}

void WindowsHookSource::step(int64_t now)
{
  if (attached_) {
    if (now >= nextAliveCheckMs_)
      checkAlive(now);
  } else if (schedule_.due(now)) {
    tryAttach(now);
  }
}

bool WindowsHookSource::openTarget(int64_t now)
{
  const TargetWindow window = findTargetWindow(subject_);
  if (!window) {
    schedule_.noWindow(now);
    return false;
  }
  Target target;
  target.window = window;
  target.exe = processExeName(window.pid);
  if (hookBlockedExe(target.exe)) {
    logFailure("not capturing " + target.exe + ": it is on the hook's exclusion list");
    setUnavailable(window.pid, "hook_excluded_process");
    schedule_.captureFailed(now);
    return false;
  }
  // Fails for processes that run with higher privileges and for most
  // protected ones; they are captured through their window instead.
  target.process = UniqueHandle(OpenProcess(PROCESS_QUERY_INFORMATION | SYNCHRONIZE, FALSE, window.pid));
  BOOL wow64 = FALSE;
  if (!target.process || !IsWow64Process(target.process.get(), &wow64)) {
    const DWORD error = GetLastError();
    logFailure("cannot open " + target.exe + " (" + std::to_string(error) + ")");
    if (error == ERROR_ACCESS_DENIED)
      setUnavailable(window.pid, "hook_access_denied");
    schedule_.captureFailed(now);
    return false;
  }
  // Asked of the opened process, whose pid cannot be reused any more. The pid
  // we were given may already be another program's.
  target.exe = processExeName(target.process.get());
  if (!subject_.exe.empty() && !sameFileName(target.exe, subject_.exe)) {
    logFailure("not hooking process " + std::to_string(window.pid) + ": it is \"" + target.exe + "\", not \"" +
               subject_.exe + "\"");
    setUnavailable(window.pid, "hook_other_process");
    schedule_.captureFailed(now);
    return false;
  }
  if (!windowBelongsTo(window.window, window.pid)) { // closed meanwhile
    schedule_.noWindow(now);
    return false;
  }
  FILETIME started = {}, unused = {};
  GetProcessTimes(target.process.get(), &started, &unused, &unused, &unused);
  target.key = {window.pid, uint64_t{started.dwHighDateTime} << 32 | started.dwLowDateTime};
  if (sharedMemory_.gaveUp(target.key)) {
    schedule_.latchError();
    return false;
  }
  target.is64Bit = !wow64;
  target.objects = TargetObjects(target.process.get(), window.pid);
  diagnostic("stage=TargetWindow hwnd=%p pid=%u tid=%u target=%s app_container=%s minimized=%s",
             static_cast<void*>(window.window), window.pid, window.threadId, target.is64Bit ? "x64" : "x86",
             target.objects.appContainer() ? "true" : "false", IsIconic(window.window) ? "true" : "false");
  target_ = std::move(target);
  return true;
}

void WindowsHookSource::tryAttach(int64_t now)
{
  if (target_ && !windowBelongsTo(target_->window.window, target_->window.pid))
    target_.reset();
  if (!target_ && !openTarget(now))
    return;

  UniqueHandle restart = target_->objects.openEvent(kEventRestart);
  if (!schedule_.windowFound(now, static_cast<bool>(restart)))
    return;
  // Before anything reaches the game: see hook_offsets.h.
  const auto offsets = offsetsForTarget(now);
  if (!offsets)
    return;
  if (restart)
    attach(now, std::move(restart), *offsets);
  else
    launchHelper(now);
}

std::optional<GraphicsOffsets> WindowsHookSource::offsetsForTarget(int64_t now)
{
  const bool is64Bit = target_->is64Bit;
  const OffsetsStatus status =
      options_.offsets ? options_.offsets(is64Bit) : graphicsOffsets(payload_->directory(), is64Bit, now);
  if (status.state == OffsetsStatus::State::Ready) {
    if (unavailableReason(target_->window.pid) == kOffsetsUnavailable)
      setUnavailable(0, "");
    return status.offsets;
  }
  if (status.state == OffsetsStatus::State::Measuring) {
    schedule_.helperPending(now);
    return std::nullopt;
  }
  logFailure("not hooking " + target_->exe + ": no " + (is64Bit ? "64-bit" : "32-bit") + " graphics offsets");
  setUnavailable(target_->window.pid, kOffsetsUnavailable);
  schedule_.captureFailed(now);
  return std::nullopt;
}

void WindowsHookSource::launchHelper(int64_t now)
{
  const uint32_t pid = target_->window.pid;
  if (gate_.blocked(pid, now)) {
    // Waiting for the hook to load. OBS looks again after two seconds; looking
    // more often only shortens the time without game capture.
    schedule_.helperPending(now);
    return;
  }
  if (gate_.launchedFor(pid))
    logFailure(target_->exe + " did not load the hook; trying again");
  if (threadSuspended(pid, target_->window.threadId)) {
    diagnostic("stage=TargetSuspended pid=%u", pid);
    schedule_.attachFailed(now);
    return;
  }

  HelperLaunch launch;
  launch.is64Bit = target_->is64Bit;
  launch.remoteThread = target_->objects.appContainer();
  launch.pid = pid;
  launch.threadId = target_->window.threadId;
  std::string error;
  bool payloadRejected = false;
  UniqueHandle helper = launchInjectHelper(*payload_, launch, error, payloadRejected);
  if (!helper) {
    logFailure((payloadRejected ? "refusing injection, payload verification failed: " : "") + error);
    if (payloadRejected)
      schedule_.latchError();
    else
      schedule_.captureFailed(now);
    return;
  }
  helper_ = std::move(helper);
  ++helperLaunches_;
  gate_.launched(pid, now);
  schedule_.helperPending(now);
  logFormat("[game-capture] hooking %s (pid %u, %s, %s)", target_->exe.c_str(), pid, launch.is64Bit ? "x64" : "x86",
            launch.remoteThread ? "direct" : "compatibility");
}

void WindowsHookSource::onHelperExit(int64_t now)
{
  DWORD exitCode = 0;
  GetExitCodeProcess(helper_.get(), &exitCode);
  helper_.reset();
  gate_.exited();
  diagnostic("stage=HelperExit result=%ld capturing=%s", static_cast<long>(exitCode), capturing_ ? "true" : "false");
  if (exitCode == 0 || attached_)
    return;
  logFailure("inject helper failed: " + injectHelperError(exitCode));
  if (target_ && exitCode == ERROR_ACCESS_DENIED)
    setUnavailable(target_->window.pid, "hook_access_denied");
  // The hook will not appear by itself, so stop looking for it until the next
  // launch is allowed.
  schedule_.captureFailed(now);
  if (target_ && gate_.launchedFor(target_->window.pid))
    schedule_.notBefore(gate_.retryAtMs());
}

bool WindowsHookSource::attach(int64_t now, UniqueHandle restartEvent, const GraphicsOffsets& offsets)
{
  const TargetObjects& objects = target_->objects;
  const uint32_t pid = target_->window.pid;
  const auto fail = [&](const char* what) {
    const DWORD error = GetLastError();
    detach();
    // The DLL creates its objects one after the other while it loads.
    if (error == ERROR_FILE_NOT_FOUND && gate_.launchedFor(pid) && now < gate_.retryAtMs()) {
      schedule_.helperPending(now);
      return false;
    }
    logFailure(std::string(what) + " (" + std::to_string(error) + ")");
    schedule_.attachFailed(now);
    return false;
  };

  // The pipe goes first: only one capture app can serve a process, and one
  // that finds it taken must not disturb the hook.
  if (!pipe_.open(pid))
    return fail(GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_PIPE_BUSY
                    ? "another capture app is using the hook of this process"
                    : "cannot create the hook's log pipe");
  keepalive_ = objects.createMutex(kMutexKeepalive);
  if (!keepalive_)
    return fail("cannot create the keepalive mutex");
  restart_ = std::move(restartEvent);
  stop_ = objects.openEvent(kEventStop);
  init_ = stop_ ? objects.openEvent(kEventInit) : UniqueHandle();
  ready_ = init_ ? objects.openEvent(kEventReady) : UniqueHandle();
  if (!ready_)
    return fail("cannot open the hook's events");
  // Created last by the DLL, so their presence means it finished loading.
  if (!objects.openMutex(kMutexTexture1) || !objects.openMutex(kMutexTexture2))
    return fail("cannot open the hook's texture mutexes");
  hookInfoMap_ = objects.openInfoMap();
  if (hookInfoMap_)
    hookInfo_ = MappedView(hookInfoMap_.get());
  if (!hookInfo_ || hookInfo_.size() < sizeof(HookInfo))
    return fail("cannot map the hook's settings");

  auto& info = *static_cast<HookInfo*>(hookInfo_.data());
  info.offsets = offsets;
  info.captureOverlay = false;
  info.forceShmem = options_.forceSharedMemory || sharedMemory_.active(target_->key);
  info.unusedUseScale = false;
  info.allowSrgbAlias = true;
  writeFrameInterval();

  // A capture that outlived its client (the core crashed and came back within
  // the hook's 5 s keepalive check) would go on without ever announcing its
  // surface to us. Stopping it makes the hook start over.
  const HWND latched = reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(info.window)));
  if (info.mapId &&
      objects.openTextureMap(reinterpret_cast<uintptr_t>(GetAncestor(latched, GA_ROOT)), info.mapId))
    SetEvent(stop_.get());
  if (!SetEvent(restart_.get()) || !SetEvent(init_.get()))
    return fail("cannot signal the hook");

  attached_ = true;
  attachedMs_ = now;
  nextAliveCheckMs_ = now + options_.timing.livenessMs;
  diagnostic("stage=Attached pid=%u helper=%s", pid, gate_.launchedFor(pid) ? "launched" : "existing_hook");
  return true;
}

void WindowsHookSource::openCapture(int64_t now)
{
  HookInfo info;
  std::memcpy(&info, hookInfo_.data(), sizeof(info));
  std::shared_ptr<HookSurface> surface;
  std::string error;
  auto result = HookSurface::OpenResult::Failed;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    device = gpuDevice_;
  }
  if (!device) {
    capturing_ = true; // opened by reopenSurface_ when there is a device again
    return;
  }
  if (info.versionMajor > kHookVersionMajor)
    error = "the hook in this process speaks version " + std::to_string(info.versionMajor) + "." +
            std::to_string(info.versionMinor) + ", newer than " + std::to_string(kHookVersionMajor) + "." +
            std::to_string(kHookVersionMinor);
  else
    result = HookSurface::open(target_->objects, info, target_->window.window, device.Get(), surface, error);

  if (result == HookSurface::OpenResult::Retry)
    return; // the hook has already started over and will signal again
  if (result == HookSurface::OpenResult::NotShareable) {
    textureNotShareable(now, error);
    return;
  }
  if (result == HookSurface::OpenResult::Failed) {
    logFailure("capture of " + target_->exe + " failed: " + error);
    detach();
    schedule_.captureFailed(now);
    return;
  }

  const HWND hooked = reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(info.window)));
  const bool sharedMemory = surface->sharedMemory();
  const uint32_t width = surface->width(), height = surface->height();
  const DXGI_FORMAT format = surface->viewFormat();
  if (!publish(std::move(surface), IsWindow(hooked) ? hooked : target_->window.window))
    return;
  capturing_ = true;
  gate_.captured();
  lastFailure_.clear();
  setUnavailable(0, "");
  {
    std::lock_guard<std::mutex> lock(factsMutex_);
    facts_.mode = sharedMemory ? "shared_memory" : "shared_texture";
  }
  logFormat("[game-capture] capturing %s: %ux%u, %s, format %d", target_->exe.c_str(), width, height,
            sharedMemory ? "shared memory" : "shared texture", static_cast<int>(format));
}

void WindowsHookSource::textureNotShareable(int64_t now, const std::string& error)
{
  const uint32_t pid = target_->window.pid;
  if (sharedMemory_.textureFailed(target_->key)) {
    logFormat("[game-capture] %s renders on another GPU (%s); capturing through system memory", target_->exe.c_str(),
              error.c_str());
    detach();
    schedule_.requestNow(now);
    return;
  }
  logFailure("capture of " + target_->exe + " is not possible, it shares textures of another GPU only: " + error);
  setUnavailable(pid, kOtherGpu);
  detach();
  schedule_.latchError();
}

bool WindowsHookSource::publish(std::shared_ptr<HookSurface> surface, HWND window)
{
  Capture replaced; // freed after the lock
  std::lock_guard<std::mutex> lock(stateMutex_);
  if (targetSerial_ != subjectSerial_)
    return false; // another target was requested meanwhile
  if (gpuDevice_.Get() != surface->device()) {
    reopenSurface_ = true; // the device was replaced meanwhile
    return true;
  }
  size_ = uint64_t{surface->width()} << 32 | surface->height();
  hookedWindow_ = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(window));
  replaced = std::exchange(published_, Capture{std::move(surface), window, target_->window.pid});
  ++publishedSerial_;
  return true;
}

void WindowsHookSource::writeFrameInterval()
{
  const uint64_t rate = frameRate_;
  const uint64_t interval = captureIntervalNs(static_cast<uint32_t>(rate >> 32), static_cast<uint32_t>(rate));
  auto& info = *static_cast<HookInfo*>(hookInfo_.data());
  if (info.frameInterval != interval)
    info.frameInterval = interval;
}

void WindowsHookSource::checkAlive(int64_t now)
{
  nextAliveCheckMs_ = now + options_.timing.livenessMs;
  if (!windowBelongsTo(target_->window.window, target_->window.pid)) {
    logFormat("[game-capture] the window of %s is gone", target_->exe.c_str());
    detach();
    schedule_.requestNow(now); // the game may have another one already
    return;
  }
  if (!capturing_ && gate_.timedOut(target_->window.pid, attachedMs_, now)) {
    logFailure(target_->exe + " loaded the hook but presented nothing it can capture");
    detach();
    schedule_.captureFailed(now);
    return;
  }
  writeFrameInterval();
}

void WindowsHookSource::detach()
{
  if (stop_)
    SetEvent(stop_.get());
  if (attached_)
    logFormat("[game-capture] capture of %s stopped", target_->exe.c_str());
  Capture withdrawn; // freed after the lock
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (published_.surface) {
      withdrawn = std::exchange(published_, {});
      ++publishedSerial_;
    }
    // A newer target already has its own state.
    if (targetSerial_ == subjectSerial_) {
      size_ = 0;
      hookedWindow_ = 0;
    }
  }
  {
    std::lock_guard<std::mutex> lock(factsMutex_);
    facts_ = {};
  }
  attached_ = capturing_ = false;
  pipe_.close();
  hookInfo_.reset();
  hookInfoMap_.reset();
  for (UniqueHandle* handle : {&ready_, &init_, &stop_, &restart_, &keepalive_})
    handle->reset();
  target_.reset();
}

void WindowsHookSource::setUnavailable(uint32_t pid, const char* reason)
{
  std::lock_guard<std::mutex> lock(factsMutex_);
  unavailablePid_ = pid;
  unavailableReason_ = reason;
}

void WindowsHookSource::logFailure(const std::string& message)
{
  if (message == lastFailure_)
    return;
  lastFailure_ = message;
  logFormat("[game-capture] %s", message.c_str());
}

// ----------------------------------------------------------- render thread --

void WindowsHookSource::renderTick(int64_t nowUs)
{
  tickUs_ = nowUs;
  if (std::unique_lock<std::mutex> lock(stateMutex_, std::try_to_lock); lock) {
    if (ID3D11Device* device = device_.device(); device != gpuDevice_.Get()) {
      gpuDevice_ = device;
      if (device) {
        reopenSurface_ = true;
        SetEvent(wake_.get());
      }
    }
    if (currentSerial_ != publishedSerial_) {
      current_ = published_;
      currentSerial_ = publishedSerial_;
    }
  }
  cursorOverlay_ = {};
  if (!current_.surface)
    return;
  if (current_.surface->update(device_.context()))
    ++frameSerial_;
  updateCursor(nowUs);
}

void WindowsHookSource::updateCursor(int64_t nowUs)
{
  // The pointer is only part of the picture while the player is in the game.
  if (nowUs - foregroundCheckUs_ >= 100'000 || nowUs < foregroundCheckUs_) {
    foregroundCheckUs_ = nowUs;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    targetForeground_ = pid == current_.pid;
  }
  if (!targetForeground_)
    return;

  // Pointer and window positions must come from the game's own DPI view, which
  // is the one its back buffer has.
  const DPI_AWARENESS_CONTEXT previous =
      SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(current_.window));
  cursor_.update(device_.device(), device_.context());
  POINT origin = {};
  RECT client = {};
  if (ClientToScreen(current_.window, &origin) && GetClientRect(current_.window, &client))
    cursor_.overlay(origin, static_cast<uint32_t>(client.right), static_cast<uint32_t>(client.bottom),
                    current_.surface->width(), current_.surface->height(), cursorOverlay_);
  if (previous)
    SetThreadDpiAwarenessContext(previous);
}

bool WindowsHookSource::acquire(SourceFrame& frame)
{
  if (!current_.surface || !current_.surface->hasContent())
    return false;
  const HookSurface& surface = *current_.surface;
  // A plain UNORM view also for sRGB data; see surfaceViewFormat().
  frame.texture.handle = surface.view();
  frame.width = surface.width();
  frame.height = surface.height();
  frame.colorSpace = surfaceColorSpace(surface.viewFormat(), displayHdr_);
  frame.flipY = surface.flipY();
  // The hook does not tell when the game drew into a shared texture, and
  // asking would need the GPU. So the serial changes on every tick with a
  // shared texture: "may hold new content", not "does". With shared memory it
  // changes when an image was copied.
  frame.serial = frameSerial_;
  // For the same reason the exact present time is unknown; the image is at
  // most one capture interval older than this.
  frame.captureUs = tickUs_;
  frame.cursor = cursorOverlay_;
  return true;
}

void WindowsHookSource::releaseGpu()
{
  current_ = {};
  cursor_.releaseGpu();
  cursorOverlay_ = {};
  // Contended for a pointer exchange at most.
  std::lock_guard<std::mutex> lock(stateMutex_);
  published_ = {};
  currentSerial_ = ++publishedSerial_;
  gpuDevice_.Reset();
  size_ = 0;
}

} // namespace hook
} // namespace shard
