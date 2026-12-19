#include "update_service.h"

#include "install_location.h"
#include "installer_hooks.h"
#include "velopack_backend.h"
#include "version.h"

#include <atomic>
#include <fstream>
#include <iterator>
#include <utility>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

std::string lastPart(const fs::path& file, size_t limit)
{
  std::ifstream in(file, std::ios::binary | std::ios::ate);
  if (!in)
    return {};
  const auto size = static_cast<size_t>(in.tellg());
  const size_t start = size > limit ? size - limit : 0;
  in.seekg(static_cast<std::streamoff>(start));
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (start > 0)
    if (const size_t line = text.find('\n'); line != std::string::npos)
      text.erase(0, line + 1);
  return text;
}

// What openUpdateService() returned, while it exists.
std::mutex gOpenMutex;
UpdateService* gOpen = nullptr;

} // namespace

std::optional<std::string> restartBlocker(const Activity& activity)
{
  if (activity.exporting)
    return "Wait for your export to finish before restarting.";
  if (activity.recording)
    return "Stop your recording before restarting to update.";
  if (activity.gameRunning)
    return "Close your game before restarting to update, or choose Install on next launch.";
  return std::nullopt;
}

UpdateService::UpdateService(Options options)
    : options_(std::move(options)), preferences_(options_.preferences), log_(options_.log)
{
  if (!preferences_)
    preferences_ = std::make_shared<UpdatePreferencesFile>(options_.userData / "updates.json");
  if (!log_)
    log_ = std::make_shared<UpdateLog>(options_.userData / "logs", options_.shell.console);

  const UpdatePreferences saved = preferences_->value();
  UpdateController::Options c;
  c.currentVersion = options_.currentVersion;
  c.mode = options_.mode;
  c.disabledMessage = options_.disabledMessage;
  c.backend = options_.backend.get();
  c.publish = options_.shell.publish;
  c.choices = {saved.dismissedVersion, saved.scheduledVersion};
  c.saveChoices = [this](const UpdateChoices& choices) {
    preferences_->update([&](UpdatePreferences& p) {
      p.dismissedVersion = choices.dismissedVersion;
      p.scheduledVersion = choices.scheduledVersion;
    });
  };
  c.log = [this](const std::string& message) { log_->info(message); };
  c.openExternal = options_.shell.openExternal;
  c.prepareInstall = [this]() -> std::optional<std::string> {
    if (options_.shell.activity)
      if (auto reason = restartBlocker(options_.shell.activity()))
        return reason;
    return options_.shell.prepareInstall ? options_.shell.prepareInstall() : std::nullopt;
  };
  c.installFailed = options_.shell.installFailed;
  c.beforeInstall = [this] {
    preferences_->update([&](UpdatePreferences& p) {
      p.scheduledVersion.reset();
      p.attemptedVersion = controller_->state().version;
    });
  };
  c.quit = [this] {
    // At startup beforeLaunch() tells the caller to exit instead.
    bool starting;
    {
      std::lock_guard lock(mutex_);
      starting = starting_;
    }
    if (!starting && options_.shell.quit)
      options_.shell.quit();
  };
  controller_ = std::make_unique<UpdateController>(std::move(c));
  if (options_.backend)
    worker_ = std::thread([this] { work(); });
}

UpdateService::~UpdateService()
{
  {
    std::lock_guard lock(gOpenMutex);
    if (gOpen == this)
      gOpen = nullptr;
  }
  stop();
}

void UpdateService::stop()
{
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    checking_ = false;
  }
  if (options_.backend)
    options_.backend->cancel();
  wake_.notify_all();
  if (worker_.joinable())
    worker_.join();
}

// One action at a time, and none waits behind another: a second click while a
// check or download runs must not repeat it afterwards.
bool UpdateService::post(std::function<void()> action)
{
  std::lock_guard lock(mutex_);
  if (!worker_.joinable() || stopping_ || running_ || action_)
    return false;
  action_ = std::move(action);
  wake_.notify_all();
  return true;
}

void UpdateService::work()
{
  std::unique_lock lock(mutex_);
  for (;;) {
    const auto due = [this] { return stopping_ || action_; };
    if (checking_)
      wake_.wait_until(lock, nextCheck_, due);
    else
      wake_.wait(lock, [&] { return due() || checking_; });
    if (stopping_)
      return;
    std::function<void()> action = std::exchange(action_, nullptr);
    if (!action && checking_ && Clock::now() >= nextCheck_)
      action = [this] { backgroundCheck(); };
    if (!action)
      continue;
    running_ = true;
    lock.unlock();
    action();
    lock.lock();
    running_ = false;
  }
}

void UpdateService::startChecks()
{
  std::lock_guard lock(mutex_);
  if (!worker_.joinable() || stopping_ || checking_)
    return;
  checking_ = true;
  // The check of a scheduled installation already counts as the first one.
  nextCheck_ = Clock::now() + (controller_->state().lastCheckedAt ? options_.timing.checkInterval
                                                                  : std::chrono::milliseconds(0));
  wake_.notify_all();
}

