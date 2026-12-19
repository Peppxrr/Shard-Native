// The media clock.
//
// Every timestamp in the capture -> encode -> replay path is microseconds on
// std::chrono::steady_clock, never relative to when a source, encoder or output
// started. A hotkey press, a video frame and an audio block from the same
// moment therefore carry the same number, so a clip request needs no mapping
// onto a separate media timeline and late video can never shift audio.
//
// Windows: MSVC's steady_clock is QueryPerformanceCounter scaled to ns, the
// clock WGC (SystemRelativeTime) and WASAPI (qpcPosition) report in 100 ns
// units; mediaUsFromQpc100ns() converts those.
// Linux: steady_clock is CLOCK_MONOTONIC, which PipeWire buffers use.
#pragma once

#include <chrono>
#include <cstdint>

namespace shard {

inline int64_t mediaNowUs()
{
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

inline int64_t mediaUsFromQpc100ns(int64_t qpc100ns) { return qpc100ns / 10; }

} // namespace shard
