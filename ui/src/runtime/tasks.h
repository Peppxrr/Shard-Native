// Getting work onto and off the UI thread.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

namespace shard::ui::runtime {

using Task = std::function<void()>;

// Runs `task` on the UI thread, later and in order. Any thread may call it. It
// never runs inline and fits services::Executor.
void post(Task task);

// UI thread only. Timers keep running while the window is hidden, so stop the
// ones that only matter for drawing.
using TimerId = uint64_t;
TimerId after(double seconds, Task task);
TimerId every(double seconds, Task task);
void cancelTimer(TimerId id);

// Seconds on the clock that timers and animations use. Screenshots run on a
// simulated one.
double now();

// A background job that its owner can give up on. Destroying the handle
// cancels: `done` will not run any more and `work` should look at
// cancelled() between steps.
class Job {
public:
  Job() = default;
  Job(Job&&) = default;
  Job& operator=(Job&& other) noexcept
  {
    cancel();
    flag_ = std::move(other.flag_);
    return *this;
  }
  ~Job() { cancel(); }
  void cancel()
  {
    if (flag_)
      flag_->store(true, std::memory_order_relaxed);
    flag_.reset();
  }
  // Let it finish without anyone holding the handle.
  void detach() { flag_.reset(); }

private:
  friend Job background(std::function<void(const std::atomic<bool>&)>, Task);
  std::shared_ptr<std::atomic<bool>> flag_;
};

// Runs `work` on a worker thread, then `done` on the UI thread unless the job
// was cancelled. For short CPU or file work; a few threads serve everyone.
[[nodiscard]] Job background(std::function<void(const std::atomic<bool>& cancelled)> work, Task done = {});

template <class T>
[[nodiscard]] Job background(std::function<T(const std::atomic<bool>& cancelled)> work, std::function<void(T)> done)
{
  auto result = std::make_shared<T>();
  return background([work = std::move(work), result](const std::atomic<bool>& cancelled) { *result = work(cancelled); },
                    Task([done = std::move(done), result] { done(std::move(*result)); }));
}

// Used by the event loop only.
namespace detail {
// A task runs for the window that posted it, and a job's callback for the one
// that started the job. What other threads post belongs to the main window, 0.
struct Windows {
  std::function<int()> current;
  std::function<void(int)> enter;
};
void start(std::function<void()> wake, std::function<double()> clock, Windows windows);
void stopTimers();
void stop();
// Runs posted tasks and due timers. Returns true if anything ran.
bool run();
double untilNextTimer(); // seconds, infinity without timers
bool quiet();            // nothing posted and no job running
} // namespace detail

} // namespace shard::ui::runtime
