#include "velopack_backend.h"

#include "update_source.h"
#include "version.h"

#include "Velopack.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <utility>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& path)
{
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

std::string lastError()
{
  std::string text(vpkc_get_last_error(nullptr, 0), '\0');
  text.resize(std::min(text.size(), vpkc_get_last_error(text.data(), text.size())));
  while (!text.empty() && text.back() == '\0')
    text.pop_back();
  return text.empty() ? "unknown error" : text;
}

std::string orEmpty(const char* text)
{
  return text ? text : "";
}

PackageEntry entryOf(const vpkc_asset_t& asset)
{
  PackageEntry entry{orEmpty(asset.PackageId), orEmpty(asset.Version), orEmpty(asset.FileName), orEmpty(asset.SHA256),
                     asset.Size};
  std::transform(entry.sha256.begin(), entry.sha256.end(), entry.sha256.begin(),
                 [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'F' ? c + 32 : c); });
  return entry;
}

struct FreeInfo {
  void operator()(vpkc_update_info_t* info) const { vpkc_free_update_info(info); }
};
struct FreeManager {
  void operator()(void* manager) const { vpkc_free_update_manager(manager); }
};

// The library has one logger for the whole process.
std::mutex gLogMutex;
std::function<void(const char*, const std::string&)> gLog;

void onLibraryLog(void*, const char* level, const char* message)
{
  // "trace" and "debug" would fill the file with every HTTP detail.
  const std::string severity = orEmpty(level);
  if (severity != "info" && severity != "warn" && severity != "error")
    return;
  std::lock_guard lock(gLogMutex);
  if (gLog)
    gLog(severity.c_str(), orEmpty(message));
}

// Average speed, reported at most ten times a second.
class ProgressMeter {
public:
  ProgressMeter(const DownloadObserver& observer) : observer_(observer) {}

  void begin(uint64_t total)
  {
    total_ = total;
    finished_ = current_ = 0;
    start_ = std::chrono::steady_clock::now();
    reported_ = {};
  }
  void nextPackage()
  {
    finished_ += current_;
    current_ = 0;
  }
  void received(uint64_t bytes)
  {
    current_ = bytes;
    report(finished_ + current_);
  }
  void report(uint64_t bytes)
  {
    const auto now = std::chrono::steady_clock::now();
    if (!observer_.progress || total_ == 0 || (bytes < total_ && now - reported_ < std::chrono::milliseconds(100)))
      return;
    reported_ = now;
    const double seconds = std::chrono::duration<double>(now - start_).count();
    contract::UpdateProgress progress;
    progress.transferred = static_cast<double>(bytes);
    progress.total = static_cast<double>(total_);
    progress.percent = 100.0 * progress.transferred / progress.total;
    progress.bytesPerSecond = seconds > 0 ? progress.transferred / seconds : 0;
    observer_.progress(progress);
  }
  uint64_t total() const { return total_; }

private:
  const DownloadObserver& observer_;
  uint64_t total_ = 0, finished_ = 0, current_ = 0;
  std::chrono::steady_clock::time_point start_, reported_;
};

} // namespace

struct VelopackBackend::Impl {
  Options options;
  PackageFolder folder;
  std::unique_ptr<UpdateSource> source;
  std::unique_ptr<void, FreeManager> manager;
  std::unique_ptr<vpkc_update_info_t, FreeInfo> found;
  std::string appId, currentVersion, lastFailure;
  bool showProgress = false;

  // Only set while downloadUpdate runs.
  const DownloadObserver* observer = nullptr;
  ProgressMeter* meter = nullptr;
  bool fullPackage = false;

  explicit Impl(Options o) : options(std::move(o)), folder(options.location.packages) {}

  void log(const char* severity, const std::string& message) const
  {
    if (options.log)
      options.log(severity, message);
  }

  std::string failure()
  {
    const std::string reason = std::exchange(lastFailure, {});
    return reason.empty() ? lastError() : reason + " (" + lastError() + ")";
  }

  void packageStarted(const vpkc_asset_t& asset)
  {
    if (!meter)
      return;
    const bool delta = orEmpty(asset.Type) == "Delta";
    if (!delta && !fullPackage) {
      // The changes could not be used, so the library starts over.
      fullPackage = true;
      if (observer->fullDownload)
        observer->fullDownload();
      meter->begin(asset.Size);
    } else {
      meter->nextPackage();
    }
  }

