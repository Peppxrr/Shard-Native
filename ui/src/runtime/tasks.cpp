#include "runtime/tasks.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

namespace shard::ui::runtime {

namespace {

constexpr size_t kMaxWorkers = 4;
constexpr auto kWorkerIdle = std::chrono::seconds(10);

struct Posted {
  Task task;
  int window;
};

struct Timer {
  TimerId id;
  double due, interval; // interval 0: once
  Task task;
  int window;
};

struct Work {
  std::function<void(const std::atomic<bool>&)> work;
  Task done;
  std::shared_ptr<std::atomic<bool>> cancelled;
  int window;
};

struct State {
  std::mutex mutex;
  std::deque<Posted> posted;
  std::function<void()> wake;
  std::thread::id uiThread;

  // UI thread only.
  std::function<double()> clock;
  detail::Windows windows;
  std::vector<Timer> timers;
  TimerId nextTimer = 1;

  std::condition_variable work;
  std::deque<Work> queue;
  std::vector<std::thread> workers;
  size_t running = 0, idle = 0, live = 0;
  bool stopping = false;
};

State& state()
{
  static State s;
  return s;
}

int currentWindow()
{
  const State& s = state();
  return s.windows.current ? s.windows.current() : 0;
}

void postFor(int window, Task task)
{
  State& s = state();
  std::function<void()> wake;
  {
    const std::lock_guard lock(s.mutex);
    if (s.stopping)
      return;
    if (s.posted.empty())
      wake = s.wake;
    if (window < 0)
      window = s.uiThread == std::this_thread::get_id() ? currentWindow() : 0;
    s.posted.push_back({std::move(task), window});
  }
  if (wake)
    wake();
}

void workerMain()
{
  State& s = state();
  std::unique_lock lock(s.mutex);
  for (;;) {
    if (s.queue.empty()) {
      ++s.idle;
      const bool woken = s.work.wait_for(lock, kWorkerIdle, [&] { return s.stopping || !s.queue.empty(); });
      --s.idle;
      if (s.stopping || !woken)
        break;
    }
    Work job = std::move(s.queue.front());
    s.queue.pop_front();
    ++s.running;
    lock.unlock();
    if (!job.cancelled->load(std::memory_order_relaxed))
      job.work(*job.cancelled);
    job.work = nullptr;
    // The callback goes to the UI thread even when cancelled, because what it
    // captured may only be destroyed there.
    postFor(job.window, [done = std::move(job.done), cancelled = std::move(job.cancelled)] {
      if (done && !cancelled->load(std::memory_order_relaxed))
        done();
    });
    lock.lock();
    --s.running;
  }
  --s.live;
}

} // namespace

void post(Task task) { postFor(-1, std::move(task)); }

double now()
{
  const auto& clock = state().clock;
  return clock ? clock() : 0.0;
}

TimerId after(double seconds, Task task)
{
  State& s = state();
  s.timers.push_back({s.nextTimer, now() + std::max(0.0, seconds), 0, std::move(task), currentWindow()});
  return s.nextTimer++;
}

TimerId every(double seconds, Task task)
{
  State& s = state();
  const double interval = std::max(0.001, seconds);
  s.timers.push_back({s.nextTimer, now() + interval, interval, std::move(task), currentWindow()});
  return s.nextTimer++;
}

void cancelTimer(TimerId id)
{
  std::erase_if(state().timers, [id](const Timer& t) { return t.id == id; });
}

Job background(std::function<void(const std::atomic<bool>&)> work, Task done)
{
  State& s = state();
  Job job;
  job.flag_ = std::make_shared<std::atomic<bool>>(false);
  const std::lock_guard lock(s.mutex);
  if (s.stopping)
    return job;
  s.queue.push_back({std::move(work), std::move(done), job.flag_, currentWindow()});
  if (s.idle < s.queue.size() && s.live < kMaxWorkers) {
    // Workers that gave up waiting have already left; join them here.
    if (!s.live) {
      for (std::thread& t : s.workers)
        t.detach();
      s.workers.clear();
    }
    ++s.live;
    s.workers.emplace_back(workerMain);
  }
  s.work.notify_one();
  return job;
}

namespace detail {

void start(std::function<void()> wake, std::function<double()> clock, Windows windows)
{
  State& s = state();
  const std::lock_guard lock(s.mutex);
  s.wake = std::move(wake);
  s.clock = std::move(clock);
  s.windows = std::move(windows);
  s.uiThread = std::this_thread::get_id();
  s.stopping = false;
}

void stopTimers()
{
  // What a task holds may cancel a timer when it goes.
  std::vector<Timer> timers;
  timers.swap(state().timers);
}

void stop()
{
  State& s = state();
  std::vector<std::thread> workers;
  std::deque<Work> queue;
  {
    const std::lock_guard lock(s.mutex);
    s.stopping = true;
    s.wake = nullptr;
    workers.swap(s.workers);
    queue.swap(s.queue);
    for (Work& w : queue)
      w.cancelled->store(true);
  }
  s.work.notify_all();
  for (std::thread& t : workers)
    t.join();
  s.posted.clear();
  stopTimers();
  s.clock = nullptr;
  s.windows = {};
}

bool run()
{
  State& s = state();
  std::deque<Posted> tasks;
  {
    const std::lock_guard lock(s.mutex);
    tasks.swap(s.posted);
  }
  const int before = currentWindow();
  auto enter = [&s](int window) {
    if (s.windows.enter)
      s.windows.enter(window);
  };
  for (Posted& posted : tasks) {
    enter(posted.window);
    posted.task();
    posted.task = nullptr;
  }
  bool ran = !tasks.empty();

  // Timers may add and cancel timers, so look each one up again.
  const double time = now();
  std::vector<TimerId> due;
  for (const Timer& t : s.timers)
    if (t.due <= time)
      due.push_back(t.id);
  for (const TimerId id : due) {
    const auto it = std::find_if(s.timers.begin(), s.timers.end(), [id](const Timer& t) { return t.id == id; });
    if (it == s.timers.end())
      continue;
    const Task task = it->task;
    const int window = it->window;
    if (it->interval > 0)
      it->due = std::max(it->due + it->interval, time);
    else
      s.timers.erase(it);
    enter(window);
    task();
    ran = true;
  }
  enter(before);
  return ran;
}

double untilNextTimer()
{
  const State& s = state();
  double due = std::numeric_limits<double>::infinity();
  for (const Timer& t : s.timers)
    due = std::min(due, t.due);
  return std::max(0.0, due - now());
}

bool quiet()
{
  State& s = state();
  const std::lock_guard lock(s.mutex);
  return s.posted.empty() && s.queue.empty() && !s.running;
}

} // namespace detail

} // namespace shard::ui::runtime
