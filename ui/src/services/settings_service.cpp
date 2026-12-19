#include "services/settings_service.h"

#include "services/sounds.h"
#include "services/text.h"

#include "shard/policy/replay_policy.h"
#include "shard/settings/settings_store.h"

namespace shard::ui::services {

namespace {

// `request` on the dialog thread; "" when the user closed it.
void pick(const SettingsOptions& options, platform::PickRequest request, Callback<std::string> done)
{
  const auto reply = [executor = options.executor, done = std::move(done)](Result<std::string> result) {
    if (done)
      executor([done, result = std::move(result)] { done(result); });
  };
  if (!options.dialogs->post([shell = options.shell, request = std::move(request), reply] {
        try {
          reply(Result<std::string>::success(shell->pick(request).value_or("")));
        } catch (const std::exception& e) {
          reply(Result<std::string>::failure(sanitizeUtf8(e.what())));
        }
      }))
    reply(Result<std::string>::success(""));
}

} // namespace

void seedGamesFile(const std::string& path)
{
  std::error_code ec;
  if (std::filesystem::exists(toPath(path), ec))
    return;
  std::filesystem::create_directories(toPath(path).parent_path(), ec);
  std::string error;
  // Version 9 keeps what the user added or ignored and programs that passed
  // the current detection rules.
  if (!writeFileAtomic(path, R"({"version":9,"user":[],"discovered":[],"ignoredExes":[]})", error))
    throw std::runtime_error(error);
}

SettingsManager::SettingsManager(SettingsOptions options)
    : options_(std::move(options)), path_(joinPath(options_.userDataDir, "settings.json"))
{
  settings::SettingsStore store(path_);
  current_ = shared_ = store.load();
  startedWithAcceleration_ = current_.app.hardwareAcceleration;
}

contract::Settings SettingsManager::snapshot() const
{
  const std::lock_guard lock(mutex_);
  return shared_;
}

void SettingsManager::store(contract::Settings next, StatusCallback done)
{
  current_ = std::move(next);
  uint64_t version = 0;
  {
    const std::lock_guard lock(mutex_);
    shared_ = current_;
    version = ++version_;
  }
  const auto reply = [executor = options_.executor, done = std::move(done)](const std::string& error) {
    if (done)
      executor([done, error] { done(error.empty() ? okStatus() : Status::failure(error)); });
  };
  if (!options_.files->post([this, version, reply] {
        std::string text;
        {
          const std::lock_guard lock(mutex_);
          if (version == version_) // else a newer save is queued and writes
            text = contract::serializeSettings(shared_);
        }
        std::string error;
        if (!text.empty()) {
          std::error_code ec;
          std::filesystem::create_directories(toPath(options_.userDataDir), ec);
          writeFileAtomic(path_, text, error);
        }
        reply(error.empty() ? "" : "Your settings could not be saved: " + error);
      }))
    reply("Shard is shutting down");
}

void SettingsManager::save(contract::Settings next, Callback<contract::Settings> done)
{
  next.app.recordingPriority = current_.app.recordingPriority;
  store(policy::reconcileReplaySettings(next, current_), [this, done = std::move(done)](const Status& status) {
    if (done)
      done(status ? Result<contract::Settings>::success(current_) : Result<contract::Settings>::failure(status.error()));
  });
  changed.emit(current_);
}

void SettingsManager::setRecordingPriority(bool enabled, StatusCallback done)
{
  contract::Settings next = current_;
  next.app.recordingPriority = enabled;
  store(std::move(next), std::move(done));
  changed.emit(current_);
}

bool SettingsManager::needsRestart(const contract::Settings& draft) const
{
  return draft.app.hardwareAcceleration != startedWithAcceleration_;
}

void SettingsManager::pickClipsFolder(Callback<std::string> done)
{
  platform::PickRequest request;
  request.title = "Choose clips folder";
  const std::string current = trimText(current_.storage.clipsDir);
  request.folder = current.empty() ? options_.userDataDir : current;
  pick(options_, std::move(request), std::move(done));
}

void SettingsManager::pickClipSound(Callback<std::string> done)
{
  platform::PickRequest request;
  request.kind = platform::PickRequest::Kind::OpenFile;
  request.title = "Choose clip sound";
  if (!current_.app.clipSoundPath.empty())
    request.folder = fromPath(toPath(current_.app.clipSoundPath).parent_path());
  request.filters = {{"Audio", clipSoundExtensions()}, {"All files", {}}};
  pick(options_, std::move(request), std::move(done));
}

} // namespace shard::ui::services