  std::string describe(const vpkc_asset_t& asset) const
  {
    return orEmpty(asset.FileName) + " (" + std::to_string(asset.Size) + " bytes)";
  }
};

VelopackBackend::VelopackBackend(Options options) : impl_(std::make_unique<Impl>(std::move(options)))
{
  Impl& d = *impl_;
  {
    std::lock_guard lock(gLogMutex);
    gLog = d.options.log;
  }
  vpkc_set_logger(&onLibraryLog, nullptr);

  std::error_code error;
  fs::create_directories(d.options.location.packages, error);

  SourceEvents events;
  events.started = [&d](const vpkc_asset_t& asset) { d.packageStarted(asset); };
  events.received = [&d](uint64_t bytes) {
    if (d.meter)
      d.meter->received(bytes);
  };
  events.failed = [&d](const std::string& message) { d.lastFailure = message; };

  std::string root = utf8(d.options.location.root), updater = utf8(d.options.location.updater),
              packages = utf8(d.options.location.packages), manifest = utf8(d.options.location.manifest),
              binaries = utf8(d.options.location.binaries);
  vpkc_locator_config_t locator{};
  locator.RootAppDir = root.data();
  locator.UpdateExePath = updater.data();
  locator.PackagesDir = packages.data();
  locator.ManifestPath = manifest.data();
  locator.CurrentBinaryDir = binaries.data();
  locator.IsPortable = d.options.location.portable;
  vpkc_update_options_t update{};
  update.AllowVersionDowngrade = false;
  update.MaximumDeltasBeforeFallback = 10;

  try {
    d.source = createUpdateSource(d.options.feed, "Shard", std::move(events));
  } catch (const std::exception& e) {
    throw UpdateError(e.what());
  }
  vpkc_update_manager_t* manager = nullptr;
  if (!vpkc_new_update_manager_with_source(d.source->handle(), &update, &locator, &manager) || !manager)
    throw UpdateError("The update library could not read this installation: " + lastError());
  d.manager.reset(manager);

  char text[256] = {};
  vpkc_get_current_version(manager, text, sizeof text - 1);
  d.currentVersion = text;
  std::fill(std::begin(text), std::end(text), '\0');
  vpkc_get_app_id(manager, text, sizeof text - 1);
  d.appId = text;

  // Left over when Shard or Windows was closed during a download.
  d.folder.removeLeftovers();
}

VelopackBackend::~VelopackBackend()
{
  vpkc_set_logger(nullptr, nullptr);
  std::lock_guard lock(gLogMutex);
  gLog = nullptr;
}

std::string VelopackBackend::currentVersion() const
{
  return impl_->currentVersion;
}

std::string VelopackBackend::appId() const
{
  return impl_->appId;
}

void VelopackBackend::showInstallProgress(bool show)
{
  impl_->showProgress = show;
}

void VelopackBackend::cancel()
{
  impl_->source->cancel();
}

std::optional<ReleaseInfo> VelopackBackend::checkForUpdates()
{
  Impl& d = *impl_;
  d.found.reset();
  d.lastFailure.clear();
  vpkc_update_info_t* info = nullptr;
  const vpkc_update_check_t result = vpkc_check_for_updates(d.manager.get(), &info);
  std::unique_ptr<vpkc_update_info_t, FreeInfo> found(info);
  if (result == UPDATE_ERROR) {
    const bool missing = d.source->feedMissing();
    throw UpdateError("No update information: " + d.failure(),
                      missing ? UpdateError::Code::FeedMissing : UpdateError::Code::General);
  }
  if (result == REMOTE_IS_EMPTY)
    throw UpdateError("The feed lists no packages", UpdateError::Code::FeedMissing);
  if (result != UPDATE_AVAILABLE || !found || !found->TargetFullRelease)
    return std::nullopt;

  const vpkc_asset_t& target = *found->TargetFullRelease;
  const PackageEntry entry = entryOf(target);
  if (const std::string problem = packageProblem(entry, d.appId); !problem.empty())
    throw UpdateError("The newest package is not acceptable: " + problem);
  if (!isStableVersion(entry.version) && !d.options.feed.allowPrerelease) {
    d.log("warn", "Ignoring the pre-release " + entry.version);
    return std::nullopt;
  }
  if (found->IsDowngrade || compareVersions(entry.version, d.currentVersion) <= 0) {
    d.log("warn", "Ignoring version " + entry.version + ", which is not newer than " + d.currentVersion);
    return std::nullopt;
  }
  for (size_t i = 0; i < found->DeltasToTargetCount; ++i)
    if (const std::string problem = packageProblem(entryOf(*found->DeltasToTarget[i]), d.appId); !problem.empty())
      throw UpdateError("A package with changes is not acceptable: " + problem);

  d.found = std::move(found);
  return ReleaseInfo{entry.version, orEmpty(target.NotesMarkdown)};
}

