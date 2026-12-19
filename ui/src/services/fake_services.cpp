#include "services/fake_services.h"

#include "services/capture_model.h"
#include "services/core_messages.h"
#include "services/hotkey_rules.h"
#include "services/image_file.h"
#include "services/library_query.h"
#include "services/text.h"

#include "shard/library/library_import.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <random>
#include <tuple>

namespace shard::ui::services {

namespace {

using namespace contract;

constexpr double kMinute = 60.0 * 1000.0;
constexpr double kHour = 60.0 * kMinute;
constexpr double kDay = 24.0 * kHour;

constexpr const char* kNotConnected = "The capture core is not running.";
constexpr const char* kNoClip = "This clip is no longer in the library.";

// Invented titles: screenshots must not carry real trademarks.
struct SampleGame {
  const char* id;
  const char* name;
  const char* exe;
  const char* launcher;
  uint32_t color;
};
constexpr SampleGame kGames[] = {
    {"steam:100010", "Hollow Meridian", "hollowmeridian.exe", "steam", 0x5b8def},
    {"steam:100020", "Ironwake Online", "ironwake-win64-shipping.exe", "steam", 0xd9733f},
    {"epic:starfall", "Starfall Circuit", "starfall.exe", "epic", 0x9a6be0},
    {"riot:bastion", "Bastion Nine", "bastion9.exe", "riot", 0xd2505a},
    {"user:pixelgolf", "Pixel Golf 2", "pixelgolf2.exe", "", 0x58a65c},
    {"steam:100030", "The Long Thaw", "thaw.exe", "steam", 0x4fb0c6},
    {"steam:100040", "Chronicles of the Drowned Cartographer: Definitive Anniversary Edition", "cartographer.exe", "steam",
     0xb08a3c},
    {"epic:koi", "Koi", "koi.exe", "epic", 0xe07a9a},
    {"steam:100050", "Orbital Salvage Crew", "orbitalsalvage.exe", "steam", 0x7a8794},
};
constexpr int kThumbnails = 60; // drawing one per clip would slow every start

// What people call their edits and renamed clips.
constexpr const char* kTitles[] = {
    "Triple kill on the bridge",
    "that one jump",
    "Boss 3 first try with the starter sword and no healing, the whole fight from the gate to the end (final cut v2)",
    "Evening session highlights",
    "squad wipe",
    "Glitch under the map near the harbour, happens every time after loading a save",
    "ace",
    "New personal best",
};

struct FakeState;

struct FakeCore final : CoreService {
  explicit FakeCore(FakeState& state) : s(state) {}
  const CoreStatus& status() const override { return current; }
  const CoreState& state() const override { return core; }
  void restart() override;
  void call(const std::string& method, nlohmann::json params, Callback<nlohmann::json> done,
            std::chrono::milliseconds timeout) override;
  FakeState& s;
  CoreStatus current;
  CoreState core;
};

struct FakeCapture final : CaptureService {
  explicit FakeCapture(FakeState& state) : s(state) {}
  const CaptureStatus& status() const override { return model.status(); }
  void saveClip(double seconds, StatusCallback done) override;
  void startRecording(StatusCallback done) override { record(true, std::move(done)); }
  void stopRecording(StatusCallback done) override { record(false, std::move(done)); }
  void toggleRecording(StatusCallback done) override { record(!status().recording, std::move(done)); }
  void listAudioDevices(Callback<std::vector<AudioDeviceInfo>> done) override;
  void listMonitors(Callback<std::vector<MonitorInfo>> done) override;
  void listVideoEncoders(Callback<std::vector<VideoEncoderInfo>> done) override;
  void listProcesses(Callback<std::vector<ProcessInfo>> done) override;
  const RecordingPriorityStatus& recordingPriority() const override { return priority; }
  void setRecordingPriority(bool enabled, Callback<RecordingPriorityStatus> done) override;
  void record(bool on, StatusCallback done);
  void event(const std::string& name, const nlohmann::json& params); // as the core would send it
  FakeState& s;
  CaptureModel model;
  RecordingPriorityStatus priority;
};

struct FakeGames final : GamesService {
  explicit FakeGames(FakeState& state) : s(state) {}
  void list(Callback<std::vector<GameInfo>> done) override;
  void listIgnored(Callback<std::vector<std::string>> done) override;
  void sessions(Callback<std::vector<GameSessionInfo>> done) override;
  void add(const UserGame& game, StatusCallback done) override;
  void update(const std::string& id, const UserGame& game, StatusCallback done) override;
  void remove(const GameInfo& game, StatusCallback done) override;
  void ignoreExe(const std::string& exe, StatusCallback done) override;
  void unignoreExe(const std::string& exe, StatusCallback done) override;
  void explain(const std::string& exe, Callback<DetectionExplain> done) override;
  void icons(std::vector<GameIconRequest> games, Callback<std::map<std::string, std::string>> done) override;
  void appIcons(std::vector<std::string> executables, Callback<std::map<std::string, std::string>> done) override;
  void finish(StatusCallback done);
  FakeState& s;
  std::vector<GameInfo> games;
  std::vector<std::string> ignored;
  std::vector<GameSessionInfo> running;
};

struct FakeLibrary final : LibraryService {
  explicit FakeLibrary(FakeState& state) : s(state) {}
  const std::vector<ClipRecord>& clips() const override { return list; }
  bool loaded() const override { return ready; }
  void addExport(const std::string& path, const std::optional<std::string>& game, Callback<ClipRecord> done) override;
  void rename(const std::string& id, const std::string& name, Callback<ClipRecord> done) override;
  void remove(const std::string& id, StatusCallback done) override;
  void setFavorite(const std::string& id, bool favorite, StatusCallback done) override;
  void importFolder(ImportFolder kind, Callback<LibraryImportResult> done) override;
  void cancelImport() override {}
  void audioTracks(const std::string& id, Callback<std::vector<AudioTrackInfo>> done) override;
  CancelToken waveform(const std::string& id, int streamIndex, int buckets, Callback<WaveformData> done) override;
  CancelToken filmstrip(const std::string& id, int count, int maxWidth, int maxHeight,
                        std::function<void(int, const media::Image&)> frame, StatusCallback done) override;
  void revealInFolder(const std::string&) override {}
  void openExternally(const std::string&) override {}
  void copyFile(const std::string& id, StatusCallback done) override;
  Result<bool> startDrag(const std::string&) override { return Result<bool>::success(true); }
  ClipRecord* find(const std::string& id);
  void notify();
  FakeState& s;
  std::vector<ClipRecord> list;
  bool ready = false;
};

struct FakeStorage final : StorageService {
  explicit FakeStorage(FakeState& state) : s(state) {}
  const policy::StorageStatus& status() const override { return current; }
  void preview(const StorageSettings& draft, Callback<policy::StorageStatus> done) override;
  void cleanUpNow(double maxBytes, Callback<int> done) override;
  std::string defaultClipsFolder() const override { return "C:\\Users\\Sam\\AppData\\Roaming\\Shard"; }
  policy::StoragePlan plan(const StorageSettings& settings, bool approved) const;
  void refresh();
  FakeState& s;
  policy::StorageStatus current;
};

struct FakeSettings final : SettingsService {
  explicit FakeSettings(FakeState& state) : s(state) {}
  const Settings& get() const override { return current; }
  void save(Settings next, Callback<Settings> done) override;
  bool needsRestart(const Settings& draft) const override
  {
    return draft.app.hardwareAcceleration != current.app.hardwareAcceleration;
  }
  void pickClipsFolder(Callback<std::string> done) override;
  void pickClipSound(Callback<std::string> done) override;
  FakeState& s;
  Settings current = makeDefaultSettings();
};

struct FakeHotkeys final : HotkeyService {
  explicit FakeHotkeys(FakeState& state) : s(state) {}
  const std::vector<HotkeyStatus>& status() const override { return current; }
  void beginCapture(std::function<void(const HotkeyCapture&)> next) override { handler = std::move(next); }
  void cancelCapture() override { deliver({}); }
  void suspend() override {}
  void resume() override {}
  std::string conflict(const std::vector<HotkeyEntry>& hotkeys, const std::string& accelerator,
                       const std::string& exceptId) const override
  {
    return hotkeyConflict(hotkeys, accelerator, exceptId);
  }
  void deliver(const HotkeyCapture& capture);
  void rebuild();
  FakeState& s;
  std::vector<HotkeyStatus> current;
  std::function<void(const HotkeyCapture&)> handler;
};

struct FakeSounds final : SoundService {
  explicit FakeSounds(FakeState& state) : s(state) {}
  void preview(const std::string&, double, StatusCallback done) override;
  void stop() override {}
  std::string defaultClipSoundPath() const override { return "Clip Sound.wav"; }
  const std::vector<std::string>& supportedExtensions() const override
  {
    static const std::vector<std::string> kExtensions = {"wav", "mp3", "ogg", "flac", "m4a", "wma", "aac"};
    return kExtensions;
  }
  FakeState& s;
};

struct FakeSystem final : SystemService {
  explicit FakeSystem(FakeState& state) : s(state) {}
  std::string version() const override { return "0.2.0"; }
  std::string platform() const override { return "windows"; }
  std::string locale() const override { return "en-GB"; }
  std::string formatDate(double epochMs, DateStyle style) const override;
  void setMainWindow(void*) override {}
  void setWindowState(const WindowState&) override {}
  void openFolder(const std::string&, StatusCallback done) override;
  void openUrl(const std::string&, StatusCallback done) override;
  void copyText(const std::string&, StatusCallback done) override;
  bool vkcaptureActive() const override { return true; }
  void quit() override { quitRequested.emit(); }
  void restartApp(StatusCallback done) override;
  FakeState& s;
};

struct FakeDiagnostics final : DiagnosticsService {
  explicit FakeDiagnostics(FakeState& state) : s(state) {}
  std::vector<DevConsoleLine> consoleHistory() const override { return lines; }
  void clearConsole() override { lines.clear(); }
  void addConsoleLine(const DevConsoleLine& line) override { log(line.level, line.severity.value_or("info"), line.text); }
  void exportConsole(Callback<std::string> done) override;
  const std::vector<PerfSample>& perfTimeline() const override { return samples; }
  void exportBundle(Callback<std::string> done) override;
  void copyPlaybackReport(const std::string&, const nlohmann::json&, StatusCallback done) override;
  void log(const std::string& level, const std::string& severity, const std::string& text);
  FakeState& s;
  std::vector<DevConsoleLine> lines;
  std::vector<PerfSample> samples;
  int64_t nextId = 1;
};

// Everything shared between the fakes, plus the callback plumbing: results are
// always posted, like the real services do, so pages cannot come to depend on
// an inline callback.
struct FakeState final : FakeServices {
  explicit FakeState(FakeOptions options);
  ~FakeState() override;

