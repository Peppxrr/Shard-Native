#pragma once

#include "test_util.h"
#include "update/update_controller.h"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace updatetest {

using shard::contract::UpdateState;
using shard::update::DownloadObserver;
using shard::update::ReleaseInfo;

// Stands in for the update library. Every step can be replaced.
struct FakeBackend : shard::update::UpdateBackend {
  std::atomic<int> checks{0}, downloads{0}, installs{0}, cancels{0};
  std::function<std::optional<ReleaseInfo>()> onCheck = [] {
    return std::optional<ReleaseInfo>(ReleaseInfo{"0.2.1", "<p>Fixed capture.</p>"});
  };
  std::function<void(const DownloadObserver&)> onDownload = [](const DownloadObserver&) {};
  std::function<void()> onInstall = [] {};
  std::function<bool(const std::string&)> onVerify = [](const std::string&) { return true; };

  std::optional<ReleaseInfo> checkForUpdates() override { return ++checks, onCheck(); }
  void downloadUpdate(const DownloadObserver& observer) override { ++downloads, onDownload(observer); }
  void startInstaller() override { ++installs, onInstall(); }
  bool verifyDownloaded(const std::string& version) override { return onVerify(version); }
  void cancel() override { ++cancels; }
};

void runControllerTests();
void runServiceTests();
void runStorageTests();
void runVelopackTests();
void runMigrationTests();
void runViewTests();
#ifdef _WIN32
void runWindowsTests();
#endif

} // namespace updatetest