void VelopackBackend::downloadUpdate(const DownloadObserver& observer)
{
  Impl& d = *impl_;
  if (!d.found)
    throw UpdateError("No update was found to download");
  const vpkc_asset_t& target = *d.found->TargetFullRelease;
  const PackageEntry entry = entryOf(target);
  const auto remember = [&](const std::string& hash) {
    d.options.preferences->update(
        [&](UpdatePreferences& p) { p.downloaded = DownloadedPackage{entry.version, entry.fileName, hash}; });
  };

  // The library takes any file with the right name as a finished download.
  if (const std::string hash = d.folder.hash(entry.fileName); !hash.empty()) {
    const auto known = d.options.preferences->value().downloaded;
    if (hash == entry.sha256 ||
        (known && known->version == entry.version && known->fileName == entry.fileName && known->sha256 == hash)) {
      d.log("info", "Using the verified package " + entry.fileName);
      remember(hash);
      return;
    }
    d.log("warn", "Removing the damaged package " + entry.fileName);
    d.folder.remove(entry.fileName);
  }

  uint64_t changes = 0;
  for (size_t i = 0; i < d.found->DeltasToTargetCount; ++i) {
    changes += d.found->DeltasToTarget[i]->Size;
    d.log("info", "Changes: " + d.describe(*d.found->DeltasToTarget[i]));
  }
  d.log("info", "Package: " + d.describe(target));

  ProgressMeter meter(observer);
  d.fullPackage = d.found->DeltasToTargetCount == 0;
  meter.begin(d.fullPackage ? target.Size : changes);
  if (d.fullPackage && observer.fullDownload)
    observer.fullDownload();
  d.observer = &observer;
  d.meter = &meter;
  d.lastFailure.clear();
  const bool downloaded = vpkc_download_updates(d.manager.get(), d.found.get(), nullptr, nullptr);
  d.observer = nullptr;
  d.meter = nullptr;
  if (!downloaded) {
    const std::string reason = d.failure();
    d.folder.removeLeftovers();
    throw UpdateError("Download failed: " + reason);
  }

  // A package built from changes differs from the published file, because
  // compression is not reproducible. Its parts were verified one by one, so
  // its own hash is recorded instead.
  const std::string hash = d.folder.hash(entry.fileName);
  if (hash.empty() || (d.fullPackage && hash != entry.sha256)) {
    d.folder.remove(entry.fileName);
    throw UpdateError("The downloaded package is damaged");
  }
  remember(hash);
  d.log("info", std::string("Downloaded and verified ") + entry.fileName + (d.fullPackage ? "" : " from its changes"));
}

bool VelopackBackend::verifyDownloaded(const std::string& version)
{
  const auto known = impl_->options.preferences->value().downloaded;
  return known && known->version == version && impl_->folder.verify(*known);
}

void VelopackBackend::startInstaller()
{
  Impl& d = *impl_;
  if (!d.found)
    throw UpdateError("No update is ready to install");
  vpkc_asset_t& target = *d.found->TargetFullRelease;
  if (!verifyDownloaded(orEmpty(target.Version))) {
    d.folder.remove(orEmpty(target.FileName));
    throw UpdateError("The downloaded package was changed or removed", UpdateError::Code::PackageDamaged);
  }
  std::vector<std::string> arguments = d.options.restartArguments;
  std::vector<char*> pointers;
  for (auto& argument : arguments)
    pointers.push_back(argument.data());
  if (!vpkc_wait_exit_then_apply_updates(d.manager.get(), &target, !d.showProgress, true, pointers.data(),
                                         pointers.size()))
    throw UpdateError("The updater could not be started: " + lastError());
}

} // namespace shard::update