  CoreService& core() override { return core_; }
  CaptureService& capture() override { return capture_; }
  GamesService& games() override { return games_; }
  LibraryService& library() override { return library_; }
  StorageService& storage() override { return storage_; }
  SettingsService& settings() override { return settings_; }
  HotkeyService& hotkeys() override { return hotkeys_; }
  SoundService& sounds() override { return sounds_; }
  SystemService& system() override { return system_; }
  DiagnosticsService& diagnostics() override { return diagnostics_; }

  void start() override;
  void shutdown(StatusCallback done) override { reply(std::move(done), okStatus()); }
  void setScenario(FakeScenario scenario) override;
  void tick(double seconds) override;
  void simulateClip(double seconds) override;
  void simulateKey(const HotkeyCapture& capture) override { hotkeys_.deliver(capture); }

  void later(Task task)
  {
    options.executor([weak = std::weak_ptr<int>(alive), task = std::move(task)] {
      if (weak.lock())
        task();
    });
  }
  template <class T> void reply(Callback<T> done, Result<T> result)
  {
    if (done)
      later([done = std::move(done), result = std::move(result)] { done(result); });
  }
  // Answers with `value`, or with "not running" while there is no core.
  template <class T> void coreReply(Callback<T> done, T value)
  {
    reply(std::move(done), connected() ? Result<T>::success(std::move(value)) : Result<T>::failure(kNotConnected));
  }

