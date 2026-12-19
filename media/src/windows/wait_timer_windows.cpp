#include "wait_timer.h"

#include <windows.h>

#include <algorithm>
#include <chrono>

namespace shard::media {

int64_t nowUs()
{
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

namespace {

class WindowsWaitTimer final : public WaitTimer {
public:
  WindowsWaitTimer()
  {
    // High-resolution timers do not change the system timer rate, unlike
    // timeBeginPeriod. Windows 10 1803 and later.
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_)
      timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  }
  ~WindowsWaitTimer() override
  {
    CloseHandle(timer_);
    CloseHandle(event_);
  }
  void wait(int64_t untilUs) override
  {
    if (untilUs < 0) {
      WaitForSingleObject(event_, INFINITE);
      return;
    }
    const int64_t remaining = untilUs - nowUs();
    if (remaining <= 0)
      return;
    LARGE_INTEGER due;
    due.QuadPart = -remaining * 10; // relative, in 100 ns
    if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(event_, static_cast<DWORD>(std::max<int64_t>(1, remaining / 1000)));
      return;
    }
    const HANDLE handles[] = {event_, timer_};
    WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    CancelWaitableTimer(timer_);
  }
  void interrupt() override { SetEvent(event_); }

private:
  HANDLE timer_ = nullptr;
  HANDLE event_ = nullptr;
};

} // namespace

std::unique_ptr<WaitTimer> WaitTimer::create() { return std::make_unique<WindowsWaitTimer>(); }

} // namespace shard::media
