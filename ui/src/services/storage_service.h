// Automatic cleanup behind the storage page. Which clips go is decided by
// shard_shared; this runs the passes on the library's database thread.
#pragma once

#include "services/library_service.h"

#include "shard/library/storage_watchdog.h"

namespace shard::ui::services {

struct StorageOptions {
  std::string userDataDir;
  Executor executor;
  LibraryManager* library = nullptr;
  std::function<contract::StorageSettings()> settings; // saved values, any thread
  std::function<void(int count)> cleaned;              // UI thread, count > 0
  std::function<void(const std::string& text)> log;
  Worker* timers = nullptr;
  std::chrono::milliseconds interval = std::chrono::minutes(5);
};

class StorageManager final : public StorageService {
public:
  explicit StorageManager(StorageOptions options);

  void start(); // checks now and every five minutes
  void stop();  // ends a running pass after the file it is at
  // After a save, an import or a deletion. Requests share one pass.
  void check();

  const policy::StorageStatus& status() const override { return status_; }
  void preview(const contract::StorageSettings& draft, Callback<policy::StorageStatus> done) override;
  void cleanUpNow(double maxBytes, Callback<int> done = {}) override;
  std::string defaultClipsFolder() const override { return options_.userDataDir; }

private:
  void pass(std::optional<double> approvedBytes, Callback<int> done);
  void schedule();
  library::StorageWatchdog& watchdog(library::Library& library);

  StorageOptions options_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  policy::StorageStatus status_;
  std::atomic<bool> checkQueued_{false};
  std::atomic<bool> stopped_{false};
  std::unique_ptr<library::StorageWatchdog> watchdog_; // database thread
};

} // namespace shard::ui::services
