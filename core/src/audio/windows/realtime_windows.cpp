#include "audio/capture_backend.h"
#include "media/clock.h"

#include <windows.h>

#include <avrt.h>
#include <combaseapi.h>

#include <algorithm>
#include <string>

namespace shard::audio {

// Capture threads only move a packet and must never miss the device's period:
// "Pro Audio". The mix thread also runs the sinks (AAC encoding) and has 40 ms
// of slack, so it uses "Audio" like libobs' audio thread.
struct ThreadRole::Impl {
  HANDLE task = nullptr;
  bool com = false;
};

ThreadRole::ThreadRole(Role role, const char* name) : impl_(std::make_unique<Impl>())
{
  SetThreadDescription(GetCurrentThread(), std::wstring(name, name + std::char_traits<char>::length(name)).c_str());
  if (role != Role::Mix)
    impl_->com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  DWORD index = 0;
  if (role == Role::Capture)
    impl_->task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &index);
  if (!impl_->task && role != Role::Control)
    impl_->task = AvSetMmThreadCharacteristicsW(L"Audio", &index);
}

ThreadRole::~ThreadRole()
{
  if (impl_->task)
    AvRevertMmThreadCharacteristics(impl_->task);
  if (impl_->com)
    CoUninitialize();
}

DeadlineTimer::DeadlineTimer()
{
  // High resolution needs Windows 10 1803; the plain timer is good to about
  // 15 ms, which the mix latency also absorbs.
  timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (!timer_)
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
}

DeadlineTimer::~DeadlineTimer()
{
  if (timer_)
    CloseHandle(timer_);
}

void DeadlineTimer::waitUntilUs(int64_t deadlineUs)
{
  const int64_t left = deadlineUs - mediaNowUs();
  if (left <= 0)
    return;
  LARGE_INTEGER due;
  due.QuadPart = -left * 10; // relative, 100 ns units
  if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE))
    WaitForSingleObject(timer_, INFINITE);
  else
    Sleep(static_cast<DWORD>(left / 1000 + 1));
}

} // namespace shard::audio
