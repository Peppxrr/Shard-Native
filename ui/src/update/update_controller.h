#pragma once

// The updater's state machine, with the download library and the application
// shell injected so it is tested without network, installer or window.
//
// check(), download() and install() block and run on one worker thread
// (UpdateService owns it). Everything else may be called from any thread.

#include "shard/contract/rpc.h"

#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>

namespace shard::update {

struct ReleaseInfo {
  std::string version;
  std::string notes;
};

class UpdateError : public std::runtime_error {
public:
  enum class Code {
    General,
    FeedMissing,
    // The downloaded package is not the verified one any more, so only a new
    // download helps, not another try to install it.
    PackageDamaged,
  };
  explicit UpdateError(const std::string& message, Code code = Code::General) : std::runtime_error(message), code_(code) {}
  Code code() const { return code_; }

private:
  Code code_;
};

struct DownloadObserver {
  std::function<void(const contract::UpdateProgress&)> progress;
  // The whole package is downloaded instead of the changes since the
  // installed version.
  std::function<void()> fullDownload;
};

class UpdateBackend {
public:
  virtual ~UpdateBackend() = default;
  // The newest release above the running version, if there is one. Never an
  // older or equal one. Throws UpdateError.
  virtual std::optional<ReleaseInfo> checkForUpdates() = 0;
  // Downloads and verifies the release found by the last check. Returns at
  // once when a verified copy is already there. Throws UpdateError.
  virtual void downloadUpdate(const DownloadObserver& observer) = 0;
  // Verifies the downloaded package again and starts the process that waits
  // for this one to exit, replaces the files and starts the new version.
  virtual void startInstaller() = 0;
  // True when the package of `version` is on disk and intact.
  virtual bool verifyDownloaded(const std::string& version) = 0;
  // Makes a running check or download fail soon. Any thread.
  virtual void cancel() {}
};

struct UpdateChoices {
  std::optional<std::string> dismissedVersion;
  std::optional<std::string> scheduledVersion;
};

// Installed copies and portable folders update in place. A portable folder
// differs only in what Velopack leaves alone: no uninstall entry and no
// shortcuts.
inline bool updatable(const std::string& mode) { return mode == "installed" || mode == "portable"; }

class UpdateController {
public:
  struct Options {
    std::string currentVersion;
    std::string mode = "disabled"; // installed | portable | disabled
    std::optional<std::string> disabledMessage;
    UpdateBackend* backend = nullptr; // null when mode is "disabled"
    // Called with every new state, in order of revision, on the thread that
    // caused the change. It must not call back into the controller's actions.
    std::function<void(const contract::UpdateState&)> publish;
    // Stops capture and closes files. A returned text is the reason why the
    // app cannot restart now; it is shown and nothing has been stopped.
    std::function<std::optional<std::string>()> prepareInstall;
    // Undoes prepareInstall after a failed installation start. Blocks until
    // the app is usable again, so a retry never races the recovery.
    std::function<void()> installFailed;
    // Writes everything that must survive the restart. Throwing cancels it.
    std::function<void()> beforeInstall;
    // The installer is waiting for this process to exit.
    std::function<void()> quit;
    std::function<void(const std::string& url)> openExternal; // throws when no browser opens
    UpdateChoices choices;
    std::function<void(const UpdateChoices&)> saveChoices; // throws when not saved
    std::function<void(const std::string&)> log;
  };

  explicit UpdateController(Options options);

  contract::UpdateState state() const;

  // Out-of-order or repeated calls change nothing and return the state.
  contract::UpdateState check(bool background = false);
  contract::UpdateState download();
  contract::UpdateState install();

  // This start found that the last installation, of `version`, did not finish.
  // Shows that until the user acts; background checks do not hide it.
  contract::UpdateState installationFailed(const std::string& version);
  // Whether the offered version comes from before this start, so that the feed
  // has to be asked before it is installed.
  bool unconfirmed() const;

  // Install the downloaded update before the next launch, also after a failed
  // try. These throw what
  // saveChoices throws, with the previous choice still in place.
  contract::UpdateState schedule();
  contract::UpdateState unschedule();
  contract::UpdateState dismiss();

  contract::UpdateState openRelease();
  void setMessage(const std::string& message);

private:
  using State = contract::UpdateState;

  void set(const std::function<void(State&)>& change);
  void fail(const char* retry, const std::exception& error);
  void log(const std::string& message) const;
  bool begin(const std::function<bool(const State&)>& allowed);
  void end();
  void saveChoices(const std::function<void(UpdateChoices&)>& change);

  Options options_;
  std::mutex publishing_; // keeps publish() in revision order
  mutable std::mutex mutex_;
  State state_;
  UpdateChoices choices_;
  bool busy_ = false;
  bool unconfirmed_ = false;
};

// Release notes may hold HTML. The UI shows bounded plain text.
std::string plainReleaseNotes(const std::string& notes);

} // namespace shard::update
