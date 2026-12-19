#include "services/library_service.h"

#include "services/image_file.h"
#include "services/text.h"

#include "shard/util/paths.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>

namespace shard::ui::services {

namespace fs = std::filesystem;
using contract::AudioTrackInfo;
using contract::ClipRecord;
using contract::LibraryImportResult;
using contract::WaveformData;

namespace {

constexpr int kThumbnailWidth = 320;
constexpr int kThumbnailQuality = 85;
constexpr size_t kWaveformsInMemory = 24;
constexpr size_t kFilmstripsInMemory = 4;
// Lower runs first: opening a clip needs its waveforms, then a rough overview.
constexpr int kWaveformPriority = 0;
constexpr int kCoarsePriority = 1;
constexpr int kDetailPriority = 2;

constexpr const char* kNoClip = "The clip is no longer in the library";
constexpr const char* kBusyClip = "This clip is being used by another operation";
constexpr const char* kStopping = "Shard is shutting down";

struct FileFacts {
  double mtimeMs = 0;
  int64_t size = 0;
  bool operator==(const FileFacts&) const = default;
};

// Modification time exactly as earlier versions stored it (seconds * 1000 +
// nanoseconds / 1e6), so files they imported are recognised again.
FileFacts fileFacts(const fs::path& path)
{
  FileFacts facts;
  facts.size = static_cast<int64_t>(fs::file_size(path));
#ifdef _WIN32
  const int64_t ticks = fs::last_write_time(path).time_since_epoch().count() - 116444736000000000ll; // 100 ns since 1970
  const int64_t seconds = ticks >= 0 ? ticks / 10000000 : (ticks - 9999999) / 10000000;
  const int64_t nanoseconds = (ticks - seconds * 10000000) * 100;
#else
  const auto time = std::chrono::file_clock::to_sys(fs::last_write_time(path)).time_since_epoch();
  const int64_t seconds = std::chrono::floor<std::chrono::seconds>(time).count();
  const int64_t nanoseconds =
      std::chrono::duration_cast<std::chrono::nanoseconds>(time - std::chrono::seconds(seconds)).count();
#endif
  facts.mtimeMs = static_cast<double>(seconds) * 1000 + static_cast<double>(nanoseconds) / 1e6;
  return facts;
}

// Shortest text that reads back as the same number.
std::string numberText(double value)
{
  char text[32];
  const auto end = std::to_chars(text, text + sizeof(text), value).ptr;
  return {text, end};
}

std::string fileIdentity(const std::string& path)
{
  const FileFacts facts = fileFacts(toPath(path));
  return path + ":" + numberText(facts.mtimeMs) + ":" + std::to_string(facts.size);
}

bool sameWord(const std::string& a, const std::string& b)
{
  return lowerText(a) == lowerText(b);
}

// "ring-audio-2", "rec-audio-0": encoder names written before tracks were
// titled by their source.
bool legacyTrackTitle(const std::string& name)
{
  const std::string text = lowerText(name);
  for (const std::string prefix : {"ring-audio-", "rec-audio-"})
    if (text.size() > prefix.size() && text.rfind(prefix, 0) == 0 &&
        text.find_first_not_of("0123456789", prefix.size()) == std::string::npos)
      return true;
  return false;
}

// What the core titles the track of this row.
std::string sourceTrackName(const contract::AudioSourceConfig& source)
{
  if (std::string name = trimText(source.name); !name.empty())
    return name;
  return source.kind == "input" ? "Microphone" : source.kind == "output" ? "System audio" : "Application audio";
}

void removeQuietly(const std::string& path)
{
  std::error_code ec;
  if (!path.empty())
    fs::remove(toPath(path), ec);
}

template <class Job> auto attempt(Job job) -> Result<decltype(job())>
{
  using R = Result<decltype(job())>;
  try {
    return R::success(job());
  } catch (const std::exception& e) {
    return R::failure(sanitizeUtf8(e.what()));
  }
}

} // namespace

std::vector<AudioTrackInfo> nameAudioTracks(const ClipRecord& clip, const media::MediaInfo& info,
                                            const std::vector<contract::AudioSourceConfig>& sources)
{
  std::vector<AudioTrackInfo> tracks;
  for (const auto& stream : info.audio) {
    AudioTrackInfo track;
    track.streamIndex = stream.streamIndex;
    track.audioIndex = stream.audioIndex;
    track.codec = stream.codec;
    track.name = trimText(stream.name);
    if (track.name.empty() || sameWord(track.name, "SoundHandler") || sameWord(track.name, "AudioHandler"))
      track.name = "Audio " + std::to_string(stream.audioIndex + 1);
    track.kind = sameWord(track.name, "Playback Mix") || sameWord(track.name, "ring-audio-0") ||
                         sameWord(track.name, "rec-audio-0")
                     ? "mix"
                     : "unknown";
    track.channels = stream.channels;
    track.sampleRate = stream.sampleRate;
    tracks.push_back(std::move(track));
  }
  const bool ownCapture = clip.source != "edited" && clip.importedFrom != "medal";
  // The first track of a capture is the mix of the others.
  if (ownCapture && tracks.size() > 1)
    tracks.erase(tracks.begin());
  // The core titles each stream with the row it recorded, so a clip keeps its
  // names after rows are reordered. Older captures only carry encoder names,
  // and the current rows may not match what they were recorded with: generic
  // names are better than a wrong source.
  const bool legacy = ownCapture && std::all_of(tracks.begin(), tracks.end(),
                                                [](const auto& track) { return legacyTrackTitle(track.name); });
  for (size_t i = 0; i < tracks.size(); ++i) {
    auto& track = tracks[i];
    if (legacy)
      track.name = "Audio " + std::to_string(i + 1);
    if (legacy || !ownCapture) {
      if (tracks.size() == 1 && track.name.rfind("Audio ", 0) == 0) {
        track.name = "System audio";
        track.kind = "output";
      }
      continue;
    }
    for (const auto& source : sources)
      if (sourceTrackName(source) == track.name) {
        track.kind = source.kind;
        break;
      }
  }
  return tracks;
}

std::vector<uint8_t> encodeWaveform(const WaveformData& waveform)
{
  std::vector<uint8_t> out = {'W', 'F', '0', '1'};
  const auto put = [&](uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i)
      out.push_back(static_cast<uint8_t>(value >> (8 * i)));
  };
  put(waveform.peaks.size(), 4);
  put(std::bit_cast<uint64_t>(waveform.duration), 8);
  for (const double peak : waveform.peaks)
    put(static_cast<uint64_t>(std::lround(std::clamp(peak, 0.0, 1.0) * 65535)), 2);
  return out;
}