void UpdateService::backgroundCheck()
{
  // Even a small download and the notice after it are not welcome in a game.
  const bool busy = options_.shell.activity && restartBlocker(options_.shell.activity()).has_value();
  if (!busy)
    controller_->check(true);
  std::lock_guard lock(mutex_);
  nextCheck_ = Clock::now() + (busy ? options_.timing.deferral : options_.timing.checkInterval);
}

void UpdateService::finishPreviousAttempt()
{
  const UpdatePreferences saved = preferences_->value();
  if (!saved.attemptedVersion)
    return;
  const std::string attempted = *saved.attemptedVersion;
  if (versionAtLeast(options_.currentVersion, attempted)) {
    log_->info("Update " + attempted + " installed successfully");
  } else {
    log_->warn("Previous installation of " + attempted + " did not complete; continuing without retrying automatically");
    if (const std::string text = lastPart(options_.installerLog, 4000); !text.empty())
      log_->info("Last installer activity:\n" + text);
    controller_->installationFailed(attempted);
  }
  preferences_->update([&](UpdatePreferences& p) {
    p.attemptedVersion.reset();
    if (p.downloaded && versionAtLeast(options_.currentVersion, p.downloaded->version))
      p.downloaded.reset();
  });
}

bool UpdateService::beforeLaunch(const StartupView& view)
{
  handledStart_ = true;
  log_->info("Starting Shard " + options_.currentVersion + " (" + options_.mode + ")");
  if (!updatable(options_.mode))
    return false;
  try {
    finishPreviousAttempt();
    const auto scheduled = preferences_->value().scheduledVersion;
    if (!scheduled)
      return false;
    if (versionAtLeast(options_.currentVersion, *scheduled)) {
      controller_->unschedule();
      return false;
    }
    if (options_.hookInUse && options_.hookInUse()) {
      log_->info("A game still uses files of this version; the scheduled update waits for the next launch");
      controller_->setMessage("Your update waits for the next launch, because a running game still uses files of Shard.");
      return false;
    }

    // Whoever moves the stage on first decides: either the confirmation came
    // in time and the installation runs to its end, or the app opens and a
    // late answer is only shown as an available update.
    enum class Stage { Confirming, Installing, GivenUp };
    struct Shared {
      std::atomic<Stage> stage{Stage::Confirming};
      std::atomic<bool> done{false}, installing{false};
    };
    const auto shared = std::make_shared<Shared>();
    {
      std::lock_guard lock(mutex_);
      starting_ = true;
    }
    if (view.show)
      view.show();
    const bool posted = post([this, shared, version = *scheduled] {
      shared->installing = installScheduled(version, [shared] {
        Stage expected = Stage::Confirming;
        return shared->stage.compare_exchange_strong(expected, Stage::Installing);
      });
      shared->done = true;
    });
    const auto limit = Clock::now() + options_.timing.startupLimit;
    std::string shown;
    while (posted && !shared->done) {
      if (Clock::now() >= limit) {
        Stage expected = Stage::Confirming;
        if (shared->stage.compare_exchange_strong(expected, Stage::GivenUp)) {
          log_->info("Scheduled update could not be confirmed in time; continuing startup and retaining the choice");
          break;
        }
      }
      const std::string status = controller_->state().status;
      const std::string text = status == "installing"    ? "Installing update…"
                               : status == "downloading" ? "Verifying your downloaded update…"
                                                         : "Preparing your update…";
      if (view.status && text != shown)
        view.status(text);
      shown = text;
      if (view.pump)
        view.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    {
      std::lock_guard lock(mutex_);
      starting_ = false;
    }
    return shared->done && shared->installing;
  } catch (const std::exception& error) {
    log_->error(std::string("Startup update failed; continuing normal startup: ") + error.what());
    std::lock_guard lock(mutex_);
    starting_ = false;
    return false;
  }
}

// Worker thread. The feed is read again first, because a withdrawn release
// must not be installed from a package that was downloaded earlier.
bool UpdateService::installScheduled(const std::string& version, const std::function<bool()>& proceed)
{
  try {
    controller_->check(true);
    const auto state = controller_->state();
    if (!proceed())
      return false;
    if (state.status != "available" || state.version != version) {
      log_->info("Scheduled update could not be confirmed; continuing startup and retaining the next-launch choice");
      return false;
    }
    if (!options_.backend->verifyDownloaded(version)) {
      log_->warn("Scheduled download is missing or damaged; download it again in Settings");
      controller_->unschedule();
      return false;
    }
    if (controller_->download().status != "downloaded")
      return false;
    if (options_.showInstallProgress)
      options_.showInstallProgress(true);
    const bool installing = controller_->install().status == "installing";
    if (options_.showInstallProgress)
      options_.showInstallProgress(false);
    return installing;
  } catch (const std::exception& error) {
    log_->error(std::string("Startup update failed; continuing normal startup: ") + error.what());
    return false;
  }
}

void UpdateService::check()
{
  post([this] { controller_->check(); });
}

void UpdateService::download()
{
  post([this] { controller_->download(); });
}

void UpdateService::install()
{
  post([this] {
    // A try that failed before this start: nobody has asked yet whether that
    // release is still offered. Only a package that is already here is
    // installed without another click.
    if (controller_->unconfirmed()) {
      const auto found = controller_->check();
      if (found.status != "available" || !options_.backend->verifyDownloaded(found.version.value_or("")) ||
          controller_->download().status != "downloaded")
        return;
    }
    controller_->install();
  });
}

void UpdateService::saveChoice(const std::function<void()>& change)
{
  try {
    change();
  } catch (const std::exception& error) {
    log_->error(std::string("Could not save the update choice: ") + error.what());
    controller_->setMessage("Could not save your choice. Check free disk space, then try again.");
  }
}

void UpdateService::schedule()
{
  saveChoice([this] { controller_->schedule(); });
}

void UpdateService::unschedule()
{
  saveChoice([this] { controller_->unschedule(); });
}

void UpdateService::dismiss()
{
  saveChoice([this] { controller_->dismiss(); });
}

void UpdateService::openRelease()
{
  controller_->openRelease();
}

std::unique_ptr<UpdateService> openUpdateService(const ServiceSettings& settings, ShellHooks shell)
{
  UpdateService::Options options;
  options.userData = settings.userData;
  options.currentVersion = settings.buildVersion;
  options.preferences = std::make_shared<UpdatePreferencesFile>(settings.userData / "updates.json");
  options.log = std::make_shared<UpdateLog>(settings.userData / "logs", shell.console);
  options.shell = std::move(shell);

  const auto open = [&] {
    auto service = std::make_unique<UpdateService>(std::move(options));
    std::lock_guard lock(gOpenMutex);
    gOpen = service.get();
    return service;
  };
  const auto location = locateInstallation(currentExecutable());
  if (!location) {
    options.disabledMessage = "Updates are disabled in development builds.";
    return open();
  }
  if (!canUpdate(*location)) {
    options.log->warn("Updates are not available: no permission to write to the installation");
    options.disabledMessage = "Shard cannot update itself, because it has no permission to write to its folder. Download "
                              "new versions from the release page.";
    return open();
  }
  UpdateFeed feed = releaseFeed();
  if (settings.updateFeed) {
    const auto developer = developerFeed(*settings.updateFeed);
    if (!developer) {
      options.log->warn("Refused the developer update feed " + *settings.updateFeed);
      options.disabledMessage = "Updates are off: --update-feed has to name a folder on this computer or an http address "
                                "of this computer.";
      return open();
    }
    feed = *developer;
    options.developerFeed = *settings.updateFeed;
  }
  try {
    VelopackBackend::Options backend;
    backend.location = *location;
    backend.feed = feed;
    backend.preferences = options.preferences.get();
    backend.log = [log = options.log](const char* severity, const std::string& message) {
      log->write(severity, "[velopack] " + message);
    };
    if (settings.updateFeed) {
      // For the updated version.
      backend.restartArguments = {"--update-feed", *settings.updateFeed};
      options.log->warn("Using the developer update feed " + *settings.updateFeed);
    }
    auto velopack = std::make_unique<VelopackBackend>(std::move(backend));
    options.currentVersion = velopack->currentVersion();
    options.mode = location->portable ? "portable" : "installed";
    options.hookInUse = [location = *location] { return hookInUse(location); };
    options.installerLog = installerLogFile(velopack->appId());
    options.showInstallProgress = [raw = velopack.get()](bool show) { raw->showInstallProgress(show); };
    options.backend = std::move(velopack);
  } catch (const std::exception& error) {
    options.log->error(std::string("Updates are not available: ") + error.what());
    options.disabledMessage = "Updates are unavailable because this installation is incomplete. Download Shard from the "
                              "release page to repair it.";
  }
  return open();
}

bool updaterConnected(std::string& report)
{
  const auto location = locateInstallation(currentExecutable());
  report = std::string("installation: ") + (!location ? "none" : location->portable ? "portable" : "installed") + "\n";
  std::lock_guard lock(gOpenMutex);
  if (!gOpen) {
    report += "update service: the app has not opened it\n";
    return false;
  }
  const auto state = gOpen->state();
  report += "update service: " + state.mode + ", version " + state.currentVersion +
            (state.message ? ", " + *state.message : "") + "\n";
  report += std::string("beforeLaunch: ") + (gOpen->handledStart_ ? "called" : "not called") + "\n";
  return location && updatable(state.mode) && gOpen->handledStart_;
}

} // namespace shard::update
