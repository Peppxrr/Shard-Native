#include "compositor/frame_pacer.h"

#include "log.h"
#include "media/clock.h"

#include <windows.h>
#include <avrt.h>

namespace shard {

namespace {

class PacerWindows final : public FramePacer {
public:
  PacerWindows()
  {
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    // High-resolution timers (Windows 10 1803) are accurate to well under a
    // millisecond without raising the global timer resolution.
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_)
      timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    DWORD task = 0;
    // The multimedia class scheduler keeps this thread running while a game
    // uses every core.
    mmcss_ = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    if (mmcss_)
      AvSetMmThreadPriority(mmcss_, AVRT_PRIORITY_HIGH);
    else {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
      logFormat("[video][info] multimedia scheduling unavailable (%lu)", GetLastError());
    }
    SetThreadDescription(GetCurrentThread(), L"shard render");
  }

  ~PacerWindows() override
  {
    if (mmcss_)
      AvRevertMmThreadCharacteristics(mmcss_);
    if (timer_)
      CloseHandle(timer_);
    if (wake_)
      CloseHandle(wake_);
  }

  void sleepUntil(int64_t us) override
  {
    const int64_t wait = us - mediaNowUs();
    if (wait <= 0)
      return;
    LARGE_INTEGER due;
    due.QuadPart = -wait * 10; // relative, 100 ns units
    if (!timer_ || !SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) {
      WaitForSingleObject(wake_, static_cast<DWORD>(wait / 1000));
      return;
    }
    const HANDLE handles[] = {timer_, wake_};
    WaitForMultipleObjects(2, handles, FALSE, INFINITE);
  }

  void wake() override { SetEvent(wake_); }

private:
  HANDLE timer_ = nullptr;
  HANDLE wake_ = nullptr;
  HANDLE mmcss_ = nullptr;
};

} // namespace

std::unique_ptr<FramePacer> FramePacer::create() { return std::make_unique<PacerWindows>(); }

} // namespace shard