std::optional<WaveformData> decodeWaveform(const std::vector<uint8_t>& data)
{
  const auto get = [&](size_t at, int bytes) {
    uint64_t value = 0;
    for (int i = 0; i < bytes; ++i)
      value |= static_cast<uint64_t>(data[at + static_cast<size_t>(i)]) << (8 * i);
    return value;
  };
  if (data.size() < 16 || std::memcmp(data.data(), "WF01", 4) != 0)
    return std::nullopt;
  const size_t count = static_cast<size_t>(get(4, 4));
  WaveformData out;
  out.duration = std::bit_cast<double>(get(8, 8));
  if (count < 128 || count > 8000 || data.size() != 16 + count * 2 || !std::isfinite(out.duration) || out.duration <= 0)
    return std::nullopt;
  out.peaks.reserve(count);
  for (size_t i = 0; i < count; ++i)
    out.peaks.push_back(static_cast<double>(get(16 + i * 2, 2)) / 65535);
  return out;
}

std::vector<std::vector<int>> filmstripBatches(int count)
{
  constexpr int kBatch = 8; // a waveform that is needed meanwhile waits for one batch
  std::vector<std::vector<int>> batches;
  std::vector<bool> taken(static_cast<size_t>(std::max(0, count)));
  int step = 1;
  while (count > step * kBatch)
    step *= 2;
  for (; step >= 1; step /= 2) {
    std::vector<int> batch;
    for (int i = 0; i < count; i += step) {
      if (taken[static_cast<size_t>(i)])
        continue;
      taken[static_cast<size_t>(i)] = true;
      batch.push_back(i);
      if (batch.size() == kBatch)
        batches.push_back(std::exchange(batch, {}));
    }
    if (!batch.empty())
      batches.push_back(std::move(batch));
  }
  return batches;
}

std::string storageFolder(const std::string& userDataDir, const contract::StorageSettings& storage, const char* name)
{
  const std::string base = trimText(storage.clipsDir);
  return joinPath(base.empty() ? userDataDir : base, name);
}

