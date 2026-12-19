#include "update_controller.h"

#include "version.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace shard::update {

namespace {

constexpr const char* kReleases = "https://github.com/Peppxrr/Shard-Native/releases";
constexpr size_t kMaxNotes = 12000;

double nowMilliseconds()
{
  using namespace std::chrono;
  return static_cast<double>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

const char* failureMessage(const std::string& retry, const std::exception& error)
{
  if (retry == "install")
    return "Could not start the installer. Try again or download Shard from the release page.";
  if (retry == "download")
    return "Could not download or verify the update. Check your connection and free disk space, then try again.";
  const auto* update = dynamic_cast<const UpdateError*>(&error);
  if (update && update->code() == UpdateError::Code::FeedMissing)
    return "The latest release does not include update information yet. You can check the release page or try again "
           "later.";
  return "Could not check for updates. Check your connection and try again later.";
}

} // namespace

std::string plainReleaseNotes(const std::string& notes)
{
  std::string text;
  for (size_t i = 0; i < notes.size() && text.size() < kMaxNotes; ++i) {
    if (notes[i] == '<') {
      if (const size_t close = notes.find('>', i); close != std::string::npos) {
        i = close;
        continue;
      }
    }
    text += notes[i];
  }
  // Do not end in the middle of a UTF-8 sequence.
  if (text.size() == kMaxNotes) {
    size_t start = text.size() - 1;
    while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80)
      --start;
    const unsigned char lead = static_cast<unsigned char>(text[start]);
    const size_t length = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
    if (start + length > text.size())
      text.resize(start);
  }
  return text;
}

UpdateController::UpdateController(Options options) : options_(std::move(options)), choices_(options_.choices)
{
  state_.status = options_.mode == "disabled" ? "disabled" : "idle";
  state_.mode = options_.mode;
  state_.currentVersion = options_.currentVersion;
  state_.message = options_.disabledMessage;
}

contract::UpdateState UpdateController::state() const
{
  std::lock_guard lock(mutex_);
  return state_;
}

void UpdateController::log(const std::string& message) const
{
  if (options_.log)
    options_.log(message);
}

void UpdateController::set(const std::function<void(State&)>& change)
{
  std::lock_guard order(publishing_);
  State copy;
  {
    std::lock_guard lock(mutex_);
    const int64_t revision = state_.revision + 1;
    change(state_);
    state_.revision = revision;
    copy = state_;
  }
  if (options_.publish)
    options_.publish(copy);
}

void UpdateController::setMessage(const std::string& message)
{
  set([&](State& s) { s.message = message; });
}

// The private error text goes to the log, never into the state.
void UpdateController::fail(const char* retry, const std::exception& error)
{
  log(std::string("Update ") + retry + " failed: " + error.what());
  set([&](State& s) {
    s.status = "error";
    s.retry = retry;
    s.message = failureMessage(retry, error);
    s.progress.reset();
  });
}

bool UpdateController::begin(const std::function<bool(const State&)>& allowed)
{
  std::lock_guard lock(mutex_);
  if (!options_.backend || busy_ || !allowed(state_))
    return false;
  busy_ = true;
  return true;
}

void UpdateController::end()
{
  std::lock_guard lock(mutex_);
  busy_ = false;
}

contract::UpdateState UpdateController::installationFailed(const std::string& version)
{
  {
    std::lock_guard lock(mutex_);
    unconfirmed_ = true;
  }
  set([&](State& s) {
    s.status = "error";
    s.retry = "install";
    s.version = version;
    s.message = "Shard " + version +
                " could not be installed. Close running games and other programs that use files of Shard, then try again.";
  });
  return state();
}

bool UpdateController::unconfirmed() const
{
  std::lock_guard lock(mutex_);
  return unconfirmed_;
}

contract::UpdateState UpdateController::check(bool background)
{
  const bool started = begin([&](const State& s) {
    return s.status == "idle" || s.status == "up-to-date" || s.status == "available" ||
           (s.status == "error" && s.retry == "check") || (unconfirmed_ && !background);
  });
  if (!started)
    return state();
  {
    std::lock_guard lock(mutex_);
    unconfirmed_ = false;
  }
  const State previous = state();
  log(background ? "Checking for updates in the background" : "Checking for updates");
  set([](State& s) {
    s.status = "checking";
    s.message.reset();
    s.retry.reset();
    s.version.reset();
    s.releaseNotes.reset();
  });
  try {
    const auto release = options_.backend->checkForUpdates();
    UpdateChoices choices;
    {
      std::lock_guard lock(mutex_);
      choices = choices_;
    }
    set([&](State& s) {
      if (release) {
        s.status = "available";
        s.version = release->version;
        s.releaseNotes = plainReleaseNotes(release->notes);
      } else {
        s.status = "up-to-date";
      }
      s.dismissed = release && choices.dismissedVersion == release->version;
      s.installOnNextLaunch = release && choices.scheduledVersion == release->version;
    });
  } catch (const std::exception& error) {
    if (background) {
      // Nobody asked for this check, so a missing connection is not worth an
      // error in the UI, and a known update stays offered.
      log(std::string("Background check failed: ") + error.what());
      set([&](State& s) { s = previous; });
    } else {
      fail("check", error);
    }
  }
  end();
  set([](State& s) { s.lastCheckedAt = nowMilliseconds(); });
  return state();
}

