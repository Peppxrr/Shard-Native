// Runs one export job: picks the fastest way that fits, falls back to slower
// ones, and lowers bitrate and resolution until the file fits the size limit.
#pragma once

#include "shard/export/protocol.h"

#include <functional>

namespace shard::exporter {

struct JobEvents {
  std::function<void(const ExportUpdate&)> update;
  std::function<bool()> cancelled; // any thread
};

// Never throws. Leaves nothing behind unless the outcome is ok.
ExportOutcome runExport(const ExportJob& job, const JobEvents& events);

} // namespace shard::exporter
