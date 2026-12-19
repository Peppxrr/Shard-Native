// The library service: imports, file operations, previews and vanished files.
// Ported from scripts/test-library-import.cjs as far as shared/tests does not
// cover it already. Uses text files as videos, in a temporary folder.
#include "fakes.h"
#include "tests.h"

#include "services/library_service.h"

using namespace shard::ui::services;
using servicestest::fileExists;
using servicestest::writeFile;
using shard::contract::ClipRecord;

namespace {

struct Fixture {
  explicit Fixture(const std::string& directory) : root(directory)
  {
    settings.storage.clipsDir = joinPath(root, "videos");
    open();
  }
  ~Fixture() { library.reset(); }

  void open()
  {
    library.reset();
    LibraryOptions options;
    options.userDataDir = joinPath(root, "data");
    std::filesystem::create_directories(toPath(options.userDataDir));
    options.executor = loop.executor();
    options.media = &media;
    options.shell = &shell;
    options.desktopWorker = &desktop;
    options.settings = [this]() -> const shard::contract::Settings& { return settings; };
    options.contentChanged = [this] { ++contentChanges; };
    options.watchDelay = std::chrono::milliseconds(20);
    library = std::make_unique<LibraryManager>(std::move(options));
    library->start();
    CHECK(loop.until([&] { return library->loaded(); }));
  }

  ClipRecord add(const std::string& name, const std::string& source = "clip", const std::string& text = "video-of-clip")
  {
    const std::string path = joinPath(joinPath(root, "videos"), name);
    writeFile(path, text);
    std::optional<Result<ClipRecord>> result;
    library->importSaved({path, source, "Game", std::nullopt}, "Saved", [&](auto value) { result = value; });
    CHECK(loop.until([&] { return result.has_value(); }));
    return *result ? result->value() : ClipRecord{};
  }
  const ClipRecord* find(const std::string& id)
  {
    for (const auto& clip : library->clips())
      if (clip.id == id)
        return &clip;
    return nullptr;
  }
  template <class T> Result<T> wait(const std::function<void(Callback<T>)>& call)
  {
    std::optional<Result<T>> result;
    call([&](Result<T> value) { result = std::move(value); });
    CHECK(loop.until([&] { return result.has_value(); }));
    return result ? *result : Result<T>::failure("timeout");
  }

