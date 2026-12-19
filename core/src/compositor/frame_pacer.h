// Precise sleeping for the render thread.
#pragma once

#include <cstdint>
#include <memory>

namespace shard {

class FramePacer {
public:
  // Create, wait and destroy on the render thread; wake() from any thread.
  static std::unique_ptr<FramePacer> create();
  virtual ~FramePacer() = default;
  // Sleep until `us` on the media clock. Returns early after wake().
  virtual void sleepUntil(int64_t us) = 0;
  virtual void wake() = 0;
};

} // namespace shard
