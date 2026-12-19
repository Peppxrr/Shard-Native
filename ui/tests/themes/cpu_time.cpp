#include "theme_tests.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <ctime>
#endif

double themetest::cpuSeconds()
{
#ifdef _WIN32
  FILETIME created, ended, system, user;
  if (!GetThreadTimes(GetCurrentThread(), &created, &ended, &system, &user))
    return 0;
  const auto seconds = [](const FILETIME& time) { return ((static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime) / 1e7; };
  return seconds(system) + seconds(user);
#else
  timespec time{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
  return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) / 1e9;
#endif
}
