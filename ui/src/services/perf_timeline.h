// The core's once-per-second performance samples: the last hour in memory for
// the page, the whole session in a file for diagnostics.
#pragma once

#include "services/session_log.h"
#include "services/text.h"

#include "shard/contract/rpc.h"

#include <vector>

namespace shard::ui::services {

// UI thread only.
class PerfTimeline {
public:
  static constexpr size_t kMaxSamples = 3600;

  PerfTimeline(const std::string& logsDirectory, Worker& worker)
      : log_({joinPath(logsDirectory, "perf"), "perf", 4, 50ull << 20}, worker)
  {
  }

  void add(contract::PerfSample sample)
  {
    log_.append(toJson(sample).dump());
    samples_.push_back(std::move(sample));
    if (samples_.size() > kMaxSamples)
      samples_.erase(samples_.begin());
  }
  const std::vector<contract::PerfSample>& samples() const { return samples_; }
  SessionLog& log() { return log_; }

private:
  std::vector<contract::PerfSample> samples_;
  SessionLog log_;
};

} // namespace shard::ui::services