  double now() const { return (options.now > 0 ? options.now : static_cast<double>(nowMs())) + elapsed * 1000; }
  bool connected() const { return scenario != FakeScenario::CoreFailed && scenario != FakeScenario::Starting; }
  bool gameRunning() const
  {
    return scenario == FakeScenario::Replay || scenario == FakeScenario::Recording || scenario == FakeScenario::Problems;
  }
  bool capturing() const { return gameRunning() || scenario == FakeScenario::Desktop; }
  bool libraryEmpty() const { return scenario == FakeScenario::Empty || scenario == FakeScenario::Starting; }
  std::string iconPath(const SampleGame& game) const
  {
    return joinPath(options.directory, "icon-" + std::to_string(game.color) + ".png");
  }
  ClipRecord makeClip(uint32_t seed, double createdAt, const std::string& source, std::optional<std::string> game,
                      double seconds);
  void buildClips();
  void buildGames();
  void apply();
  PerfSample perf(double t) const;

  FakeOptions options;
  FakeScenario scenario;
  bool ownsDirectory = false;
  double elapsed = 0; // seconds added by tick()
  uint32_t nextClip = 1;
  std::shared_ptr<int> alive = std::make_shared<int>(0);

  FakeCore core_{*this};
  FakeCapture capture_{*this};
  FakeGames games_{*this};
  FakeLibrary library_{*this};
  FakeStorage storage_{*this};
  FakeSettings settings_{*this};
  FakeHotkeys hotkeys_{*this};
  FakeSounds sounds_{*this};
  FakeSystem system_{*this};
  FakeDiagnostics diagnostics_{*this};
};

// ------------------------------------------------------------------- core

void FakeCore::restart()
{
  if (!s.connected())
    s.setScenario(FakeScenario::Idle);
  else
    statusChanged.emit(current);
}

void FakeCore::call(const std::string& method, nlohmann::json, Callback<nlohmann::json> done, std::chrono::milliseconds)
{
  nlohmann::json result = nlohmann::json::object();
  if (method == "ping")
    result = {{"version", "0.2.0"}};
  else if (method == "state.get")
    result = toJson(core);
  if (s.connected() && !isKnownRpcMethod(method))
    return s.reply(std::move(done), Result<nlohmann::json>::failure("-32601: Method not found: " + method));
  s.coreReply(std::move(done), std::move(result));
}

// ---------------------------------------------------------------- capture

void FakeCapture::saveClip(double seconds, StatusCallback done)
{
  if (s.connected() && !status().replayActive)
    return s.reply(std::move(done), Status::failure("Nothing is being captured yet."));
  s.coreReply(std::move(done), Unit{});
  if (status().replayActive)
    s.simulateClip(seconds);
}

void FakeCapture::event(const std::string& name, const nlohmann::json& params)
{
  if (model.apply(name, params, s.now()))
    changed.emit(status());
}

void FakeCapture::record(bool on, StatusCallback done)
{
  if (s.connected() && on != status().recording) {
    if (on) {
      s.scenario = FakeScenario::Recording;
    } else {
      s.scenario = FakeScenario::Replay;
      const double seconds = std::max(1.0, (s.now() - status().recordingStartedAt) / 1000);
      const auto clip = s.makeClip(s.nextClip++, s.now(), "recording", std::string(kGames[0].name), seconds);
      s.library_.list.insert(s.library_.list.begin(), clip);
      s.library_.notify();
      s.later([this, clip] { s.library_.clipAdded.emit({clip, "Recording saved to library"}); });
    }
    s.later([this, on] {
      event("recording.state", {{"active", on}, {"path", on ? "D:\\Clips\\recordings\\Hollow Meridian.mp4" : ""}});
    });
  }
  s.coreReply(std::move(done), Unit{});
}

void FakeCapture::listAudioDevices(Callback<std::vector<AudioDeviceInfo>> done)
{
  s.coreReply(std::move(done), std::vector<AudioDeviceInfo>{
                                   {"default", "Default output", false, false},
                                   {"{out-1}", "Headphones (Aria USB)", false, false},
                                   {"{out-2}", "Monitor speakers (LG ULTRAGEAR)", false, false},
                                   {"default", "Default microphone", true, false},
                                   {"{in-1}", "Microphone (Desk Condenser)", true, false},
                                   {"{in-2}", "Webcam microphone", true, false},
                               });
}

void FakeCapture::listMonitors(Callback<std::vector<MonitorInfo>> done)
{
  s.reply(std::move(done), Result<std::vector<MonitorInfo>>::success({
                               {0, "display-a", "LG ULTRAGEAR (\\\\.\\DISPLAY1)", 2560, 1440, true},
                               {1, "display-b", "DELL U2419H (\\\\.\\DISPLAY2)", 1920, 1080, false},
                           }));
}

void FakeCapture::listVideoEncoders(Callback<std::vector<VideoEncoderInfo>> done)
{
  s.coreReply(std::move(done), std::vector<VideoEncoderInfo>{
                                   {"nvenc_h264", "NVIDIA NVENC H.264", "h264", "nvidia", true},
                                   {"nvenc_hevc", "NVIDIA NVENC HEVC", "hevc", "nvidia", true},
                                   {"nvenc_av1", "NVIDIA NVENC AV1", "av1", "nvidia", true},
                                   {"x264", "x264 (CPU)", "h264", "cpu", false},
                               });
}

void FakeCapture::listProcesses(Callback<std::vector<ProcessInfo>> done)
{
  s.reply(std::move(done), Result<std::vector<ProcessInfo>>::success({
                               {"browser.exe", 4120, "Patch notes - Browser"},
                               {"chat.exe", 7744, "Evening group"},
                               {"hollowmeridian.exe", 18204, "Hollow Meridian"},
                               {"musicplayer.exe", 9316, "Late Night Mix"},
                               {"notepad.exe", 2208, "notes.txt"},
                               {"stream-tool.exe", 15012, ""},
                           }));
}

void FakeCapture::setRecordingPriority(bool enabled, Callback<RecordingPriorityStatus> done)
{
  priority.enabled = priority.installed = priority.current = priority.coreElevated = enabled;
  priority.gpuPriority = enabled ? "set" : "unknown";
  priority.message.reset();
  s.settings_.current.app.recordingPriority = enabled;
  s.later([this, enabled] {
    recordingPriorityChanged.emit(priority);
    if (model.hotkeysReachElevated(enabled))
      changed.emit(status());
  });
  s.reply(std::move(done), Result<RecordingPriorityStatus>::success(priority));
}

// ------------------------------------------------------------------ games

void FakeGames::list(Callback<std::vector<GameInfo>> done) { s.coreReply(std::move(done), games); }
void FakeGames::listIgnored(Callback<std::vector<std::string>> done) { s.coreReply(std::move(done), ignored); }
void FakeGames::sessions(Callback<std::vector<GameSessionInfo>> done) { s.coreReply(std::move(done), running); }

void FakeGames::finish(StatusCallback done)
{
  s.later([this] { changed.emit(); });
  s.coreReply(std::move(done), Unit{});
}

void FakeGames::add(const UserGame& game, StatusCallback done)
{
  if (trimText(game.name).empty() || game.executables.empty())
    return s.reply(std::move(done), Status::failure("Enter a name and at least one executable."));
  GameInfo info;
  info.id = "user:" + lowerText(game.name);
  info.name = game.name;
  info.source = "user";
  info.executables = game.executables;
  info.installPaths = game.installPaths;
  info.emulator = game.emulator;
  info.classification = "confirmed-game";
  games.push_back(std::move(info));
  for (const std::string& exe : game.executables)
    std::erase(ignored, lowerText(exe));
  finish(std::move(done));
}

void FakeGames::update(const std::string& id, const UserGame& game, StatusCallback done)
{
  const auto it = std::find_if(games.begin(), games.end(), [&](const GameInfo& g) { return g.id == id; });
  if (it == games.end())
    return s.reply(std::move(done), Status::failure("This game is no longer in the list."));
  it->name = game.name;
  it->executables = game.executables;
  it->installPaths = game.installPaths;
  it->emulator = game.emulator;
  for (const std::string& exe : game.executables)
    std::erase(ignored, lowerText(exe));
  finish(std::move(done));
}

void FakeGames::remove(const GameInfo& game, StatusCallback done)
{
  std::erase_if(games, [&](const GameInfo& g) { return g.id == game.id; });
  for (const std::string& exe : game.executables)
    if (std::find(ignored.begin(), ignored.end(), exe) == ignored.end())
      ignored.push_back(exe);
  finish(std::move(done));
}

void FakeGames::ignoreExe(const std::string& exe, StatusCallback done)
{
  const std::string key = lowerText(exe);
  if (std::find(ignored.begin(), ignored.end(), key) == ignored.end())
    ignored.push_back(key);
  finish(std::move(done));
}

void FakeGames::unignoreExe(const std::string& exe, StatusCallback done)
{
  std::erase(ignored, lowerText(exe));
  finish(std::move(done));
}

void FakeGames::explain(const std::string& exe, Callback<DetectionExplain> done)
{
  DetectionExplain result;
  result.exe = exe;
  result.pid = 18204;
  result.score = 92;
  result.decision = "DETECTED";
  result.gameId = kGames[0].id;
  result.gameName = kGames[0].name;
  result.reasons = {{"library", 60, "Installed through Steam"},
                    {"foreground", 20, "Had the focus for 4 minutes"},
                    {"graphics", 12, "Presents with Direct3D 12"}};
  s.coreReply(std::move(done), std::move(result));
}

void FakeGames::icons(std::vector<GameIconRequest> requests, Callback<std::map<std::string, std::string>> done)
{
  std::map<std::string, std::string> paths;
  for (const auto& request : requests)
    for (const auto& game : kGames)
      // One sample game has no icon, so pages show their placeholder too.
      if (request.id == game.id && game.launcher[0])
        paths[request.id] = s.iconPath(game);
  s.reply(std::move(done), Result<std::map<std::string, std::string>>::success(std::move(paths)));
}

void FakeGames::appIcons(std::vector<std::string> executables, Callback<std::map<std::string, std::string>> done)
{
  std::map<std::string, std::string> paths;
  for (const auto& exe : executables)
    for (const auto& game : kGames)
      if (lowerText(exe) == game.exe)
        paths[exe] = s.iconPath(game);
  s.reply(std::move(done), Result<std::map<std::string, std::string>>::success(std::move(paths)));
}

// ---------------------------------------------------------------- library

ClipRecord* FakeLibrary::find(const std::string& id)
{
  const auto it = std::find_if(list.begin(), list.end(), [&](const ClipRecord& clip) { return clip.id == id; });
  return it == list.end() ? nullptr : &*it;
}

void FakeLibrary::notify()
{
  s.later([this] {
    changed.emit();
    s.storage_.refresh();
  });
}

void FakeLibrary::addExport(const std::string& path, const std::optional<std::string>& game, Callback<ClipRecord> done)
{
  // Looks like the newest clip, under its own name.
  ClipRecord clip = list.empty() ? ClipRecord{} : list.front();
  clip.id = "export-" + std::to_string(list.size());
  clip.path = path;
  clip.source = "edited";
  clip.game = game;
  clip.protectedClip = false;
  list.insert(list.begin(), clip);
  notify();
  s.reply(std::move(done), Result<ClipRecord>::success(clip));
}

void FakeLibrary::rename(const std::string& id, const std::string& name, Callback<ClipRecord> done)
{
  ClipRecord* clip = find(id);
  if (!clip)
    return s.reply(std::move(done), Result<ClipRecord>::failure(kNoClip));
  try {
    const std::string base = library::validateClipBasename(name);
    clip->path = clip->path.substr(0, clip->path.size() - clipFileName(*clip).size()) + base + ".mp4";
  } catch (const std::exception& e) {
    return s.reply(std::move(done), Result<ClipRecord>::failure(e.what()));
  }
  notify();
  s.reply(std::move(done), Result<ClipRecord>::success(*clip));
}

void FakeLibrary::remove(const std::string& id, StatusCallback done)
{
  if (!std::erase_if(list, [&](const ClipRecord& clip) { return clip.id == id; }))
    return s.reply(std::move(done), Status::failure(kNoClip));
  notify();
  s.reply(std::move(done), okStatus());
}

void FakeLibrary::setFavorite(const std::string& id, bool favorite, StatusCallback done)
{
  ClipRecord* clip = find(id);
  if (!clip)
    return s.reply(std::move(done), Status::failure(kNoClip));
  clip->protectedClip = favorite ? 1 : 0;
  notify();
  s.reply(std::move(done), okStatus());
}

void FakeLibrary::importFolder(ImportFolder kind, Callback<LibraryImportResult> done)
{
  constexpr int kTotal = 6;
  LibraryImportResult result;
  for (int i = 0; i < kTotal; ++i) {
    const std::string name = "MedalTV clip " + std::to_string(i + 1) + ".mp4";
    s.later([this, i, name] { importProgress.emit({i, kTotal, name}); });
    const bool clips = kind == ImportFolder::MedalClips;
    auto clip = s.makeClip(s.nextClip++, s.now() - (40 + i) * kDay, clips ? "clip" : "edited",
                           clips ? std::optional<std::string>(kGames[i % 3].name) : std::nullopt, 24 + i * 7);
    clip.importedFrom = "medal";
    list.push_back(std::move(clip));
    ++result.imported;
  }
  result.skipped = 2;
  s.later([this] { importProgress.emit({kTotal, kTotal, ""}); });
  notify();
  s.reply(std::move(done), Result<LibraryImportResult>::success(result));
}

void FakeLibrary::audioTracks(const std::string& id, Callback<std::vector<AudioTrackInfo>> done)
{
  if (!find(id))
    return s.reply(std::move(done), Result<std::vector<AudioTrackInfo>>::failure(kNoClip));
  s.reply(std::move(done), Result<std::vector<AudioTrackInfo>>::success({
                               {2, 1, "aac", "System audio", "output", 2, 48000, 160000},
                               {3, 2, "aac", "Microphone", "input", 2, 48000, 160000},
                               {4, 3, "aac", "chat.exe", "process", 2, 48000, 160000},
                           }));
}

uint32_t textSeed(const std::string& text)
{
  uint32_t seed = 0;
  for (const char c : text)
    seed = fakeHash(seed ^ static_cast<unsigned char>(c));
  return seed;
}

CancelToken FakeLibrary::waveform(const std::string& id, int streamIndex, int buckets, Callback<WaveformData> done)
{
  const ClipRecord* clip = find(id);
  if (!clip) {
    s.reply(std::move(done), Result<WaveformData>::failure(kNoClip));
    return {};
  }
  WaveformData data;
  data.duration = clip->durationMs / 1000;
  const uint32_t seed = textSeed(id) + static_cast<uint32_t>(streamIndex) * 131;
  for (int i = 0; i < std::clamp(buckets, 128, 8000); ++i) {
    const double loud = fakeNoise(seed, i / 90.0);
    data.peaks.push_back(std::min(1.0, loud * loud * (0.35 + 0.65 * fakeNoise(seed + 9, i / 2.0))));
  }
  s.reply(std::move(done), Result<WaveformData>::success(std::move(data)));
  return {};
}

CancelToken FakeLibrary::filmstrip(const std::string& id, int count, int maxWidth, int maxHeight,
                                   std::function<void(int, const media::Image&)> frame, StatusCallback done)
{
  if (!find(id)) {
    s.reply(std::move(done), Status::failure(kNoClip));
    return {};
  }
  const auto stopped = std::make_shared<bool>(false);
  const uint32_t seed = textSeed(id);
  const int height = std::min(maxHeight, maxWidth * 9 / 16);
  for (int i = 0; i < count; ++i)
    s.later([=] {
      if (!*stopped && frame)
        frame(i, fakeFrame(seed, i * 0.5, height * 16 / 9, height));
    });
  s.later([=] {
    if (done)
      done(*stopped ? Status::failure(kCancelled) : okStatus());
  });
  return CancelToken([stopped] { *stopped = true; });
}

void FakeLibrary::copyFile(const std::string&, StatusCallback done) { s.reply(std::move(done), okStatus()); }

// ---------------------------------------------------------------- storage

policy::StoragePlan FakeStorage::plan(const StorageSettings& settings, bool approved) const
{
  std::vector<policy::StorageClip> clips;
  for (const auto& clip : s.library_.list) {
    policy::StorageClip entry;
    static_cast<ClipRecord&>(entry) = clip;
    entry.importedAt = clip.createdAt;
    clips.push_back(std::move(entry));
  }
  return policy::planStorageCleanup(clips, settings, s.now(), approved);
}

void FakeStorage::refresh()
{
  current = plan(s.settings_.current.storage, false).status;
  changed.emit(current);
}

void FakeStorage::preview(const StorageSettings& draft, Callback<policy::StorageStatus> done)
{
  s.reply(std::move(done), Result<policy::StorageStatus>::success(plan(draft, false).status));
}

void FakeStorage::cleanUpNow(double maxBytes, Callback<int> done)
{
  const auto planned = plan(s.settings_.current.storage, true);
  int removed = 0;
  if (planned.status.reclaimBytes <= maxBytes)
    for (const auto& id : planned.ids)
      removed += static_cast<int>(std::erase_if(s.library_.list, [&](const ClipRecord& clip) { return clip.id == id; }));
  s.library_.notify();
  s.reply(std::move(done), Result<int>::success(removed));
}

// --------------------------------------------------------------- settings

void FakeSettings::save(Settings next, Callback<Settings> done)
{
  next.app.recordingPriority = current.app.recordingPriority;
  current = std::move(next);
  s.hotkeys_.rebuild();
  s.later([this] {
    if (s.capture_.model.configure(current))
      s.capture_.changed.emit(s.capture_.status());
    changed.emit(current);
    s.hotkeys_.changed.emit(s.hotkeys_.current);
    s.storage_.refresh();
  });
  s.reply(std::move(done), Result<Settings>::success(current));
}

void FakeSettings::pickClipsFolder(Callback<std::string> done)
{
  s.reply(std::move(done), Result<std::string>::success("D:\\Clips"));
}

void FakeSettings::pickClipSound(Callback<std::string> done)
{
  s.reply(std::move(done), Result<std::string>::success("D:\\Sounds\\ping.wav"));
}

// ------------------------------------------------------- hotkeys and sound

void FakeHotkeys::deliver(const HotkeyCapture& capture)
{
  if (!handler)
    return;
  const auto target = handler;
  if (capture.kind == HotkeyCapture::Kind::Captured || capture.kind == HotkeyCapture::Kind::Cancelled)
    handler = nullptr;
  s.later([target, capture] { target(capture); });
}

void FakeHotkeys::rebuild()
{
  current.clear();
  for (const auto& hotkey : s.settings_.current.hotkeys)
    current.push_back({hotkey.id, hotkey.accelerator, true, ""});
  if (s.scenario == FakeScenario::Problems && !current.empty()) {
    current.back().ok = false;
    current.back().error = "Another program already uses this shortcut.";
  }
}

void FakeSounds::preview(const std::string&, double, StatusCallback done) { s.reply(std::move(done), okStatus()); }

// ----------------------------------------------------------------- system

std::string FakeSystem::formatDate(double epochMs, DateStyle style) const
{
  static constexpr const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  if (style == DateStyle::Relative)
    if (const std::string age = relativeAge(s.now() - epochMs); !age.empty())
      return age;
  // UTC keeps screenshots identical on every machine.
  const std::string iso = isoTimestamp(static_cast<int64_t>(epochMs));
  const std::string year = iso.substr(0, 4);
  const std::string date = std::to_string(std::stoi(iso.substr(8, 2))) + " " + kMonths[std::stoi(iso.substr(5, 2)) - 1];
  if (style == DateStyle::DateTime)
    return date + " " + year + ", " + iso.substr(11, 5);
  return year == isoTimestamp(static_cast<int64_t>(s.now())).substr(0, 4) ? date : date + " " + year;
}

void FakeSystem::openFolder(const std::string&, StatusCallback done) { s.reply(std::move(done), okStatus()); }
void FakeSystem::openUrl(const std::string&, StatusCallback done) { s.reply(std::move(done), okStatus()); }
void FakeSystem::copyText(const std::string&, StatusCallback done) { s.reply(std::move(done), okStatus()); }

void FakeSystem::restartApp(StatusCallback done)
{
  s.reply(std::move(done), s.capture_.status().recording ? Status::failure("Stop your recording before restarting.")
                                                        : okStatus());
}

// ------------------------------------------------------------ diagnostics

void FakeDiagnostics::log(const std::string& level, const std::string& severity, const std::string& text)
{
  DevConsoleLine line;
  line.id = nextId++;
  line.t = s.now();
  line.level = level;
  line.severity = severity;
  line.text = text;
  if (level == "core")
    line.stream = "stderr";
  lines.push_back(line);
  consoleLines.emit({line});
}

void FakeDiagnostics::exportConsole(Callback<std::string> done)
{
  s.reply(std::move(done), Result<std::string>::success("D:\\shard-console.log"));
}
void FakeDiagnostics::exportBundle(Callback<std::string> done)
{
  s.reply(std::move(done), Result<std::string>::success("D:\\Shard-diagnostics.zip"));
}
void FakeDiagnostics::copyPlaybackReport(const std::string&, const nlohmann::json&, StatusCallback done)
{
  s.reply(std::move(done), okStatus());
}

// ------------------------------------------------------------------ state

FakeState::FakeState(FakeOptions input) : options(std::move(input)), scenario(options.scenario)
{
  namespace fs = std::filesystem;
  if (options.directory.empty()) {
    std::random_device random;
    options.directory = fromPath(fs::temp_directory_path() /
                                 ("shard-sample-" + std::to_string(random()) + "-" + std::to_string(random())));
    ownsDirectory = true;
  }
  std::error_code ec;
  fs::create_directories(toPath(options.directory), ec);
  std::string ignored;
  for (const auto& game : kGames)
    writePng(fakeIcon(game.color), iconPath(game), ignored);

  auto& settings = settings_.current;
  settings.audioSources = {
      {"default", "System audio", "output", std::nullopt, 1.0, true, false},
      {"{in-1}", "Microphone (Desk Condenser)", "input", std::nullopt, 1.2, true, false},
      {"", "chat.exe", "process", "::chat.exe", 0.8, true, true},
  };
  settings.hotkeys.insert(settings.hotkeys.begin(),
                          {"save_30", "Save last 30 seconds", "Ctrl+Shift+F8", "save_clip", 30.0, std::string("sec")});
  if (!libraryEmpty()) {
    buildClips();
    buildGames();
  }
  apply();
}

FakeState::~FakeState()
{
  alive.reset();
  if (ownsDirectory) {
    std::error_code ec;
    std::filesystem::remove_all(toPath(options.directory), ec);
  }
}

ClipRecord FakeState::makeClip(uint32_t seed, double createdAt, const std::string& source,
                               std::optional<std::string> game, double seconds)
{
  ClipRecord clip;
  clip.id = "clip-" + std::to_string(seed);
  const uint32_t random = fakeHash(seed);
  const char* folder = source == "recording" ? "recordings" : source == "edited" ? "editor" : "clips";
  clip.path = std::string("D:\\Clips\\") + folder + "\\";
  if (source == "edited" || seed % 10 == 6) {
    clip.path += std::string(kTitles[random % std::size(kTitles)]) + (seed > std::size(kTitles) ? " " + std::to_string(seed) : "");
  } else {
    // The core's own names: clip_2026-12-16_14-05-09
    std::string when = isoTimestamp(static_cast<int64_t>(createdAt)).substr(0, 19);
    for (char& c : when)
      c = c == 'T' ? '_' : c == ':' ? '-' : c;
    clip.path += (source == "recording" ? "recording_" : "clip_") + when;
  }
  clip.path += ".mp4";
  // Some clips have no thumbnail: pages need that state as well.
  if (seed % 16 != 7) {
    const uint32_t drawing = seed % kThumbnails;
    clip.thumb = joinPath(options.directory, "thumb-" + std::to_string(drawing) + ".png");
    std::error_code ec;
    if (!std::filesystem::exists(toPath(clip.thumb), ec)) {
      std::string ignored;
      writePng(fakeFrame(drawing, 0, 320, 180), clip.thumb, ignored);
    }
  }
  clip.game = std::move(game);
  clip.createdAt = createdAt;
  clip.durationMs = seconds * 1000;
  const double megabits = source == "edited" ? 9 : 26;
  clip.sizeBytes = std::round(seconds * megabits / 8 * 1e6 * (0.8 + (random % 100) / 250.0));
  constexpr std::pair<int, int> kSizes[] = {{1920, 1080}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {1280, 720}};
  std::tie(clip.width, clip.height) = kSizes[seed % std::size(kSizes)];
  clip.fps = seed % 8 == 3 ? 30 : seed % 12 == 4 ? 120 : 60;
  clip.source = source;
  return clip;
}

void FakeState::buildClips()
{
  auto& clips = library_.list;
  clips.clear();
  constexpr double kLengths[] = {30, 60, 60, 300, 15, 60, 120, 30};
  double at = now() - 4 * kMinute;
  int leftToday = 9;
  for (int i = 0; i < options.clipCount; ++i) {
    const uint32_t seed = nextClip++;
    const uint32_t random = fakeHash(seed);
    const std::string source = i % 23 == 4 ? "recording" : i % 9 == 3 ? "edited" : "clip";
    std::optional<std::string> game;
    if (i % 13 != 9)
      game = kGames[random % std::size(kGames)].name;
    const double seconds = source == "recording" ? 1800 + random % 5400
                           : source == "edited"  ? 8 + random % 80
                                                 : kLengths[(random >> 8) % std::size(kLengths)];
    auto clip = makeClip(seed, at, source, std::move(game), seconds);
    clip.protectedClip = i % 9 == 2;
    if (i % 31 == 12)
      clip.importedFrom = "medal";
    if (source != "edited" && i % 12 == 5) {
      ClipLagInfo lag;
      lag.frames = seconds * 60;
      lag.lagged = 42;
      lag.skipped = 6;
      lag.cause = i % 24 == 5 ? "gpu_starved" : "encoder_overloaded";
      lag.segments = {{seconds * 0.3, seconds * 0.35, 30, 2, lag.cause},
                      {seconds * 0.7, seconds * 0.72, 12, 4, lag.cause}};
      clip.lag = std::move(lag);
    }
    clips.push_back(std::move(clip));
    // Evenings with many clips, sometimes a day or two without any.
    if (--leftToday > 0) {
      at -= (2 + fakeHash(seed + 2) % 22) * kMinute;
    } else {
      leftToday = 6 + static_cast<int>(fakeHash(seed + 3) % 22);
      at -= (16 + fakeHash(seed + 1) % 10 + (seed % 5 == 0 ? 24 : 0)) * kHour;
    }
  }
}

void FakeState::buildGames()
{
  games_.games.clear();
  for (const auto& sample : kGames) {
    GameInfo game;
    game.id = sample.id;
    game.name = sample.name;
    game.source = sample.launcher[0] ? "discovered" : "user";
    game.executables = {sample.exe};
    if (sample.launcher[0]) {
      game.launchers = {{sample.launcher, game.id.substr(game.id.find(':') + 1)}};
      game.installPaths = {std::string("D:\\Games\\") + sample.name};
    }
    game.productType = "game";
    game.classification = "confirmed-game";
    games_.games.push_back(std::move(game));
  }
  games_.games.back().stale = true; // uninstalled since it was found
  games_.ignored = {"benchmark.exe", "launcherhelper.exe"};
}

PerfSample FakeState::perf(double t) const
{
  const double n = fakeNoise(77, t / 5000);
  const bool spike = scenario == FakeScenario::Problems && fakeNoise(5, t / 9000) > 0.6;
  PerfSample sample;
  sample.t = t;
  sample.active = capturing();
  sample.lagged = spike ? std::round(14 * n) : 0;
  sample.fps = 60 - sample.lagged;
  sample.frameTimeMs = 2.1 + n * 1.4 + (spike ? 9 : 0);
  sample.rendered = 60;
  sample.encoded = 60 - sample.lagged;
  sample.renderLagPct = sample.lostPct = sample.lagged / 60 * 100;
  sample.gpu.available = true;
  sample.gpu.engine3d = 78 + n * 14 + (spike ? 8 : 0);
  sample.gpu.videoEncode = 12 + n * 5;
  sample.gpu.copy = 3 + n * 2;
  if (gameRunning())
    sample.gpu.game3d = 74 + n * 14;
  sample.gpu.shard3d = 1.2 + n;
  sample.gpu.shardEncode = 12 + n * 5;
  if (spike) {
    sample.cause = "gpu_starved";
    sample.hint = "The game uses the whole GPU. Limit its frame rate or turn on Recording priority.";
  }
  return sample;
}

// Derives every service's state from the scenario, without notifying.
void FakeState::apply()
{
  auto& status = core_.current;
  status = {};
  status.version = connected() ? "0.2.0" : "";
  status.phase = scenario == FakeScenario::CoreFailed ? CorePhase::Failed
                 : scenario == FakeScenario::Starting ? CorePhase::Starting
                                                      : CorePhase::Ready;
  status.launchMode = connected() ? "normal" : "none";
  if (scenario == FakeScenario::CoreFailed) {
    status.restarts = 5;
    status.message = "Core crashed 5 times. Restart the app.";
  }

  settings_.current.storage.clipsDir = "D:\\Clips";
  settings_.current.storage.limitGb = scenario == FakeScenario::Problems ? 8 : 60;

  auto& core = core_.core;
  core = {};
  core.version = status.version;
  core.capture = settings_.current.capture;
  core.video = settings_.current.video;
  core.replay = settings_.current.replay;
  core.game = settings_.current.game;
  core.audioSources = settings_.current.audioSources;
  if (connected()) {
    PerfSession session;
    session.processPriority = "high";
    session.hags = false;
    session.adapterName = "NVIDIA GeForce RTX 4070";
    session.adapterVendor = "nvidia";
    session.adapterDriver = "32.0.15.9186";
    session.gpuCountersAvailable = true;
    if (capturing()) {
      if (gameRunning())
        session.capture = {"game", kGames[0].name, 18204, "game_capture", "hook_frames_ready", "D3D12", "shared_texture",
                           "3440x1440"};
      else
        session.capture = {"monitor", "Desktop", 0, "wgc_monitor", "desktop_subject", std::nullopt, std::nullopt, "0x0"};
      session.video = PerfSessionVideo{"3440x1440", "2580x1080", 60, true, "lanczos", "nv12"};
      PerfEncoderPath path;
      path.encoder = "NVIDIA NVENC H.264";
      path.zeroCopy = path.textureCapable = path.nv12Texture = path.gpuScaling = true;
      session.replayEncoder = path;
      if (scenario == FakeScenario::Recording)
        session.recordingEncoder = path;
      core.captureSubjectKind = session.capture.subject;
      core.captureSubjectName = session.capture.name;
      core.ringActive = true;
      core.ringSecondsBuffered = std::min(settings_.current.replay.maxSeconds, 412.0);
      core.ringMbUsed = core.ringSecondsBuffered * 3.4;
    }
    core.perfSession = std::move(session);
  }

  games_.running.clear();
  diagnostics_.samples.clear();
  if (gameRunning()) {
    GameSessionInfo session;
    session.gameId = kGames[0].id;
    session.name = kGames[0].name;
    session.exe = kGames[0].exe;
    session.pid = 18204;
    session.pids = {18204};
    session.startMs = now() - 38 * kMinute;
    session.confidence = 0.97;
    session.launcher = "steam";
    session.primary = true;
    session.elevated = scenario == FakeScenario::Problems;
    games_.running.push_back(session);
    core.foregroundExe = session.exe;
    core.foregroundName = session.name;
    core.foregroundKnown = true;
    core.foregroundPid = session.pid;
    core.sessions = games_.running;
  }
  if (capturing())
    for (int i = 600; i >= 0; --i)
      diagnostics_.samples.push_back(perf(now() - i * 1000));

  auto& capture = capture_.model;
  capture = {};
  capture.setElevationMatters(true);
  capture.configure(settings_.current);
  if (connected()) {
    capture.connected(core, now());
    for (const auto& sample : diagnostics_.samples)
      capture.apply("perf.stats", toJson(sample), now());
    if (gameRunning())
      capture.icon(kGames[0].id, iconPath(kGames[0]));
    if (scenario == FakeScenario::Recording)
      capture.apply("recording.state", {{"active", true}, {"path", "D:\\Clips\\recordings\\recording_now.mp4"}},
                    now() - 754 * 1000);
    if (scenario == FakeScenario::Problems) {
      capture.apply("recording.state", {{"active", true}, {"path", "D:\\Clips\\recordings\\recording_now.mp4"}},
                    now() - 95 * 1000);
      capture.apply("error", {{"code", "STORAGE_SLOW"}, {"message", "The recordings drive is too slow"}}, now());
    }
    if (scenario == FakeScenario::Desktop)
      capture.apply("clip.queued", {{"request", 900}}, now());
  }
  core.recordingActive = capture.status().recording;
  core.recordingPath = capture.status().recordingPath;
  core.perfLatest = capture.status().latest;

  auto& priority = capture_.priority;
  priority.supported = true;
  priority.gpuVendor = "nvidia";
  priority.hags = false;
  priority.message.reset();
  if (scenario == FakeScenario::Problems) {
    priority.enabled = true;
    priority.message = "Windows did not start the elevated core. Turn Recording priority off and on again.";
  }

  library_.ready = scenario != FakeScenario::Starting;
  storage_.current = storage_.plan(settings_.current.storage, false).status;
  hotkeys_.rebuild();
}

void FakeState::start()
{
  later([this] {
    diagnostics_.log("app", "info", "Shard 0.2.0 started");
    diagnostics_.log("core", "info", "[capture] adapter: NVIDIA GeForce RTX 4070 (driver 32.0.15.9186)");
    diagnostics_.log("core", "debug", "[audio] source opened: System audio");
    if (scenario == FakeScenario::CoreFailed)
      diagnostics_.log("core", "error", "[core] exited with code 3221225477");
    else
      diagnostics_.log("event", "info", "ready {\"version\":\"0.2.0\"}");
    if (scenario == FakeScenario::Problems)
      diagnostics_.log("core", "warn", "[perf] 14 frames lagged in the last second (gpu_starved)");
    setScenario(scenario);
  });
}

void FakeState::setScenario(FakeScenario next)
{
  scenario = next;
  elapsed = 0;
  if (libraryEmpty()) {
    library_.list.clear();
    games_.games.clear();
    games_.ignored.clear();
  } else if (library_.list.empty()) {
    buildClips();
    buildGames();
  }
  apply();
  core_.statusChanged.emit(core_.current);
  core_.stateChanged.emit(core_.core);
  capture_.changed.emit(capture_.status());
  capture_.recordingPriorityChanged.emit(capture_.priority);
  games_.changed.emit();
  library_.changed.emit();
  storage_.changed.emit(storage_.current);
  settings_.changed.emit(settings_.current);
  hotkeys_.changed.emit(hotkeys_.current);
  if (next == FakeScenario::Problems)
    system_.toast.emit({ToastKind::Error, describeCoreError("STORAGE_SLOW", "").text, "recording_now.mp4"});
}

void FakeState::tick(double seconds)
{
  elapsed += seconds;
  if (!capturing())
    return;
  const double buffered = std::min(settings_.current.replay.maxSeconds, capture_.status().bufferedSeconds + seconds);
  const PerfSample sample = perf(now());
  auto& samples = diagnostics_.samples;
  samples.push_back(sample);
  if (samples.size() > 3600)
    samples.erase(samples.begin());
  capture_.model.apply("ring.stats", {{"secondsBuffered", buffered}, {"mbUsed", buffered * 3.4}}, now());
  capture_.model.apply("perf.stats", toJson(sample), now());
  diagnostics_.perfSample.emit(sample);
  capture_.changed.emit(capture_.status());
}

void FakeState::simulateClip(double seconds)
{
  const uint32_t request = nextClip++;
  later([this, request, seconds] {
    capture_.event("clip.queued", {{"request", request}, {"requestedSec", seconds}});
    later([this, request, seconds] {
      capture_.event("clip.saved", {{"request", request}, {"requestedSec", seconds}});
      const auto clip = makeClip(request, now(), "clip",
                                 gameRunning() ? std::optional<std::string>(kGames[0].name) : std::nullopt, seconds);
      library_.list.insert(library_.list.begin(), clip);
      library_.changed.emit();
      library_.clipAdded.emit({clip, savedClipNotice(seconds)});
      storage_.refresh();
    });
  });
}

constexpr std::pair<const char*, FakeScenario> kScenarios[] = {
    {"idle", FakeScenario::Idle},           {"replay", FakeScenario::Replay},
    {"recording", FakeScenario::Recording}, {"problems", FakeScenario::Problems},
    {"core-failed", FakeScenario::CoreFailed}, {"starting", FakeScenario::Starting},
    {"desktop", FakeScenario::Desktop},     {"empty", FakeScenario::Empty},
};

} // namespace

std::optional<FakeScenario> fakeScenarioFromName(const std::string& name)
{
  for (const auto& [key, scenario] : kScenarios)
    if (name == key)
      return scenario;
  return std::nullopt;
}

const std::vector<std::string>& fakeScenarioNames()
{
  static const std::vector<std::string> names = [] {
    std::vector<std::string> out;
    for (const auto& entry : kScenarios)
      out.emplace_back(entry.first);
    return out;
  }();
  return names;
}

std::unique_ptr<FakeServices> createFakeServices(FakeOptions options)
{
  return std::make_unique<FakeState>(std::move(options));
}

} // namespace shard::ui::services
