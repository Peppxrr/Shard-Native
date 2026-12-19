#pragma once

// The updater as the application shell uses it: startup handling, the check
// schedule, a worker thread for everything that blocks, and the rules for
// when an update has to wait.
//
// Order of a start:
//   1. runInstallerHooks()             before anything else; main() does it
//   2. openUpdateService()
//   3. if (service->beforeLaunch(..)) return;   an update is being installed
//   4. create the window, start capture
//   5. service->startChecks()
//   6. service->stop() before the hooks' targets are destroyed

#include "update_controller.h"
#include "update_feed.h"
#include "update_log.h"
#include "update_storage.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace shard::update {

// What the user is doing that a restart would interrupt.
struct Activity {
  bool exporting = false;
  bool recording = false;
  bool gameRunning = false;
};

// Why Shard cannot restart now, or nothing.
std::optional<std::string> restartBlocker(const Activity& activity);

// Hooks run on the updater's worker thread unless noted.
struct ShellHooks {
  std::function<void(const contract::UpdateState&)> publish; // any thread
  std::function<void(const contract::DevConsoleLine&)> console; // any thread
  std::function<Activity()> activity;
  // Stops the core and closes the library. A returned text is a reason not to
  // restart now; then nothing may have been stopped.
  std::function<std::optional<std::string>()> prepareInstall;
  std::function<void()> installFailed; // undo prepareInstall, wait until done
  std::function<void()> quit;          // leave the main loop soon
  std::function<void(const std::string& url)> openExternal;
};

// The small "Preparing your update" window of a scheduled installation.
// Called on the thread that called beforeLaunch().
struct StartupView {
  std::function<void()> show;
  std::function<void(const std::string&)> status;
  std::function<void()> pump; // process window events, at least 20 times a second
};

struct UpdateTiming {
  std::chrono::milliseconds checkInterval = std::chrono::hours(12);
  // A background check that is due while a game runs or something is recorded
  // is asked for again after this time.
  std::chrono::milliseconds deferral = std::chrono::minutes(5);
  // A scheduled update must not keep the app from opening without a network.
  std::chrono::milliseconds startupLimit = std::chrono::seconds(12);
};

class UpdateService {
public:
  struct Options {
    std::filesystem::path userData;
    std::string currentVersion;
    std::string mode = "disabled"; // installed | portable | disabled
    std::optional<std::string> disabledMessage;
    std::unique_ptr<UpdateBackend> backend;
    ShellHooks shell;
    UpdateTiming timing;
    // The installer's log, copied into updates.log after a failed attempt.
    std::filesystem::path installerLog;
    // Shows the installer's own progress for an installation at startup.
    std::function<void(bool)> showInstallProgress;
    // True while a game uses files of this version. A scheduled installation
    // then waits for the next start instead of failing.
    std::function<bool()> hookInUse;
    // The value of --update-feed while that feed is used, for the UI.
    std::string developerFeed;
    // Shared with the backend; created from userData when empty.
    std::shared_ptr<UpdatePreferencesFile> preferences;
    std::shared_ptr<UpdateLog> log;
  };

  explicit UpdateService(Options options);
  ~UpdateService();
  UpdateService(const UpdateService&) = delete;
  UpdateService& operator=(const UpdateService&) = delete;

  // Before the window and capture exist. An ordinary launch returns at once
  // and never waits for the network; only an update the user scheduled for
  // this launch does. True: the installer waits for this process to exit.
  bool beforeLaunch(const StartupView& view = {});

  // A check now, then every 12 hours. Calling it again changes nothing.
  void startChecks();
  void stop();

  // The actions of the UI. They return at once; results arrive through
  // publish(). A request while another one runs is ignored.
  contract::UpdateState state() const { return controller_->state(); }
  const std::string& developerFeed() const { return options_.developerFeed; }
  void check();
  void download();
  void install();
  void schedule();
  void unschedule();
  void dismiss();
  void openRelease();

private:
  using Clock = std::chrono::steady_clock;

  bool post(std::function<void()> action);
  void work();
  void backgroundCheck();
  void finishPreviousAttempt();
  bool installScheduled(const std::string& version, const std::function<bool()>& proceed);
  void saveChoice(const std::function<void()>& change);

  Options options_;
  std::shared_ptr<UpdatePreferencesFile> preferences_;
  std::shared_ptr<UpdateLog> log_;
  std::unique_ptr<UpdateController> controller_;

  std::mutex mutex_;
  std::condition_variable wake_;
  std::function<void()> action_;
  bool running_ = false, stopping_ = false, checking_ = false, starting_ = false;
  Clock::time_point nextCheck_{};
  std::atomic<bool> handledStart_{false};
  std::thread worker_;

  friend bool updaterConnected(std::string& report);
};

// The service for the running executable. It is disabled, with a message for
// the UI, for a build that was not installed from a package and where Shard
// cannot update itself.
struct ServiceSettings {
  std::filesystem::path userData;
  std::string buildVersion; // shown when there is no installed package
  // RuntimeOptions::updateFeed. Refused unless it is on this computer.
  std::optional<std::string> updateFeed;
};
std::unique_ptr<UpdateService> openUpdateService(const ServiceSettings& settings, ShellHooks shell);

// Whether the app opened the service for the installation it runs from, with
// updates switched on, and called beforeLaunch(). `report` says what is there.
// For "shard --check-updater", with which the release workflow makes sure
// that no version is published that can never replace itself.
bool updaterConnected(std::string& report);

} // namespace shard::update
