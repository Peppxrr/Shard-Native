// Lost-frame history used to mark clips and recordings.
// PerfMonitor implements it; the ring and recorder only read it.
#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>

namespace shard {

class LagSource {
public:
  virtual ~LagSource() = default;
  // ClipLagInfo (shared contract) for [startUs, endUs) on the media clock with
  // segment times relative to startUs, or null when not covered by history.
  virtual nlohmann::json lagJson(int64_t startUs, int64_t endUs) const = 0;
};

} // namespace shard
