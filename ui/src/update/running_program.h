#pragma once

// A program this process started and waits for.

#include <chrono>
#include <optional>

namespace shard::update {

// Destroying the object leaves the program running; it is never ended by
// force.
class RunningProgram {
public:
  virtual ~RunningProgram() = default;
  // The exit code, or nothing while it still runs after `limit`. May be called
  // again.
  virtual std::optional<int> wait(std::chrono::milliseconds limit) = 0;
};

} // namespace shard::update
