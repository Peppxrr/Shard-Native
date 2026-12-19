#include "wait_timer.h"

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace shard::media {

int64_t nowUs()
{
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

namespace {

class LinuxWaitTimer final : public WaitTimer {
public:
  void wait(int64_t untilUs) override
  {
    std::unique_lock lock(mutex_);
    const auto interrupted = [this] { return interrupted_; };
    if (untilUs < 0)
      signal_.wait(lock, interrupted);
    else
      signal_.wait_until(lock, std::chrono::steady_clock::time_point(std::chrono::microseconds(untilUs)), interrupted);
    interrupted_ = false;
  }
  void interrupt() override
  {
    {
      std::lock_guard lock(mutex_);
      interrupted_ = true;
    }
    signal_.notify_one();
  }

private:
  std::mutex mutex_;
  std::condition_variable signal_;
  bool interrupted_ = false;
};

} // namespace

std::unique_ptr<WaitTimer> WaitTimer::create() { return std::make_unique<LinuxWaitTimer>(); }

} // namespace shard::media