// ------------------------------------------------------------- lifecycle

LibraryManager::LibraryManager(LibraryOptions options) : options_(std::move(options)), database_(opening_.get_future())
{
}

LibraryManager::~LibraryManager()
{
  beginStop();
  finishStop();
}

void LibraryManager::start()
{
  if (std::exchange(started_, true))
    return;
  watcher_ = platform::FolderWatcher::create([this](const std::string&, const std::string& name) {
    if (name.empty() || extension(name) == "mp4")
      requestReconcile();
  });
  databaseWorker_.post([this] {
    try {
      opening_.set_value(std::make_unique<library::Library>(options_.userDataDir));
    } catch (const std::exception& e) {
      const std::string message = "The library could not be opened: " + sanitizeUtf8(e.what());
      opening_.set_exception(std::make_exception_ptr(std::runtime_error(message)));
      log("error", message);
      ui([this] {
        loaded_ = true;
        changed.emit();
      });
      return;
    }
    reconcile(true);
    poll();
  });
}

void LibraryManager::beginStop()
{
  if (!std::exchange(started_, true)) // nobody may wait for a database that never opens
    opening_.set_exception(std::make_exception_ptr(std::runtime_error(kStopping)));
  cancelImport();
  const std::lock_guard lock(previewMutex_);
  for (auto& job : previews_)
    *job.cancelled = true;
  if (runningCancel_)
    *runningCancel_ = true;
}

void LibraryManager::finishStop()
{
  previewWorker_.stop();
  importWorker_.stop();
  filesWorker_.stop(); // a clip that was just saved still gets into the library
  databaseWorker_.stop();
  watcher_.reset();
}

library::Library& LibraryManager::database()
{
  return *database_.get();
}

void LibraryManager::ui(Task task)
{
  options_.executor([weak = std::weak_ptr<int>(alive_), task = std::move(task)] {
    if (weak.lock())
      task();
  });
}

void LibraryManager::log(const std::string& severity, const std::string& text)
{
  if (options_.log)
    options_.log(severity, "[library] " + sanitizeUtf8(text));
}

void LibraryManager::contentChanged()
{
  if (options_.contentChanged)
    options_.contentChanged();
}

const ClipRecord* LibraryManager::find(const std::string& id) const
{
  const auto it = std::find_if(clips_.begin(), clips_.end(), [&](const ClipRecord& clip) { return clip.id == id; });
  return it == clips_.end() ? nullptr : &*it;
}

void LibraryManager::publish(Task then)
{
  auto list = std::make_shared<std::vector<ClipRecord>>(database().list());
  watchFolders(*list);
  ui([this, list, then = std::move(then)] {
    clips_ = std::move(*list);
    loaded_ = true;
    changed.emit();
    if (then)
      then();
  });
}

void LibraryManager::requestPublish()
{
  if (!publishQueued_.exchange(true))
    databaseWorker_.post([this] {
      publishQueued_ = false;
      attempt([&] { return publish(), true; });
    });
}

void LibraryManager::withDatabase(std::function<bool(library::Library&)> work, StatusCallback done)
{
  const bool queued = databaseWorker_.post([this, work = std::move(work), done] {
    const auto result = attempt([&] { return work(database()); });
    const Task report = [done, status = result ? okStatus() : Status::failure(result.error())] {
      if (done)
        done(status);
    };
    if (!result || !result.value() || !attempt([&] { return publish(report), true; }))
      ui(report);
  });
  if (!queued && done)
    options_.executor([done] { done(Status::failure(kStopping)); });
}

// --------------------------------------------------------- vanished files

void LibraryManager::poll()
{
  databaseWorker_.after(options_.pollInterval, [this] {
    requestReconcile();
    poll();
  });
}

void LibraryManager::requestReconcile()
{
  if (reconcileQueued_.exchange(true))
    return;
  databaseWorker_.after(options_.watchDelay, [this] {
    reconcileQueued_ = false;
    reconcile(false);
  });
}

