// Waits for points in time more precisely than the scheduler tick, which is
// 15.6 ms on Windows: a frame would otherwise be announced up to a frame late.
#pragma once

#include <cstdint>
#include <memory>

namespace shard::media {

// Steady-clock microseconds.
int64_t nowUs();

class WaitTimer {
public:
  virtual ~WaitTimer() = default;
  // Returns at `untilUs` or after interrupt(), whichever comes first. A
  // negative time waits for interrupt() only. An interrupt that arrives
  // between two waits ends the next one.
  virtual void wait(int64_t untilUs) = 0;
  virtual void interrupt() = 0;

  static std::unique_ptr<WaitTimer> create();
};

} // namespace shard::media
