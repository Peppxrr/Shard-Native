#include "services/worker.h"

#include "platform/threads.h"

#include <future>

namespace shard::ui::services {

Worker::Worker(std::string name) : thread_([this, name = std::move(name)] { run(name); }) {}

Worker::~Worker()
{
  stop();
}

bool Worker::post(Task task)
{
  {
    const std::lock_guard lock(mutex_);
    if (stopping_)
      return false;
    tasks_.push_back(std::move(task));
  }
  wake_.notify_one();
  return true;
}

Worker::TimerId Worker::after(std::chrono::milliseconds delay, Task task)
{
  TimerId id = 0;
  {
    const std::lock_guard lock(mutex_);
    id = nextTimer_++;
    if (!stopping_)
      timers_.emplace(std::chrono::steady_clock::now() + delay, std::pair(id, std::move(task)));
  }
  wake_.notify_one();
  return id;
}

void Worker::cancel(TimerId id)
{
  if (!id)
    return;
  Task dropped; // destroyed outside the lock: it may own arbitrary state
  const std::lock_guard lock(mutex_);
  for (auto it = timers_.begin(); it != timers_.end(); ++it)
    if (it->second.first == id) {
      dropped = std::move(it->second.second);
      timers_.erase(it);
      return;
    }
}

void Worker::stop()
{
  {
    const std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_one();
  if (thread_.joinable())
    thread_.join();
}

void Worker::runSync(Task task)
{
  std::promise<void> done;
  auto finished = done.get_future();
  if (post([&] {
        task();
        done.set_value();
      }))
    finished.wait();
}

void Worker::run(const std::string& name)
{
  platform::setThreadName(name);
  std::unique_lock lock(mutex_);
  for (;;) {
    Task task;
    if (!timers_.empty() && timers_.begin()->first <= std::chrono::steady_clock::now() && !stopping_) {
      task = std::move(timers_.begin()->second.second);
      timers_.erase(timers_.begin());
    } else if (!tasks_.empty()) {
      task = std::move(tasks_.front());
      tasks_.pop_front();
    } else if (stopping_) {
      break;
    } else if (timers_.empty()) {
      wake_.wait(lock);
      continue;
    } else {
      wake_.wait_until(lock, timers_.begin()->first);
      continue;
    }
    lock.unlock();
    task();
    task = nullptr; // release captures before taking the lock again
    lock.lock();
  }
  auto timers = std::move(timers_);
  lock.unlock();
}

} // namespace shard::ui::services