// Only records of files that are certainly missing go. Untracked videos may be
// a recording that is still being finished, or the user's own copies.
void LibraryManager::reconcile(bool first)
{
  const auto result = attempt([&] {
    const auto known = database().list();
    database().reconcile();
    const bool removed = database().list().size() != known.size();
    if (first || removed)
      publish([this, removed] {
        if (removed)
          contentChanged();
      });
    else
      watchFolders(known); // picks up folders that are back
    return true;
  });
  if (!result)
    log("warn", "Refresh failed: " + result.error());
}

void LibraryManager::watchFolders(const std::vector<ClipRecord>& clips)
{
  std::map<std::string, std::string> folders;
  for (const auto& clip : clips) {
    const std::string folder = fromPath(toPath(clip.path).parent_path());
    folders.emplace(util::pathKey(folder), folder);
  }
  std::vector<std::string> list;
  for (auto& [key, folder] : folders)
    list.push_back(folder);
  watcher_->watch(std::move(list));
}

// --------------------------------------------------------------- imports

std::string LibraryManager::makeThumbnail(const std::string& path, double durationSec)
{
  media::Image image;
  std::string error;
  // One second in skips fades and black first frames.
  if (!options_.media->frame(path, std::min(1.0, durationSec / 2), kThumbnailWidth, kThumbnailWidth, image, error)) {
    log("warn", "No thumbnail for " + fileName(path) + ": " + error);
    return {};
  }
  const std::string directory = joinPath(options_.userDataDir, "thumbs");
  const std::string base = fromPath(toPath(path).stem());
  // Two clips with the same name in different folders each keep their own.
  const std::lock_guard lock(thumbMutex_);
  std::error_code ec;
  fs::create_directories(toPath(directory), ec);
  std::string target = joinPath(directory, base + ".jpg");
  for (int i = 2; fs::exists(toPath(target), ec); ++i)
    target = joinPath(directory, base + " (" + std::to_string(i) + ").jpg");
  if (options_.media->saveJpeg(image, target, kThumbnailQuality, error))
    return target;
  log("warn", "No thumbnail for " + fileName(path) + ": " + error);
  return {};
}

ClipRecord LibraryManager::importNow(const std::string& path, const ImportFacts& facts)
{
  media::MediaInfo info;
  std::string error;
  if (!options_.media->probe(path, info, error))
    throw std::runtime_error(error.empty() ? "The video cannot be read" : error);
  ClipRecord clip;
  clip.path = path;
  clip.game = facts.game;
  clip.source = facts.source;
  clip.createdAt = facts.createdAt.value_or(static_cast<double>(nowMs()));
  clip.durationMs = std::round(info.durationSec * 1000);
  clip.sizeBytes = static_cast<double>(info.sizeBytes);
  if (info.video) {
    if (info.video->width > 0)
      clip.width = info.video->width;
    if (info.video->height > 0)
      clip.height = info.video->height;
    if (info.video->fps > 0)
      clip.fps = info.video->fps;
  }
  library::Library& library = database();
  clip.thumb = makeThumbnail(path, info.durationSec);
  try {
    return library.addClip(clip, facts.fingerprint, facts.lag);
  } catch (...) {
    removeQuietly(clip.thumb);
    throw;
  }
}

void LibraryManager::importSaved(SavedFile file, std::string notice, Callback<ClipRecord> done)
{
  const bool queued = filesWorker_.post([this, file = std::move(file), notice = std::move(notice), done] {
    ImportFacts facts;
    facts.source = file.source;
    facts.game = file.game;
    facts.lag = file.lag;
    const auto result = attempt([&] { return importNow(file.path, facts); });
    if (!result)
      log("error", "Import of " + fileName(file.path) + " failed: " + result.error());
    databaseWorker_.post([this, result, notice, done] {
      const Task report = [this, result, notice, done] {
        if (result)
          clipAdded.emit({result.value(), notice});
        if (done)
          done(result);
        contentChanged();
      };
      if (!attempt([&] { return publish(report), true; }))
        ui(report);
    });
  });
  if (!queued && done)
    options_.executor([done] { done(Result<ClipRecord>::failure(kStopping)); });
}

