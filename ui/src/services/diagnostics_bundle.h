// The zip people attach to bug reports, and the playback report.
#pragma once

#include "platform/system_info.h"
#include "services/app_services.h"
#include "services/session_log.h"
#include "services/zip_writer.h"

namespace shard::ui::services {

struct DiagnosticsFacts {
  std::string appVersion;
  bool packaged = false;
  platform::SystemInfo system;
  contract::Settings settings;
  contract::RecordingPriorityStatus priority;
  std::string launchMode; // how the core was started
  // state.get of the running core; null when there is none.
  nlohmann::json coreState;
  nlohmann::json lastSession; // last perf session a core reported, or null
  std::string fatal;          // why the core is gone, when it gave up
  std::optional<contract::PerfSample> latestSample;
};

nlohmann::json diagnosticsSystemInfo(const DiagnosticsFacts& facts);
// The newest 50 clips. File names only: folders can carry private names.
nlohmann::json diagnosticsClips(const std::vector<contract::ClipRecord>& clips);

// Blocks: flushes and reads the logs, with this and two earlier sessions each.
std::vector<ZipMember> diagnosticsMembers(const nlohmann::json& systemInfo, const nlohmann::json& clips,
                                          SessionLog& console, SessionLog& perf);
std::string diagnosticsFileName();

// Text for the clipboard. Throws std::runtime_error when `sample` is not an
// object or is unreasonably large.
std::string playbackReport(const std::string& appVersion, const platform::SystemInfo& system, const nlohmann::json& sample);

} // namespace shard::ui::services
