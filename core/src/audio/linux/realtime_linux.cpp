#include "audio/capture_backend.h"
#include "media/clock.h"

#include <errno.h>
#include <pthread.h>
#include <time.h>

#include <cstring>

namespace shard::audio {

struct ThreadRole::Impl {};

// The mix thread runs at normal priority: its 40 ms of slack covers ordinary
// scheduling, and an unprivileged process may not raise itself. Capture
// callbacks run on the sound server's own real-time thread.
ThreadRole::ThreadRole(Role, const char* name)
{
  char shortName[16] = {}; // the kernel's limit, with the terminator
  std::strncpy(shortName, name, sizeof(shortName) - 1);
  pthread_setname_np(pthread_self(), shortName);
}

ThreadRole::~ThreadRole() = default;

DeadlineTimer::DeadlineTimer() = default;
DeadlineTimer::~DeadlineTimer() = default;

void DeadlineTimer::waitUntilUs(int64_t deadlineUs)
{
  timespec deadline = {};
  deadline.tv_sec = static_cast<time_t>(deadlineUs / 1'000'000);
  deadline.tv_nsec = static_cast<long>(deadlineUs % 1'000'000 * 1000);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr) == EINTR) {
  }
}

} // namespace shard::audio
