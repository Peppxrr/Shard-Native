// A named thread that runs tasks in order, with timers. Every service that
// blocks or keeps state away from the UI thread owns one; "only touched on the
// worker" replaces locks.
#pragma once

#include "services/async.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace shard::ui::services {

class Worker {
public:
  using TimerId = uint64_t;

  explicit Worker(std::string name);
  // Stops; see stop().
  ~Worker();
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;

  // False when the worker has stopped and the task will never run.
  bool post(Task task);
  // Runs `task` after `delay` unless cancelled. Returns a non-zero id.
  TimerId after(std::chrono::milliseconds delay, Task task);
  void cancel(TimerId id);

  // Finishes the tasks queued so far, drops timers, and ends the thread.
  // Later posts are refused. Must not be called from the worker itself.
  void stop();
  bool onThread() const { return std::this_thread::get_id() == thread_.get_id(); }

  // Runs `task` and waits for it; does nothing after stop(). For tests and
  // shutdown only.
  void runSync(Task task);

private:
  void run(const std::string& name);

  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Task> tasks_;
  std::multimap<std::chrono::steady_clock::time_point, std::pair<TimerId, Task>> timers_;
  TimerId nextTimer_ = 1;
  bool stopping_ = false;
  std::thread thread_; // last member: starts when everything else is ready
};

} // namespace shard::ui::services
