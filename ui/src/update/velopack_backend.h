#pragma once

// UpdateBackend on the Velopack library, plus the checks the library leaves to
// the application: entries of the feed are validated before they are used, and
// a package is hashed again directly before it is executed.

#include "install_location.h"
#include "update_controller.h"
#include "update_feed.h"
#include "update_storage.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::update {

class VelopackBackend final : public UpdateBackend {
public:
  struct Options {
    InstallLocation location;
    UpdateFeed feed;
    UpdatePreferencesFile* preferences = nullptr; // remembers the verified download
    std::function<void(const char* severity, const std::string&)> log;
    std::vector<std::string> restartArguments;
  };

  explicit VelopackBackend(Options options); // throws UpdateError
  ~VelopackBackend() override;

  std::string currentVersion() const;
  std::string appId() const;

  // The updater shows its own progress window while it replaces the files.
  // Used when an update is installed at startup, where no Shard window is
  // open that would explain the wait.
  void showInstallProgress(bool show);

  std::optional<ReleaseInfo> checkForUpdates() override;
  void downloadUpdate(const DownloadObserver& observer) override;
  void startInstaller() override;
  bool verifyDownloaded(const std::string& version) override;
  void cancel() override;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace shard::update