bool LibraryManager::importCopy(const std::string& sourceFile, const std::string& destination, ImportFacts facts)
{
  const fs::path source = fs::absolute(toPath(sourceFile)).lexically_normal();
  if (!fs::is_regular_file(fs::symlink_status(source)))
    throw std::runtime_error("Source is not a regular MP4 file");
  if (extension(sourceFile) != "mp4")
    throw std::runtime_error("Source file is not an MP4");
  const FileFacts before = fileFacts(source);
  library::ImportSourceFingerprint fingerprint{fromPath(source), before.size, before.mtimeMs};
#ifdef _WIN32
  fingerprint.path = lowerText(fingerprint.path);
#endif
  library::Library& library = database();
  if (library.findSurvivingImport(fingerprint))
    return false;

  const std::string copy = library::copyMp4ToUniquePath(fromPath(source), destination);
  const auto release = library.tryLockPath(copy);
  if (!release) {
    removeQuietly(copy);
    throw std::runtime_error("The managed destination is busy");
  }
  try {
    if (fileFacts(source) != before)
      throw std::runtime_error("Source file changed during import");
    facts.fingerprint = fingerprint;
    importNow(copy, facts);
  } catch (...) {
    removeQuietly(copy);
    (*release)();
    throw;
  }
  (*release)();
  return true;
}

void LibraryManager::importFolder(ImportFolder kind, Callback<LibraryImportResult> done)
{
  using ImportResult = Result<LibraryImportResult>;
  if (importing_) {
    if (done)
      options_.executor([done] { done(ImportResult::failure("A library import is already running")); });
    return;
  }
  importing_ = std::make_shared<std::atomic<bool>>(false);
  const auto reply = [this, done](const ImportResult& result) {
    ui([this, done, result] {
      importing_.reset();
      if (done)
        done(result);
      contentChanged();
    });
  };
  const std::string destination =
      storageFolder(options_.userDataDir, options_.settings().storage, kind == ImportFolder::MedalClips ? "clips" : "editor");
  if (!importWorker_.post([this, kind, destination, reply, cancelled = importing_] {
        reply(attempt([&] { return runImport(kind, destination, cancelled); }));
      }))
    reply(ImportResult::failure(kStopping));
}

LibraryImportResult LibraryManager::runImport(ImportFolder kind, const std::string& destination,
                                              const CancelFlag& cancelled)
{
  const bool clips = kind == ImportFolder::MedalClips;
  LibraryImportResult result;
  platform::PickRequest request;
  request.title = clips ? "Choose your Medal Clips folder" : "Choose your Medal editor exports folder";
  request.button = "Import videos";
#ifdef _WIN32
  request.folder = clips ? "C:\\Medal\\Clips" : "C:\\Medal\\Video-Editor\\exports"; // Medal's defaults
#endif
  const auto folder = options_.shell->pick(request);
  if (!folder || *cancelled) {
    result.cancelled = true;
    return result;
  }
  const auto progress = [this](int completed, int total, std::string name) {
    ui([this, value = contract::LibraryImportProgress{completed, total, std::move(name)}] { importProgress.emit(value); });
  };
  progress(0, 0, fileName(*folder));
  const library::ImportTreeScan scan = library::scanMp4Tree(*folder);
  result.skipped = scan.skipped;
  result.errors = scan.errors;
  const int total = static_cast<int>(scan.files.size());
  for (int i = 0; i < total; ++i) {
    if (*cancelled) {
      result.cancelled = true;
      break;
    }
    const std::string& file = scan.files[static_cast<size_t>(i)];
    progress(i, total, fileName(file));
    const auto imported = attempt([&] {
      ImportFacts facts;
      facts.source = clips ? "clip" : "edited";
      facts.createdAt = fileFacts(toPath(file)).mtimeMs;
      if (clips) {
        const auto metadata = library::medalImportMetadata(*folder, file, *facts.createdAt);
        facts.game = metadata.game;
        facts.createdAt = static_cast<double>(metadata.createdAt);
      }
      return importCopy(file, destination, std::move(facts));
    });
    if (!imported) {
      result.errors.push_back(fileName(file) + ": " + imported.error());
    } else if (imported.value()) {
      ++result.imported;
      requestPublish();
    } else {
      ++result.skipped;
    }
  }
  if (!result.cancelled)
    progress(total, total, {});
  return result;
}

void LibraryManager::cancelImport()
{
  if (!importing_)
    return;
  *importing_ = true;
  options_.shell->cancelPick();
}

// -------------------------------------------------------- file operations

