// The clip library behind its page: imports, file operations, previews, and
// noticing when files disappear. The database and file rules live in the
// shared Library class; this adds media probing, threads and notifications.
#pragma once

#include "platform/folder_watcher.h"
#include "platform/shell.h"
#include "services/app_services.h"
#include "services/media_access.h"
#include "services/worker.h"

#include "shard/library/library.h"

#include <condition_variable>
#include <future>
#include <list>

namespace shard::ui::services {

// Audio tracks of a clip under the names the capture settings gave them.
std::vector<contract::AudioTrackInfo> nameAudioTracks(const contract::ClipRecord& clip, const media::MediaInfo& info,
                                                      const std::vector<contract::AudioSourceConfig>& sources);

// The stored form of a waveform: "WF01", uint32 count, float64 duration, then
// uint16 peaks, all little endian.
std::vector<uint8_t> encodeWaveform(const contract::WaveformData& waveform);
std::optional<contract::WaveformData> decodeWaveform(const std::vector<uint8_t>& data);

// Filmstrip order: passes that each halve the gaps, so the whole clip is
// covered before it gets detail. Every batch is ascending.
std::vector<std::vector<int>> filmstripBatches(int count);

// `name` ("clips", "editor") below the chosen folder, or below the user data
// folder when none is chosen.
std::string storageFolder(const std::string& userDataDir, const contract::StorageSettings& storage, const char* name);

struct LibraryOptions {
  std::string userDataDir;
  Executor executor;
  MediaAccess* media = nullptr;
  platform::Shell* shell = nullptr;
  Worker* desktopWorker = nullptr; // short shell operations
  std::function<const contract::Settings&()> settings; // UI thread
  std::function<void()> contentChanged; // clips came, went or changed protection; UI thread
  std::function<void(const std::string& severity, const std::string& text)> log; // any thread
  std::chrono::milliseconds pollInterval{30000}; // for folders that cannot be watched
  std::chrono::milliseconds watchDelay{300};
};

struct SavedFile {
  std::string path;
  std::string source = "clip"; // clip | recording | edited
  std::optional<std::string> game;
  std::optional<contract::ClipLagInfo> lag;
};

class LibraryManager final : public LibraryService {
public:
  explicit LibraryManager(LibraryOptions options);
  ~LibraryManager() override;

  // Opens the database, drops clips whose files are gone, then keeps watching.
  void start();
  // Cancels previews and imports. UI thread, does not wait.
  void beginStop();
  // Waits for everything that was accepted. Any thread but the workers.
  void finishStop();

  // Adds a file the core or the exporter finished. On success clipAdded
  // carries `notice`.
  void importSaved(SavedFile file, std::string notice, Callback<contract::ClipRecord> done = {});

  // `work` runs on the database thread and may throw; `done` gets the message.
  // The list is read again when `work` returned true.
  void withDatabase(std::function<bool(library::Library&)> work, StatusCallback done = {});

  const std::vector<contract::ClipRecord>& clips() const override { return clips_; }
  bool loaded() const override { return loaded_; }
  void addExport(const std::string& path, const std::optional<std::string>& game,
                 Callback<contract::ClipRecord> done) override
  {
    importSaved({.path = path, .source = "edited", .game = game}, {}, std::move(done));
  }
  void rename(const std::string& id, const std::string& name, Callback<contract::ClipRecord> done) override;
  void remove(const std::string& id, StatusCallback done) override;
  void setFavorite(const std::string& id, bool favorite, StatusCallback done) override;
  void importFolder(ImportFolder kind, Callback<contract::LibraryImportResult> done) override;
  void cancelImport() override;
  void audioTracks(const std::string& id, Callback<std::vector<contract::AudioTrackInfo>> done) override;
  CancelToken waveform(const std::string& id, int streamIndex, int buckets, Callback<contract::WaveformData> done) override;
  CancelToken filmstrip(const std::string& id, int count, int maxWidth, int maxHeight,
                        std::function<void(int index, const media::Image&)> frame, StatusCallback done) override;
  void revealInFolder(const std::string& id) override;
  void openExternally(const std::string& id) override;
  void copyFile(const std::string& id, StatusCallback done) override;
  Result<bool> startDrag(const std::string& id) override;

private:
  using CancelFlag = std::shared_ptr<std::atomic<bool>>;
  struct PreviewJob {
    int priority = 0; // lower first
    uint64_t order = 0;
    std::string clipId;
    CancelFlag cancelled;
    std::function<void()> run;
  };
  struct ImportFacts {
    std::string source;
    std::optional<std::string> game;
    std::optional<contract::ClipLagInfo> lag;
    std::optional<library::ImportSourceFingerprint> fingerprint;
    std::optional<double> createdAt;
  };
  struct Filmstrip;
  struct TrackCache {
    std::string identity;
    media::MediaInfo info;
  };

  const contract::ClipRecord* find(const std::string& id) const;
  library::Library& database(); // any worker; waits until it is open, throws when it cannot be
  void ui(Task task);           // UI thread, unless this object is gone
  void log(const std::string& severity, const std::string& text);
  // Runs on the database worker: reads the list, then runs `then` on the UI
  // thread with the new list in place.
  void publish(Task then = {});
  void requestPublish();
  void contentChanged();

  contract::ClipRecord importNow(const std::string& path, const ImportFacts& facts);
  std::string makeThumbnail(const std::string& path, double durationSec);
  // False for a file an earlier import already brought in.
  bool importCopy(const std::string& sourceFile, const std::string& destination, ImportFacts facts);
  contract::LibraryImportResult runImport(ImportFolder kind, const std::string& destination, const CancelFlag& cancelled);

  void poll();
  void requestReconcile();
  void reconcile(bool first);
  void watchFolders(const std::vector<contract::ClipRecord>& clips);

  void desktopAction(const std::string& id, void (platform::Shell::*action)(const std::string&));
  void queuePreview(PreviewJob job);
  void runPreview();
  void cancelPreviews(const std::string& clipId);
  void waitForPreviews(const std::string& clipId);
  void filmstripBatch(const std::shared_ptr<Filmstrip>& strip, size_t batch);

  LibraryOptions options_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);

  // UI thread
  std::vector<contract::ClipRecord> clips_;
  bool loaded_ = false;
  bool started_ = false;
  CancelFlag importing_;

  std::promise<std::unique_ptr<library::Library>> opening_;
  std::shared_future<std::unique_ptr<library::Library>> database_;

  std::atomic<bool> publishQueued_{false};
  std::atomic<bool> reconcileQueued_{false};
  std::mutex thumbMutex_;

  std::mutex previewMutex_;
  std::condition_variable previewDone_;
  std::vector<PreviewJob> previews_;
  uint64_t previewOrder_ = 0;
  std::string runningPreview_;
  CancelFlag runningCancel_;

  // Preview worker only.
  std::map<std::string, TrackCache> tracks_;
  std::list<std::pair<std::string, contract::WaveformData>> waveforms_;
  std::list<std::pair<std::string, std::vector<media::Image>>> filmstrips_;

  std::unique_ptr<platform::FolderWatcher> watcher_;
  Worker databaseWorker_{"library"};
  Worker filesWorker_{"clip import"};
  Worker importWorker_{"folder import"};
  Worker previewWorker_{"previews"};
};

} // namespace shard::ui::services