  std::string root;
  servicestest::TestLoop loop;
  servicestest::FakeMedia media;
  servicestest::FakeShell shell;
  shard::contract::Settings settings = shard::contract::makeDefaultSettings();
  Worker desktop{"desktop"};
  int contentChanges = 0;
  std::unique_ptr<LibraryManager> library;
};

void testImportAndOperations(const std::string& root)
{
  Fixture f(root);
  auto& library = *f.library;
  std::vector<ClipAdded> added;
  auto subscription = library.clipAdded.subscribe([&](const ClipAdded& event) {
    added.push_back(event);
    CHECK(f.find(event.clip.id)); // already in the list when the page hears of it
  });

  const ClipRecord clip = f.add("one.mp4");
  CHECK(clip.durationMs == 13000 && clip.width == 1920 && clip.game == "Game" && fileExists(clip.thumb));
  CHECK(added.size() == 1 && added[0].notice == "Saved" && f.contentChanges > 0);
  writeFile(joinPath(root, "other/one.mp4"), "video");
  const auto second = f.wait<ClipRecord>([&](auto done) {
    library.importSaved({joinPath(root, "other/one.mp4"), "recording", std::nullopt, std::nullopt}, "", done);
  });
  CHECK(second && second->thumb != clip.thumb && fileExists(second->thumb)); // same name, own thumbnail
  writeFile(joinPath(root, "videos/bad.mp4"), "text");
  const auto bad = f.wait<ClipRecord>([&](auto done) {
    library.importSaved({joinPath(root, "videos/bad.mp4"), "clip", std::nullopt, std::nullopt}, "", done);
  });
  CHECK(!bad && bad.error() == "Invalid video" && library.clips().size() == 2);

  // Rename, also with a name that is taken.
  auto renamed = f.wait<ClipRecord>([&](auto done) { library.rename(clip.id, "two", done); });
  CHECK(renamed && fileName(renamed->path) == "two.mp4" && fileName(f.find(clip.id)->path) == "two.mp4");
  writeFile(joinPath(root, "videos/taken.mp4"), "video");
  renamed = f.wait<ClipRecord>([&](auto done) { library.rename(clip.id, "taken", done); });
  CHECK(!renamed && fileName(f.find(clip.id)->path) == "two.mp4");

  CHECK(f.wait<Unit>([&](auto done) { library.setFavorite(clip.id, true, done); }) && f.find(clip.id)->protectedClip);
  CHECK(!f.wait<Unit>([&](auto done) { library.setFavorite("nobody", true, done); }));

  // Files reach the desktop through the shell.
  CHECK(f.wait<Unit>([&](auto done) { library.copyFile(clip.id, done); }).ok());
  CHECK(!f.wait<Unit>([&](auto done) { library.copyFile("nobody", done); }));
  CHECK(library.startDrag(clip.id).value() && !library.startDrag("nobody"));

  // A failed delete keeps the clip and its thumbnail.
  f.shell.failRecycle = true;
  auto removed = f.wait<Unit>([&](auto done) { library.remove(clip.id, done); });
  CHECK(!removed && removed.error() == "File busy" && f.find(clip.id) && fileExists(clip.thumb));
  f.shell.failRecycle = false;
  removed = f.wait<Unit>([&](auto done) { library.remove(clip.id, done); });
  CHECK(removed && !f.find(clip.id) && !fileExists(clip.thumb));
  CHECK(f.shell.actions().back() == "recycle " + joinPath(joinPath(root, "videos"), "two.mp4"));
}

void testVanishedFiles(const std::string& root)
{
  Fixture f(root);
  const ClipRecord kept = f.add("kept.mp4");
  const ClipRecord gone = f.add("gone.mp4", "recording");
  const std::string moved = joinPath(root, "elsewhere.mp4");
  const int changes = f.contentChanges;
  std::filesystem::rename(toPath(gone.path), toPath(moved)); // in Explorer
  CHECK(f.loop.until([&] { return !f.find(gone.id); }));
  CHECK(f.find(kept.id) && !fileExists(gone.thumb) && fileExists(moved) && f.contentChanges > changes);
  // Files Shard does not know are left alone.
  writeFile(joinPath(root, "videos/mine.mp4"), "video");

  // Removed while the app was closed: noticed by the next start.
  f.library.reset();
  std::filesystem::remove(toPath(kept.path));
  f.open();
  CHECK(f.library->clips().empty() && fileExists(joinPath(root, "videos/mine.mp4")));
}

void testFolderImport(const std::string& root)
{
  using shard::contract::LibraryImportResult;
  Fixture f(root);
  const std::string medal = joinPath(root, "medal");
  writeFile(joinPath(medal, "Some Game/a.mp4"), "video-a");
  writeFile(joinPath(medal, "b.mp4"), "video-bb");
  writeFile(joinPath(medal, "broken.mp4"), "nothing");
  writeFile(joinPath(medal, "notes.txt"), "video");
  f.shell.answer = medal;
  std::vector<shard::contract::LibraryImportProgress> progress;
  auto subscription = f.library->importProgress.subscribe([&](const auto& value) { progress.push_back(value); });
  const auto run = [&](ImportFolder kind) {
    return f.wait<LibraryImportResult>([&](auto done) { f.library->importFolder(kind, done); });
  };

  auto result = run(ImportFolder::MedalClips);
  CHECK(result && result->imported == 2 && result->errors.size() == 1 && !result->cancelled);
  CHECK(result && result->errors[0].rfind("broken.mp4: ", 0) == 0);
  CHECK(progress.size() == 5 && progress.back().completed == 3 && progress.back().total == 3);
  CHECK(f.loop.until([&] { return f.library->clips().size() == 2; }));
  // Copies, so Medal can be removed; the originals stay, and a broken video
  // leaves nothing behind.
  CHECK(fileExists(joinPath(root, "videos/clips/a.mp4")) && fileExists(joinPath(medal, "Some Game/a.mp4")));
  CHECK(!fileExists(joinPath(root, "videos/clips/broken.mp4")));
  for (const auto& clip : f.library->clips())
    CHECK(clip.importedFrom == "medal" && clip.source == "clip");

  // Again: nothing new, until one is deleted here.
  result = run(ImportFolder::MedalClips);
  CHECK(result && result->imported == 0 && result->skipped == 2);
  CHECK(f.wait<Unit>([&](auto done) { f.library->remove(f.library->clips()[0].id, done); }).ok());
  result = run(ImportFolder::MedalEditorExports);
  CHECK(result && result->imported == 1 && result->skipped == 1);
  CHECK(f.shell.requests.back().title == "Choose your Medal editor exports folder");

  f.shell.answer.reset();
  result = run(ImportFolder::MedalClips);
  CHECK(result && result->cancelled && result->imported == 0);

  // One at a time, and it can be given up.
  f.shell.answer = medal;
  std::optional<bool> cancelled;
  f.library->importFolder(ImportFolder::MedalClips, [&](auto value) { cancelled = value && value->cancelled; });
  CHECK(!run(ImportFolder::MedalClips));
  f.library->cancelImport();
  CHECK(f.loop.until([&] { return cancelled.has_value(); }) && f.shell.cancelled > 0);
}

void testPreviews(const std::string& root)
{
  using shard::contract::WaveformData;
  Fixture f(root);
  const ClipRecord clip = f.add("clip.mp4");
  const auto waveform = [&] {
    return f.wait<WaveformData>([&](auto done) { f.library->waveform(clip.id, 1, 200, done); });
  };
  auto peaks = waveform();
  CHECK(peaks && peaks->peaks.size() == 200 && peaks->duration == 13 && std::abs(peaks->peaks[0] - 0.5) < 1e-4);
  CHECK(waveform() && f.media.waveforms == 1);
  f.open(); // kept in the database
  CHECK(waveform() && f.media.waveforms == 1);

  std::vector<int> order;
  auto strip = [&](int count) {
    order.clear();
    return f.wait<Unit>([&](auto done) {
      f.library->filmstrip(clip.id, count, 100, 60, [&](int index, const auto&) { order.push_back(index); }, done);
    });
  };
  CHECK(strip(20) && order.size() == 20 && order[1] == 4); // coarse first
  CHECK(f.media.decoded == 20);
  CHECK(strip(20) && order.size() == 20 && order[1] == 1 && f.media.decoded == 20); // from memory

  // An open file could not be renamed: previews give way.
  f.media.hold = true;
  std::optional<Status> stopped;
  f.library->filmstrip(clip.id, 30, 100, 60, [](int, const auto&) {}, [&](Status status) { stopped = status; });
  CHECK(f.loop.until([&] { return f.media.decoded > 20; }));
  CHECK(f.wait<ClipRecord>([&](auto done) { f.library->rename(clip.id, "renamed", done); }).ok());
  CHECK(f.loop.until([&] { return stopped.has_value(); }) && !*stopped && stopped->error() == kCancelled);

  // Shutting down does not wait for a preview, and still answers.
  stopped.reset();
  f.library->filmstrip(clip.id, 30, 100, 60, [](int, const auto&) {}, [&](Status status) { stopped = status; });
  f.library->beginStop();
  f.library->finishStop();
  f.loop.drain();
  CHECK(stopped && !*stopped);
  CHECK(!f.wait<Unit>([&](auto done) { f.library->remove(clip.id, done); }));
  CHECK(!f.wait<WaveformData>([&](auto done) { f.library->waveform(clip.id, 1, 200, done); }));
}

void testTracks()
{
  shard::media::MediaInfo info;
  for (const char* name : {"Playback Mix", "Microphone", "Music app"}) {
    auto& stream = info.audio.emplace_back();
    stream.streamIndex = static_cast<int>(info.audio.size());
    stream.audioIndex = static_cast<int>(info.audio.size()) - 1;
    stream.name = name;
  }
  std::vector<shard::contract::AudioSourceConfig> sources(1);
  sources[0].kind = "input";
  ClipRecord clip;
  clip.source = "clip";
  auto tracks = nameAudioTracks(clip, info, sources);
  CHECK(tracks.size() == 2 && tracks[0].name == "Microphone" && tracks[0].kind == "input" && tracks[0].streamIndex == 2);
  CHECK(tracks.size() == 2 && tracks[1].kind == "unknown");
  clip.source = "edited";
  tracks = nameAudioTracks(clip, info, sources);
  CHECK(tracks.size() == 3 && tracks[0].kind == "mix");
  clip.source = "recording";
  info.audio[0].name = "rec-audio-0";
  info.audio[1].name = "rec-audio-1";
  info.audio[2].name = "rec-audio-2";
  tracks = nameAudioTracks(clip, info, sources);
  CHECK(tracks.size() == 2 && tracks[0].name == "Audio 1" && tracks[0].kind == "unknown");
  info.audio.resize(1);
  info.audio[0].name = "SoundHandler";
  tracks = nameAudioTracks(clip, info, sources);
  CHECK(tracks.size() == 1 && tracks[0].name == "Audio 1");
  clip.importedFrom = "medal";
  tracks = nameAudioTracks(clip, info, sources);
  CHECK(tracks.size() == 1 && tracks[0].name == "System audio" && tracks[0].kind == "output");
}

void testFormats()
{
  shard::contract::WaveformData wave{12.5, std::vector<double>(128, 0.25)};
  auto bytes = encodeWaveform(wave);
  CHECK_EQ(bytes.size(), size_t{16 + 256});
  const auto back = decodeWaveform(bytes);
  CHECK(back && back->duration == 12.5 && std::abs(back->peaks[5] - 0.25) < 1e-4);
  bytes.pop_back();
  CHECK(!decodeWaveform(bytes) && !decodeWaveform({}));

  for (const int count : {0, 1, 7, 8, 9, 60, 100}) {
    std::vector<int> all;
    for (const auto& batch : filmstripBatches(count)) {
      CHECK(!batch.empty() && batch.size() <= 8 && std::is_sorted(batch.begin(), batch.end()));
      all.insert(all.end(), batch.begin(), batch.end());
    }
    std::sort(all.begin(), all.end());
    CHECK(all.size() == static_cast<size_t>(count) && (all.empty() || all.back() == count - 1));
  }
  shard::contract::StorageSettings storage;
  CHECK_EQ(storageFolder("data", storage, "clips"), joinPath("data", "clips"));
  storage.clipsDir = " D ";
  CHECK_EQ(storageFolder("data", storage, "clips"), joinPath("D", "clips"));
}

} // namespace

void servicestest::runLibraryTests()
{
  testFormats();
  testTracks();
  for (const auto test : {testImportAndOperations, testVanishedFiles, testFolderImport, testPreviews}) {
    const shardtest::TempDir temp("shard-library");
    test(fromPath(temp.path));
  }
}