void LibraryManager::rename(const std::string& id, const std::string& name, Callback<ClipRecord> done)
{
  cancelPreviews(id);
  const auto renamed = std::make_shared<Result<ClipRecord>>(Result<ClipRecord>::failure(kStopping));
  withDatabase(
      [this, id, name, renamed](library::Library& library) {
        waitForPreviews(id);
        *renamed = attempt([&] { return library.renameClip(id, name); });
        // Also after a failure: a rename that could not be undone leaves the
        // clip under another name.
        return true;
      },
      [done, renamed](const Status& status) {
        if (done)
          done(status ? *renamed : Result<ClipRecord>::failure(status.error()));
      });
}

void LibraryManager::remove(const std::string& id, StatusCallback done)
{
  cancelPreviews(id);
  withDatabase(
      [this, id](library::Library& library) {
        const auto clip = library.get(id);
        if (!clip)
          return false;
        waitForPreviews(id);
        const auto release = library.tryLockPath(clip->path);
        if (!release)
          throw std::runtime_error(kBusyClip);
        const auto recycled = attempt([&] {
          std::error_code ec;
          if (fs::exists(toPath(clip->path), ec))
            options_.shell->recycle(clip->path);
          return true;
        });
        (*release)();
        if (!recycled)
          throw std::runtime_error(recycled.error());
        library.deleteClip(id);
        return true;
      },
      [this, done](const Status& status) {
        if (done)
          done(status);
        if (status)
          contentChanged();
      });
}

void LibraryManager::setFavorite(const std::string& id, bool favorite, StatusCallback done)
{
  withDatabase(
      [id, favorite](library::Library& library) {
        if (!library.get(id))
          throw std::runtime_error(kNoClip);
        library.setProtected(id, favorite);
        return true;
      },
      [this, done](const Status& status) {
        if (done)
          done(status);
        if (status)
          contentChanged();
      });
}

void LibraryManager::desktopAction(const std::string& id, void (platform::Shell::*action)(const std::string&))
{
  if (const ClipRecord* clip = find(id))
    options_.desktopWorker->post([this, action, path = clip->path] {
      if (const auto result = attempt([&] { return (options_.shell->*action)(path), true; }); !result)
        log("warn", result.error());
    });
}

void LibraryManager::revealInFolder(const std::string& id)
{
  desktopAction(id, &platform::Shell::reveal);
}

void LibraryManager::openExternally(const std::string& id)
{
  desktopAction(id, &platform::Shell::openPath);
}

void LibraryManager::copyFile(const std::string& id, StatusCallback done)
{
  const ClipRecord* clip = find(id);
  const auto reply = [executor = options_.executor, done](const Status& status) {
    if (done)
      executor([done, status] { done(status); });
  };
  if (!clip)
    return reply(Status::failure(kNoClip));
  if (!options_.desktopWorker->post([this, reply, path = clip->path] {
        const auto result = attempt([&] { return options_.shell->copyFile(path), true; });
        reply(result ? okStatus() : Status::failure(result.error()));
      }))
    reply(Status::failure(kStopping));
}

Result<bool> LibraryManager::startDrag(const std::string& id)
{
  const ClipRecord* clip = find(id);
  if (!clip)
    return Result<bool>::failure(kNoClip);
  const std::string path = clip->path; // the list may change while dragging
  media::Image thumbnail;
  std::string error;
  if (!clip->thumb.empty() && options_.media->loadImage(clip->thumb, thumbnail, error))
    thumbnail = scaleToFit(thumbnail, 138, 90);
  return attempt([&] { return options_.shell->drag(path, thumbnail); });
}

// --------------------------------------------------------------- previews

void LibraryManager::queuePreview(PreviewJob job)
{
  const CancelFlag cancelled = job.cancelled;
  {
    const std::lock_guard lock(previewMutex_);
    job.order = previewOrder_++;
    previews_.push_back(std::move(job));
  }
  if (!previewWorker_.post([this] { runPreview(); })) {
    *cancelled = true; // stopping: the job only reports that
    runPreview();
  }
}

void LibraryManager::runPreview()
{
  PreviewJob job;
  {
    const std::lock_guard lock(previewMutex_);
    const auto next = std::min_element(previews_.begin(), previews_.end(), [](const PreviewJob& a, const PreviewJob& b) {
      return std::pair(a.priority, a.order) < std::pair(b.priority, b.order);
    });
    if (next == previews_.end())
      return;
    job = std::move(*next);
    previews_.erase(next);
    runningPreview_ = job.clipId;
    runningCancel_ = job.cancelled;
  }
  job.run();
  {
    const std::lock_guard lock(previewMutex_);
    runningPreview_.clear();
    runningCancel_.reset();
  }
  previewDone_.notify_all();
}

