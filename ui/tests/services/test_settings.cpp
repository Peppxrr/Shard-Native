// Settings, storage cleanup and clip sounds. Storage cases are ported from
// scripts/test-storage.cjs as far as shared/tests does not cover them.
#include "fakes.h"
#include "tests.h"

#include "services/settings_service.h"
#include "services/sounds.h"
#include "services/storage_service.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <cmath>
#include <future>

using namespace shard::ui::services;
using servicestest::fileExists;
using servicestest::writeFile;

namespace {

void testSettings(const std::string& root)
{
  servicestest::TestLoop loop;
  servicestest::FakeShell shell;
  Worker files("files");
  Worker dialogs("dialogs");
  const std::string file = joinPath(root, "settings.json");
  // An older file: no recording priority, a zero limit, an h265 export.
  writeFile(file, R"({"storage":{"limitGb":0},"export":{"codec":"h265"},"app":{"hardwareAcceleration":false}})");
  const SettingsOptions options{root, loop.executor(), &files, &dialogs, &shell};
  SettingsManager settings(options);
  CHECK(!settings.get().storage.autoCleanup && settings.get().storage.limitGb == 20);
  CHECK_EQ(settings.get().exportSettings.encoder, std::string("libx265"));

  int changes = 0;
  auto subscription = settings.changed.subscribe([&](const auto&) { ++changes; });
  auto next = settings.get();
  next.storage.limitGb = 55;
  next.app.recordingPriority = true; // has its own call
  std::optional<Result<shard::contract::Settings>> saved;
  settings.save(next, [&](auto result) { saved = result; });
  CHECK(settings.get().storage.limitGb == 55 && settings.snapshot().storage.limitGb == 55 && changes == 1);
  CHECK(loop.until([&] { return saved.has_value(); }) && *saved && !(*saved)->app.recordingPriority);
  settings.setRecordingPriority(true);
  next.app.hardwareAcceleration = true;
  CHECK(settings.needsRestart(next) && !settings.needsRestart(settings.get()));
  files.runSync([] {});
  CHECK(SettingsManager(options).get().storage.limitGb == 55 && SettingsManager(options).get().app.recordingPriority);

  // Pickers: closed, then a choice.
  std::optional<std::string> picked;
  settings.pickClipsFolder([&](auto result) { picked = result.value(); });
  CHECK(loop.until([&] { return picked.has_value(); }) && picked->empty() && shell.requests.back().folder == root);
  shell.answer = "C:/sound.wav";
  settings.pickClipSound([&](auto result) { picked = result.value(); });
  CHECK(loop.until([&] { return picked && !picked->empty(); }) && shell.requests.back().filters.size() == 2);

  // A file that cannot be written is reported; the settings still apply.
  std::filesystem::remove(toPath(file));
  std::filesystem::create_directories(toPath(file + "/blocked"));
  saved.reset();
  next.storage.limitGb = 66;
  settings.save(next, [&](auto result) { saved = result; });
  CHECK(loop.until([&] { return saved.has_value(); }) && !*saved && settings.get().storage.limitGb == 66);

  const std::string games = joinPath(root, "games.json");
  seedGamesFile(games);
  CHECK(readTextFile(games)->find("\"version\":9") != std::string::npos);
  writeFile(games, "mine");
  seedGamesFile(games);
  CHECK_EQ(*readTextFile(games), std::string("mine"));
}

void testStorage(const std::string& root)
{
  servicestest::TestLoop loop;
  servicestest::FakeMedia media;
  servicestest::FakeShell shell;
  Worker desktop("desktop");
  auto settings = shard::contract::makeDefaultSettings();
  settings.storage.limitGb = 1;
  LibraryOptions libraryOptions;
  libraryOptions.userDataDir = root;
  libraryOptions.executor = loop.executor();
  libraryOptions.media = &media;
  libraryOptions.shell = &shell;
  libraryOptions.desktopWorker = &desktop;
  libraryOptions.settings = [&]() -> const shard::contract::Settings& { return settings; };
  LibraryManager library(std::move(libraryOptions));
  library.start();

  // Ten clips of 150 MB that are two days old, by the book: files stay tiny.
  bool ready = false;
  library.withDatabase(
      [&](shard::library::Library& database) {
        for (int i = 0; i < 10; ++i) {
          shard::contract::ClipRecord clip;
          clip.path = joinPath(root, "clip" + std::to_string(i) + ".mp4");
          writeFile(clip.path, "video");
          clip.source = "clip";
          clip.createdAt = static_cast<double>(nowMs()) - (20 - i) * 86400000.0;
          clip.sizeBytes = 150.0 * 1024 * 1024;
          database.addClip(clip, std::nullopt, std::nullopt, clip.createdAt);
        }
        return true;
      },
      [&](const Status&) { ready = true; });
  CHECK(loop.until([&] { return ready && library.clips().size() == 10; }));

  int cleaned = 0;
  StorageOptions options;
  options.userDataDir = root;
  options.executor = loop.executor();
  options.library = &library;
  options.settings = [&] { return settings.storage; };
  options.cleaned = [&](int count) { cleaned += count; };
  options.log = [](const std::string&) {};
  options.timers = &desktop;
  StorageManager storage(std::move(options));
  int reports = 0;
  auto subscription = storage.changed.subscribe([&](const auto&) { ++reports; });

  // 1500 MB over a target of 1024: more than a quarter, so it asks first.
  // The database is busy until both checks wait for it, so they share a pass.
  std::promise<void> release;
  library.withDatabase([busy = release.get_future().share()](shard::library::Library&) {
    busy.wait();
    return false;
  });
  storage.start();
  storage.check();
  release.set_value();
  CHECK(loop.until([&] { return reports == 1; }) && storage.status().reason == "needs-review" && cleaned == 0);
  const double amount = storage.status().reclaimBytes;
  std::optional<int> removed;
  storage.cleanUpNow(amount - 1, [&](const Result<int>& result) { removed = result.value(); });
  CHECK(loop.until([&] { return removed.has_value(); }) && *removed == 0 && library.clips().size() == 10);
  removed.reset();
  storage.cleanUpNow(amount, [&](const Result<int>& result) { removed = result.value(); });
  CHECK(loop.until([&] { return removed.has_value(); }) && *removed == 4 && cleaned == 4);
  CHECK(library.clips().size() == 6 && !fileExists(joinPath(root, "clip0.mp4")) &&
        fileExists(joinPath(root, "clip9.mp4")));
  CHECK_EQ(storage.status().reason, std::string("within-target"));
  CHECK_EQ(reports, 3); // the shared check and the two clean-ups

  auto draft = settings.storage;
  draft.autoCleanup = false;
  std::optional<std::string> reason;
  storage.preview(draft, [&](const auto& result) { reason = result->reason; });
  CHECK(loop.until([&] { return reason.has_value(); }) && *reason == "disabled");

  storage.stop();
  removed.reset();
  settings.storage.limitGb = 0.1;
  storage.cleanUpNow(1e12, [&](const Result<int>& result) { removed = result.value(); });
  CHECK(loop.until([&] { return removed.has_value(); }) && *removed == 0);
  desktop.stop();
}

class FakeOutput final : public shard::ui::platform::AudioOutput {
public:
  bool play(shard::ui::platform::SoundData sound, float gain, std::string&) override
  {
    plays.emplace_back(sound->size(), gain);
    return true;
  }
  void stop() override {}
  bool playing() const override { return false; }
  std::vector<std::pair<size_t, float>> plays;
};

void testSounds(const std::string& root)
{
  servicestest::TestLoop loop;
  const std::string custom = joinPath(root, "mine.wav");
  writeFile(custom, "sound");
  SoundOptions options;
  options.executor = loop.executor();
  options.defaultSound = joinPath(root, "default.wav");
  writeFile(options.defaultSound, "built-in");
  auto output = std::make_unique<FakeOutput>();
  auto& plays = output->plays;
  options.output = std::move(output);
  int decodes = 0;
  options.decode = [&](const std::string& path) {
    ++decodes;
    if (readTextFile(path) == "broken")
      throw std::runtime_error("This file cannot be played as a sound");
    return std::make_shared<const std::vector<float>>(readTextFile(path)->size());
  };
  SoundManager sounds(std::move(options));
  shard::contract::AppSettings app;
  app.clipSoundPath = custom;
  app.clipSoundVolume = 0.5;
  const auto settle = [&] {
    bool done = false;
    sounds.preview("", 5, [&](const Status& status) { done = status.ok(); });
    CHECK(loop.until([&] { return done; }));
  };
  sounds.prepare(app);
  sounds.playClipSound(app);
  sounds.playClipSound(app);
  settle();
  CHECK(plays.size() == 3 && plays[0].first == 5 && plays[0].second == 0.5f);
  CHECK(plays.size() == 3 && plays[2].first == 8 && plays[2].second == 1.f);
  CHECK_EQ(decodes, 2); // kept while it stays the same file
  app.clipSound = false;
  sounds.playClipSound(app);
  app.clipSound = true;
  std::filesystem::remove(toPath(custom));
  sounds.playClipSound(app); // gone: the built-in one
  settle();
  CHECK(plays.size() == 5 && plays[3].first == 8);
  writeFile(custom, "broken");
  std::optional<Status> failed;
  sounds.preview(custom, 1, [&](const Status& status) { failed = status; });
  CHECK(loop.until([&] { return failed.has_value(); }) && !*failed);
}

void testSoundFile()
{
  const std::string path = joinPath(joinPath(SHARD_UI_ASSETS, "sounds"), "Clip Sound.wav");
  const auto sound = decodeSound(path);
  float peak = 0;
  for (const float sample : *sound)
    peak = std::max(peak, std::abs(sample));
  CHECK(sound->size() > 4800 && sound->size() < 48000 * 4 && peak > 0.01f && peak <= 1.5f);
  for (const AVCodecID codec : {AV_CODEC_ID_MP3, AV_CODEC_ID_VORBIS, AV_CODEC_ID_FLAC, AV_CODEC_ID_AAC, AV_CODEC_ID_WMAV2,
                                AV_CODEC_ID_PCM_S16LE, AV_CODEC_ID_PCM_S24LE, AV_CODEC_ID_PCM_F32LE})
    if (!avcodec_find_decoder(codec))
      std::printf("note: this FFmpeg has no %s decoder\n", avcodec_get_name(codec));

  // The real output, nearly silent and short.
  const auto output = shard::ui::platform::createAudioOutput();
  const auto quiet = std::make_shared<const std::vector<float>>(48000 / 5 * 2, 0.001f);
  std::string error;
  if (!output->play(quiet, 0.1f, error)) {
    std::printf("note: no audio output: %s\n", error.c_str());
    return;
  }
  CHECK(output->play(quiet, 0.1f, error)); // replaces the first
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (output->playing() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(!output->playing());
}

} // namespace

void servicestest::runSettingsTests()
{
  for (const auto test : {testSettings, testStorage, testSounds}) {
    const shardtest::TempDir temp("shard-settings");
    test(fromPath(temp.path));
  }
  testSoundFile();
}
