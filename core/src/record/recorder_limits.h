// Limits of the recorder. Tests lower them before recording to reach the
// overflow paths without queueing hundreds of megabytes.
#pragma once

#include <cstdint>

namespace shard {

struct RecorderLimits {
  // How much encoded data may wait for the disk. The old mux helper buffered
  // the same amount before it blocked the encoder; here the overflow is
  // dropped instead.
  int64_t queueBytes = 256LL * 1024 * 1024;
  // Audio costs little and keeps the timeline alive while video is dropped.
  int64_t audioReserveBytes = 16LL * 1024 * 1024;
  // Recording into less free space than this would end in a failed file within
  // seconds, and automatic recording would start the next one.
  uint64_t minFreeBytes = 64ULL * 1024 * 1024;
  // No packet of any kind for this long: the PC was asleep.
  int64_t pauseUs = 10'000'000;
};

RecorderLimits& recorderLimits();

} // namespace shard
