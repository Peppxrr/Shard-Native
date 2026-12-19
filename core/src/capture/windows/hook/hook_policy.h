// When to try to attach to a game, and when an attempt has failed.
//
// Pure decisions with the clock passed in. The intervals are OBS's game-capture
// defaults at the "normal" hook rate plus the initialization timeout of Shard's
// old OBS patch.
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace shard::hook {

struct HookTiming {
  int64_t retryMs = 2000;
  // After the target refused the hook or its surface could not be opened.
  int64_t errorRetryMs = 4000;
  // A game that appeared while we were waiting for it still loads modules and
  // other overlays' hooks. Injecting into that has crashed games.
  int64_t targetStartupMs = 3000;
  // A launched helper must lead to a capture within this time.
  int64_t initTimeoutMs = 10000;
  // How often to look for the hook's objects while the helper works.
  int64_t helperPollMs = 100;
  int64_t livenessMs = 500;
};

// The time of the next attempt on the current target.
class AttachSchedule {
public:
  static constexpr int64_t kNever = std::numeric_limits<int64_t>::max();

  explicit AttachSchedule(HookTiming timing = {}) : timing_(timing) {}

  // A new target or an explicit retry. A window that exists already does not
  // get the startup delay: the caller found it running.
  void requestNow(int64_t nowMs)
  {
    nextMs_ = nowMs;
    latched_ = false;
    waitForStartup_ = false;
  }
  void stop()
  {
    nextMs_ = kNever;
    latched_ = waitForStartup_ = false;
  }

  bool due(int64_t nowMs) const { return !latched_ && nowMs >= nextMs_; }
  int64_t nextMs() const { return latched_ ? kNever : nextMs_; }
  bool latched() const { return latched_; }

  void noWindow(int64_t nowMs)
  {
    waitForStartup_ = true;
    nextMs_ = nowMs + timing_.retryMs;
  }
  // The target has a window. False when it has just started and must be left
  // alone for a moment; a process that already contains the hook never waits.
  bool windowFound(int64_t nowMs, bool alreadyHooked)
  {
    const bool wait = waitForStartup_ && !alreadyHooked;
    waitForStartup_ = false;
    if (wait)
      nextMs_ = nowMs + timing_.targetStartupMs;
    return !wait;
  }
  void attachFailed(int64_t nowMs) { nextMs_ = nowMs + timing_.retryMs; }
  void captureFailed(int64_t nowMs) { nextMs_ = nowMs + timing_.errorRetryMs; }
  void helperPending(int64_t nowMs) { nextMs_ = nowMs + timing_.helperPollMs; }
  void notBefore(int64_t atMs) { nextMs_ = std::max(nextMs_, atMs); }
  // Nothing will change by itself (a payload that failed verification): wait
  // for requestNow().
  void latchError() { latched_ = true; }

private:
  HookTiming timing_;
  int64_t nextMs_ = kNever;
  bool latched_ = false;
  bool waitForStartup_ = false;
};

// Bookkeeping of inject-helper launches. One helper runs at a time, and a
// target gets one launch per initialization timeout, so a target that never
// loads the DLL is not flooded with helpers.
class HelperGate {
public:
  explicit HelperGate(HookTiming timing = {}) : timing_(timing) {}

  void launched(uint32_t pid, int64_t nowMs)
  {
    pid_ = pid;
    startedMs_ = nowMs;
    running_ = true;
  }
  void exited() { running_ = false; }
  // The launch did its job; an old launch must not time out a later attach.
  void captured() { pid_ = 0; }

  bool running() const { return running_; }
  bool launchedFor(uint32_t pid) const { return pid && pid_ == pid; }
  int64_t retryAtMs() const { return startedMs_ + timing_.initTimeoutMs; }

  bool blocked(uint32_t pid, int64_t nowMs) const
  {
    return running_ || (launchedFor(pid) && nowMs < retryAtMs());
  }
  // Only an attach that launched the helper for this target can time out. An
  // existing hook answers when the game presents again, which can take as long
  // as the game stays minimized.
  bool timedOut(uint32_t pid, int64_t waitingSinceMs, int64_t nowMs) const
  {
    return launchedFor(pid) && !running_ && nowMs - waitingSinceMs >= timing_.initTimeoutMs;
  }

private:
  HookTiming timing_;
  uint32_t pid_ = 0;
  int64_t startedMs_ = 0;
  bool running_ = false;
};

// When to repeat a failed measurement of the graphics offsets. Each one starts a
// program that creates Direct3D devices, so a persistent failure must not cause
// one per attach.
class OffsetsRetry {
public:
  bool due(int64_t nowMs) const { return nowMs >= nextMs_; }
  void failed(int64_t nowMs)
  {
    constexpr int64_t kDelaysMs[] = {10'000, 60'000, 600'000};
    nextMs_ = nowMs + kDelaysMs[std::min(failures_, 2)];
    failures_ = std::min(failures_ + 1, 1000);
  }
  int failures() const { return failures_; }

private:
  int failures_ = 0;
  int64_t nextMs_ = std::numeric_limits<int64_t>::min();
};

// A process for as long as Windows runs; a pid alone is given out again.
struct ProcessKey {
  uint32_t pid = 0;
  uint64_t startedAt = 0;
  bool operator==(const ProcessKey&) const = default;
};

// Capture through system memory for a game whose textures we cannot open,
// because it renders on another GPU. Tried once per process: Direct3D 12 and
// Vulkan captures ignore the request, and attaching again would never end.
class SharedMemoryFallback {
public:
  // True when shared memory is the next thing to try, false when that was it.
  bool textureFailed(const ProcessKey& process)
  {
    gaveUp_ = active(process);
    process_ = process;
    return !gaveUp_;
  }
  bool active(const ProcessKey& process) const { return process_.pid && process_ == process; }
  bool gaveUp(const ProcessKey& process) const { return gaveUp_ && active(process); }
  // Somebody asked for another attempt.
  void tryAgain() { gaveUp_ = false; }

private:
  ProcessKey process_;
  bool gaveUp_ = false;
};

} // namespace shard::hook
