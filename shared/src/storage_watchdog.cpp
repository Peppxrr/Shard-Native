#include "shard/library/storage_watchdog.h"

#include "shard/util/json.h"

#include <chrono>
#include <cmath>

namespace shard::library {

namespace {

double nowMs()
{
  return static_cast<double>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

} // namespace

StorageWatchdog::StorageWatchdog(Library& library, SettingsProvider savedSettings)
    : library_(library), savedSettings_(std::move(savedSettings))
{
}

void StorageWatchdog::stop()
{
  stopped_ = true;
}

policy::StorageStatus StorageWatchdog::status(const std::optional<contract::StorageSettings>& draft)
{
  const contract::StorageSettings settings = draft ? *draft : savedSettings_();
  return policy::planStorageCleanup(library_.storageSnapshot(), settings, nowMs()).status;
}

int StorageWatchdog::check()
{
  if (stopped_)
    return 0;
  return runPass(std::nullopt);
}

int StorageWatchdog::cleanUpNow(double maxBytes)
{
  if (stopped_)
    return 0;
  return runPass(maxBytes);
}

int StorageWatchdog::runPass(std::optional<double> approvedBytes)
{
  const contract::StorageSettings settings = savedSettings_();
  const bool approved = approvedBytes.has_value();
  const auto plan = policy::planStorageCleanup(library_.storageSnapshot(), settings, nowMs(), approved);
  std::vector<std::string> ids;
  if (!(approved && plan.status.reclaimBytes > *approvedBytes))
    ids = plan.ids;
  int deleted = 0;
  bool busy = false;
  for (const auto& id : ids) {
    const contract::StorageSettings current = savedSettings_();
    if (stopped_ || current.autoCleanup != settings.autoCleanup || current.limitGb != settings.limitGb ||
        current.deleteEdited != settings.deleteEdited)
      break;
    try {
      // The library re-plans before each unlink; a changed plan ends the pass.
      if (!library_.deleteForStorage(id, settings, nowMs(), approved))
        break;
      ++deleted;
    } catch (...) {
      // Stop rather than substituting newer files for a busy candidate.
      busy = true;
      break;
    }
  }
  deletedTotal_ += deleted;
  lastPassBusy_ = busy;
  return deleted;
}

} // namespace shard::library