// An open decoder would keep the file from being renamed or deleted.
void LibraryManager::cancelPreviews(const std::string& clipId)
{
  const std::lock_guard lock(previewMutex_);
  for (auto& job : previews_)
    if (job.clipId == clipId)
      *job.cancelled = true;
  if (runningPreview_ == clipId && runningCancel_)
    *runningCancel_ = true;
}

void LibraryManager::waitForPreviews(const std::string& clipId)
{
  std::unique_lock lock(previewMutex_);
  previewDone_.wait_for(lock, std::chrono::seconds(5), [&] { return runningPreview_ != clipId; });
}

void LibraryManager::audioTracks(const std::string& id, Callback<std::vector<AudioTrackInfo>> done)
{
  using Tracks = Result<std::vector<AudioTrackInfo>>;
  const ClipRecord* found = find(id);
  if (!found)
    return options_.executor([done] { done(Tracks::failure(kNoClip)); });
  PreviewJob job;
  job.priority = kWaveformPriority;
  job.clipId = id;
  job.cancelled = std::make_shared<std::atomic<bool>>(false);
  job.run = [this, clip = *found, sources = options_.settings().audioSources, done, cancelled = job.cancelled] {
    const auto result = attempt([&] {
      if (*cancelled)
        throw std::runtime_error(kCancelled);
      const std::string identity = fileIdentity(clip.path);
      TrackCache& cache = tracks_[clip.id];
      if (cache.identity != identity) {
        std::string error;
        media::MediaInfo info;
        if (!options_.media->probe(clip.path, info, error))
          throw std::runtime_error(error);
        cache = {identity, std::move(info)};
      }
      return nameAudioTracks(clip, cache.info, sources);
    });
    options_.executor([done, result] { done(result); });
  };
  queuePreview(std::move(job));
}

CancelToken LibraryManager::waveform(const std::string& id, int streamIndex, int buckets, Callback<WaveformData> done)
{
  using Wave = Result<WaveformData>;
  const ClipRecord* found = find(id);
  if (!found) {
    options_.executor([done] { done(Wave::failure(kNoClip)); });
    return {};
  }
  PreviewJob job;
  job.priority = kWaveformPriority;
  job.clipId = id;
  job.cancelled = std::make_shared<std::atomic<bool>>(false);
  job.run = [this, clip = *found, streamIndex, points = std::clamp(buckets, 128, 8000), done, cancelled = job.cancelled] {
    const auto result = attempt([&]() -> WaveformData {
      if (*cancelled)
        throw std::runtime_error(kCancelled);
      const double duration = clip.durationMs / 1000;
      if (duration <= 0)
        throw std::runtime_error("The clip has no length");
      // Earlier versions used the same key and format, so their waveforms are
      // still good.
      const FileFacts facts = fileFacts(toPath(clip.path));
      std::string key = util::pathKey(clip.path);
      key += '\0';
      key += numberText(facts.mtimeMs) + ":" + std::to_string(facts.size) + ":" + std::to_string(streamIndex) + ":" +
             std::to_string(points) + ":" + numberText(duration) + ":WF01";
      const auto remember = [&](WaveformData data) {
        waveforms_.emplace_front(key, data);
        if (waveforms_.size() > kWaveformsInMemory)
          waveforms_.pop_back();
        return data;
      };
      for (auto it = waveforms_.begin(); it != waveforms_.end(); ++it)
        if (it->first == key) {
          waveforms_.splice(waveforms_.begin(), waveforms_, it);
          return it->second;
        }
      if (const auto stored = database().waveformGet(clip.id, streamIndex, key))
        if (auto data = decodeWaveform(*stored);
            data && data->duration == duration && data->peaks.size() == static_cast<size_t>(points))
          return remember(std::move(*data));
      std::vector<float> peaks;
      std::string error;
      if (!options_.media->waveform(clip.path, streamIndex, points, peaks, error, [&] { return cancelled->load(); }))
        throw std::runtime_error(*cancelled ? kCancelled : error);
      WaveformData data{duration, {}};
      for (const float peak : peaks)
        data.peaks.push_back(std::isfinite(peak) ? std::clamp(static_cast<double>(peak), 0.0, 1.0) : 0);
      data.peaks.resize(static_cast<size_t>(points));
      database().waveformPut(clip.id, streamIndex, key, encodeWaveform(data));
      return remember(std::move(data));
    });
    options_.executor([done, result] { done(result); });
  };
  const CancelFlag cancelled = job.cancelled;
  queuePreview(std::move(job));
  return CancelToken([cancelled] { *cancelled = true; });
}

