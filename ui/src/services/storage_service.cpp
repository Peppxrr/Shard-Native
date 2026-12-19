#include "services/storage_service.h"

namespace shard::ui::services {

StorageManager::StorageManager(StorageOptions options) : options_(std::move(options)) {}

library::StorageWatchdog& StorageManager::watchdog(library::Library& library)
{
  if (!watchdog_)
    watchdog_ = std::make_unique<library::StorageWatchdog>(library, [this] {
      auto settings = options_.settings();
      // A pass ends when its settings change, so this is how stop() ends one.
      if (stopped_)
        settings.autoCleanup = !settings.autoCleanup;
      return settings;
    });
  return *watchdog_;
}

void StorageManager::start()
{
  check();
  schedule();
}

void StorageManager::schedule()
{
  options_.timers->after(options_.interval, [this] {
    check();
    schedule();
  });
}

void StorageManager::stop()
{
  stopped_ = true;
}

void StorageManager::check()
{
  if (!stopped_ && !checkQueued_.exchange(true))
    pass(std::nullopt, {});
}

void StorageManager::cleanUpNow(double maxBytes, Callback<int> done)
{
  pass(maxBytes, std::move(done));
}

void StorageManager::pass(std::optional<double> approvedBytes, Callback<int> done)
{
  struct Outcome {
    int deleted = 0;
    policy::StorageStatus status;
  };
  const auto outcome = std::make_shared<Outcome>();
  options_.library->withDatabase(
      [this, approvedBytes, outcome](library::Library& library) {
        if (!approvedBytes)
          checkQueued_ = false;
        if (stopped_)
          return false;
        auto& cleanup = watchdog(library);
        outcome->deleted = approvedBytes ? cleanup.cleanUpNow(*approvedBytes) : cleanup.check();
        outcome->status = cleanup.status();
        if (cleanup.lastPassBusy() && outcome->status.reason == "cleaning")
          outcome->status.reason = "busy";
        return outcome->deleted > 0;
      },
      [this, weak = std::weak_ptr<int>(alive_), outcome, done = std::move(done)](const Status& result) {
        if (weak.lock()) {
          if (!result)
            options_.log("[storage] Cleanup paused: " + result.error());
          else if (!stopped_) {
            status_ = outcome->status;
            changed.emit(status_);
            if (outcome->deleted > 0)
              options_.cleaned(outcome->deleted);
          }
        }
        if (done)
          done(result ? Result<int>::success(outcome->deleted) : Result<int>::failure(result.error()));
      });
}

void StorageManager::preview(const contract::StorageSettings& draft, Callback<policy::StorageStatus> done)
{
  const auto status = std::make_shared<policy::StorageStatus>();
  options_.library->withDatabase(
      [this, draft, status](library::Library& library) {
        *status = watchdog(library).status(draft);
        return false;
      },
      [status, done = std::move(done)](const Status& result) {
        if (done)
          done(result ? Result<policy::StorageStatus>::success(*status)
                      : Result<policy::StorageStatus>::failure(result.error()));
      });
}

} // namespace shard::ui::services
