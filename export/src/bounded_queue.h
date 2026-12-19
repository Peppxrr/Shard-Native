// Hands pictures from one thread to the next and keeps the faster one waiting.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

namespace shard::exporter {

template <class T>
class BoundedQueue {
public:
  explicit BoundedQueue(size_t limit) : limit_(limit) {}

  // False once the queue was aborted.
  bool push(T item)
  {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [&] { return aborted_ || items_.size() < limit_; });
    if (aborted_)
      return false;
    items_.push_back(std::move(item));
    wake_.notify_all();
    return true;
  }
  // Empty at the end and after an abort.
  std::optional<T> pop()
  {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [&] { return aborted_ || ended_ || !items_.empty(); });
    if (aborted_ || items_.empty())
      return std::nullopt;
    T item = std::move(items_.front());
    items_.pop_front();
    wake_.notify_all();
    return item;
  }
  void end()
  {
    std::lock_guard lock(mutex_);
    ended_ = true;
    wake_.notify_all();
  }
  void abort()
  {
    std::lock_guard lock(mutex_);
    aborted_ = true;
    items_.clear();
    wake_.notify_all();
  }

private:
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<T> items_;
  const size_t limit_;
  bool ended_ = false;
  bool aborted_ = false;
};

} // namespace shard::exporter