struct LibraryManager::Filmstrip {
  ClipRecord clip;
  int width = 0;
  int height = 0;
  std::string key;
  std::vector<media::Image> images;
  std::vector<std::vector<int>> batches;
  std::function<void(int, const media::Image&)> frame;
  StatusCallback done;
  CancelFlag cancelled = std::make_shared<std::atomic<bool>>(false);
};

CancelToken LibraryManager::filmstrip(const std::string& id, int count, int maxWidth, int maxHeight,
                                      std::function<void(int, const media::Image&)> frame, StatusCallback done)
{
  const ClipRecord* found = find(id);
  if (!found || count <= 0) {
    if (done)
      options_.executor([done, status = found ? okStatus() : Status::failure(kNoClip)] { done(status); });
    return {};
  }
  auto strip = std::make_shared<Filmstrip>();
  strip->clip = *found;
  strip->width = maxWidth;
  strip->height = maxHeight;
  strip->images.resize(static_cast<size_t>(count));
  strip->batches = filmstripBatches(count);
  strip->frame = std::move(frame);
  strip->done = std::move(done);
  filmstripBatch(strip, 0);
  return CancelToken([cancelled = strip->cancelled] { *cancelled = true; });
}

void LibraryManager::filmstripBatch(const std::shared_ptr<Filmstrip>& strip, size_t batch)
{
  PreviewJob job;
  job.priority = batch == 0 ? kCoarsePriority : kDetailPriority;
  job.clipId = strip->clip.id;
  job.cancelled = strip->cancelled;
  job.run = [this, strip, batch] {
    const auto deliver = [&](int index, const media::Image& image) {
      if (strip->frame)
        options_.executor([strip, index, copy = std::make_shared<media::Image>(image)] {
          if (!*strip->cancelled)
            strip->frame(index, *copy);
        });
    };
    // True when the strip is complete.
    const auto result = attempt([&] {
      if (*strip->cancelled)
        throw std::runtime_error(kCancelled);
      const int count = static_cast<int>(strip->images.size());
      if (batch == 0) {
        strip->key = fileIdentity(strip->clip.path) + ":" + std::to_string(count) + ":" + std::to_string(strip->width) +
                     "x" + std::to_string(strip->height);
        for (auto it = filmstrips_.begin(); it != filmstrips_.end(); ++it)
          if (it->first == strip->key) {
            filmstrips_.splice(filmstrips_.begin(), filmstrips_, it);
            for (int i = 0; i < count; ++i)
              deliver(i, it->second[static_cast<size_t>(i)]);
            return true;
          }
      }
      const double duration = strip->clip.durationMs / 1000;
      const auto& indices = strip->batches[batch];
      std::vector<double> times;
      for (const int index : indices)
        times.push_back(std::clamp(index * duration / count, 0.0, std::max(0.0, duration - 0.1)));
      std::string error;
      if (!options_.media->frames(
              strip->clip.path, times, strip->width, strip->height,
              [&](size_t i, media::Image&& image) {
                deliver(indices[i], image);
                strip->images[static_cast<size_t>(indices[i])] = std::move(image);
              },
              error, [&] { return strip->cancelled->load(); }))
        throw std::runtime_error(*strip->cancelled ? kCancelled : error);
      if (batch + 1 < strip->batches.size())
        return false;
      filmstrips_.emplace_front(strip->key, std::move(strip->images));
      if (filmstrips_.size() > kFilmstripsInMemory)
        filmstrips_.pop_back();
      return true;
    });
    if (result && !result.value())
      return filmstripBatch(strip, batch + 1);
    if (strip->done)
      options_.executor(
          [strip, status = result ? okStatus() : Status::failure(result.error())] { strip->done(status); });
  };
  queuePreview(std::move(job));
}

} // namespace shard::ui::services
