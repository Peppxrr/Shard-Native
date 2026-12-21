#pragma once

#include "services/async.h"
#include "test_util.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>

namespace servicestest {

// Stands in for the UI thread: tasks wait until the test runs them.
class TestLoop {
public:
  shard::ui::services::Executor executor()
  {
    return [this](shard::ui::services::Task task) {
      const std::lock_guard lock(mutex_);
      tasks_.push_back(std::move(task));
      ready_.notify_all();
    };
  }
  // Runs everything queued, including tasks queued meanwhile.
  int drain()
  {
    for (int count = 0;; ++count) {
      shard::ui::services::Task task;
      {
        const std::lock_guard lock(mutex_);
        if (tasks_.empty())
          return count;
        task = std::move(tasks_.front());
        tasks_.pop_front();
      }
      task();
    }
  }
  // Runs tasks until `done` holds. False on timeout.
  bool until(const std::function<bool()>& done, std::chrono::milliseconds timeout = std::chrono::seconds(10))
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
      drain();
      if (done())
        return true;
      if (std::chrono::steady_clock::now() >= deadline)
        return false;
      std::unique_lock lock(mutex_);
      ready_.wait_for(lock, std::chrono::milliseconds(20), [&] { return !tasks_.empty(); });
    }
  }

private:
  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<shard::ui::services::Task> tasks_;
};

// Runs this program as a scripted shardcore when the environment asks for it.
std::optional<int> runAsFakeCore(int argc, char** argv);
std::string testExecutable();
bool waitForProcessEnd(uint32_t pid, std::chrono::milliseconds timeout);

void runAppTests();
void runCaptureTests();
void runCoreTests();
void runDesktopTests();
void runDiagnosticsTests();
void runFacadeTests();
void runHotkeysTests();
void runIconTests();
void runLibraryTests();
void runOwnFilesTests();
void runSettingsTests();

} // namespace servicestest