contract::UpdateState UpdateController::download()
{
  const bool started = begin([](const State& s) {
    return updatable(s.mode) && (s.status == "available" || (s.status == "error" && s.retry == "download"));
  });
  if (!started)
    return state();
  set([](State& s) {
    s.status = "downloading";
    s.message.reset();
    s.retry.reset();
    s.progress.reset();
    s.downloadKind = "changes";
  });
  DownloadObserver observer;
  observer.progress = [this](const contract::UpdateProgress& progress) {
    set([&](State& s) {
      s.progress = progress;
      s.progress->percent = std::clamp(progress.percent, 0.0, 100.0);
    });
  };
  observer.fullDownload = [this] {
    set([](State& s) {
      s.downloadKind = "full";
      s.progress.reset();
    });
  };
  try {
    options_.backend->downloadUpdate(observer);
    set([](State& s) {
      s.status = "downloaded";
      s.progress.reset();
    });
  } catch (const std::exception& error) {
    fail("download", error);
  }
  end();
  return state();
}

contract::UpdateState UpdateController::install()
{
  const bool started = begin([](const State& s) {
    return updatable(s.mode) && (s.status == "downloaded" || (s.status == "error" && s.retry == "install"));
  });
  if (!started)
    return state();
  set([](State& s) {
    s.status = "installing";
    s.message.reset();
    s.retry.reset();
  });
  bool handedOver = false;
  try {
    if (const auto reason = options_.prepareInstall ? options_.prepareInstall() : std::nullopt) {
      set([&](State& s) {
        s.status = "downloaded";
        s.message = *reason;
      });
    } else {
      // Consume the choice before anything is started: if Windows blocks or
      // interrupts the installation, the next launch must not try it again
      // by itself.
      saveChoices([](UpdateChoices& c) { c.scheduledVersion.reset(); });
      if (options_.beforeInstall)
        options_.beforeInstall();
      log("Starting the installer after saving preferences and stopping capture");
      options_.backend->startInstaller();
      handedOver = true;
    }
  } catch (const std::exception& error) {
    try {
      if (options_.installFailed)
        options_.installFailed();
    } catch (const std::exception& recovery) {
      log(std::string("Update recovery failed: ") + recovery.what());
    }
    const auto* update = dynamic_cast<const UpdateError*>(&error);
    fail(update && update->code() == UpdateError::Code::PackageDamaged ? "download" : "install", error);
  }
  end();
  if (handedOver && options_.quit)
    options_.quit();
  return state();
}

void UpdateController::saveChoices(const std::function<void(UpdateChoices&)>& change)
{
  std::lock_guard lock(mutex_);
  UpdateChoices next = choices_;
  change(next);
  if (options_.saveChoices)
    options_.saveChoices(next);
  choices_ = next;
}

contract::UpdateState UpdateController::schedule()
{
  const State now = state();
  {
    std::lock_guard lock(mutex_);
    const bool ready = state_.status == "downloaded" || (state_.status == "error" && state_.retry == "install");
    if (busy_ || !updatable(state_.mode) || !ready)
      return state_;
  }
  saveChoices([&](UpdateChoices& c) { c.scheduledVersion = now.version; });
  log("Update " + now.version.value_or("") + " scheduled for next launch");
  set([](State& s) {
    s.status = "downloaded";
    s.retry.reset();
    s.installOnNextLaunch = true;
    s.message.reset();
  });
  return state();
}

contract::UpdateState UpdateController::unschedule()
{
  {
    std::lock_guard lock(mutex_);
    if (busy_)
      return state_;
  }
  saveChoices([](UpdateChoices& c) { c.scheduledVersion.reset(); });
  log("Next-launch installation cancelled");
  set([](State& s) { s.installOnNextLaunch = false; });
  return state();
}

contract::UpdateState UpdateController::dismiss()
{
  const State now = state();
  saveChoices([&](UpdateChoices& c) { c.dismissedVersion = now.version; });
  set([](State& s) { s.dismissed = true; });
  return state();
}

contract::UpdateState UpdateController::openRelease()
{
  // The version is the only part that comes from outside, and only a plain
  // version number is put into the address.
  const auto version = state().version;
  const std::string url = version && isStableVersion(*version) ? std::string(kReleases) + "/tag/v" + *version
                                                               : std::string(kReleases) + "/latest";
  try {
    if (options_.openExternal)
      options_.openExternal(url);
  } catch (const std::exception& error) {
    log(std::string("Could not open the release page: ") + error.what());
    setMessage("Could not open your browser. Visit github.com/Peppxrr/Shard-Native/releases.");
  }
  return state();
}

} // namespace shard::update
