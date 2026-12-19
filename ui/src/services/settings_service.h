// settings.json behind the settings pages. Reading, upgrading and the replay
// rules live in shard_shared; this adds saving without blocking, the pickers,
// and a copy other threads may read.
#pragma once

#include "platform/shell.h"
#include "services/app_services.h"
#include "services/worker.h"

#include <mutex>

namespace shard::ui::services {

struct SettingsOptions {
  std::string userDataDir;
  Executor executor;
  Worker* files = nullptr;   // writes
  Worker* dialogs = nullptr; // waits for the user
  platform::Shell* shell = nullptr;
};

// {"version":9, ...} at `path` when there is no file yet. The core owns it.
void seedGamesFile(const std::string& path);

class SettingsManager final : public SettingsService {
public:
  // Reads the file: small, and everything else needs it. Defaults when it is
  // missing or damaged.
  explicit SettingsManager(SettingsOptions options);

  const contract::Settings& get() const override { return current_; }
  // Takes effect at once; `done` follows the write. When the file cannot be
  // written, the settings stay in effect until the app closes.
  void save(contract::Settings next, Callback<contract::Settings> done = {}) override;
  bool needsRestart(const contract::Settings& draft) const override;
  void pickClipsFolder(Callback<std::string> done) override;
  void pickClipSound(Callback<std::string> done) override;

  // The one setting that save() leaves alone.
  void setRecordingPriority(bool enabled, StatusCallback done = {});
  contract::Settings snapshot() const; // any thread

private:
  void store(contract::Settings next, StatusCallback done);

  SettingsOptions options_;
  std::string path_;
  contract::Settings current_; // UI thread
  bool startedWithAcceleration_ = true;
  mutable std::mutex mutex_;
  contract::Settings shared_;
  uint64_t version_ = 0;
};

} // namespace shard::ui::services
