// The whole application behind app_services.h against a real shardcore: own
// folders, screen recording only, no hotkeys, tray or sounds on the machine.
// Skipped when the core cannot record here.
#include "tests.h"

#include "fakes.h"
#include "services/real_services.h"
#include "services/text.h"

#include "shard/contract/settings.h"

#include <algorithm>

using namespace shard::ui::services;
using namespace shard::ui;
using namespace std::chrono_literals;
using nlohmann::json;

namespace {

// Hands the test the keys a hook would report.
struct Keyboard {
  platform::KeyboardHook::Handler handler;
  std::vector<uint32_t> watched;
};
class ScriptedHook final : public platform::KeyboardHook {
public:
  explicit ScriptedHook(std::shared_ptr<Keyboard> keyboard) : keyboard_(std::move(keyboard)) {}
  ~ScriptedHook() override { keyboard_->handler = {}; }
  void watch(const std::vector<uint32_t>& keys) override { keyboard_->watched = keys; }
  void setExclusive(bool) override {}
  void reinstall() override {}
  bool installed() const override { return true; }

private:
  std::shared_ptr<Keyboard> keyboard_;
};

// Real recordings with made-up contents: decoding has tests of its own.
class RecordingMedia final : public MediaAccess {
public:
  bool probe(const std::string& path, shard::media::MediaInfo& info, std::string& error) override
  {
    std::error_code ec;
    const auto size = std::filesystem::file_size(toPath(path), ec);
    if (ec || size < 1000) {
      error = "Invalid video";
      return false;
    }
    info = {};
    info.durationSec = 3;
    info.sizeBytes = static_cast<int64_t>(size);
    info.video.emplace();
    info.video->width = 1280;
    info.video->height = 720;
    info.video->fps = 30;
    return true;
  }
  bool frame(const std::string&, double, int, int, shard::media::Image& out, std::string&) override
  {
    out = {2, 2, std::vector<uint8_t>(16, 255)};
    return true;
  }
  bool frames(const std::string&, const std::vector<double>&, int, int,
              const std::function<void(size_t, shard::media::Image&&)>&, std::string&, const shard::media::CancelFn&) override
  {
    return true;
  }
  bool waveform(const std::string&, int, int, std::vector<float>&, std::string&, const shard::media::CancelFn&) override
  {
    return true;
  }
  bool saveJpeg(const shard::media::Image&, const std::string& path, int, std::string&) override
  {
    servicestest::writeFile(path, "jpeg");
    return true;
  }
  bool loadImage(const std::string&, shard::media::Image&, std::string&) override { return false; }
};

struct Application {
  explicit Application(const std::string& folder, const std::string& core)
  {
    AppServicesOptions options;
    options.userDataDir = folder;
    options.appDir = folder;
    options.assetsDir = SHARD_UI_ASSETS;
    options.version = "0.0.0-test";
    options.executor = loop.executor();
    options.desktop = false;
    options.machine = false;
    options.relaunch = [this] { ++relaunches; }; // only counted: this program must not start itself
    // The real thing where this build has it: thumbnails of real clips.
    options.media = mediaAvailable() ? createMediaAccess() : std::make_unique<RecordingMedia>();
    options.corePath = core;
    // Only games the test adds count: the core must never notice, let alone
    // capture, a game someone is playing on this machine.
    options.coreArgs = {"--user-games-only"};
    options.createHook = [this](platform::KeyboardHook::Handler handler) -> std::unique_ptr<platform::KeyboardHook> {
      keyboard->handler = std::move(handler);
      return std::make_unique<ScriptedHook>(keyboard);
    };
    options.popup = [this](const platform::PopupMessage& message) { popups.push_back(message.text); };
    services = createAppServices(std::move(options));
    subscriptions.push_back(services->system().toast.subscribe([this](const Toast& toast) { toasts.push_back(toast.text); }));
    subscriptions.push_back(services->library().clipAdded.subscribe([this](const ClipAdded& clip) { added.push_back(clip); }));
  }
  void press(uint32_t key, bool ctrl = false)
  {
    platform::KeyPress press{key};
    press.ctrl = ctrl;
    keyboard->handler(press);
    press.down = false;
    keyboard->handler(press);
  }
  static bool said(const std::vector<std::string>& texts, const std::string& text)
  {
    return std::find(texts.begin(), texts.end(), text) != texts.end();
  }
  // Longer than the core waits for an encoder that is behind (30 s).
  bool until(const std::function<bool()>& done, std::chrono::milliseconds timeout = 45s) { return loop.until(done, timeout); }
  // Asks and waits for the answer.
  template <class T, class Call> T ask(Call call)
  {
    std::optional<T> answer;
    call([&](const T& result) { answer = result; });
    CHECK(until([&] { return answer.has_value(); }));
    if (!answer)
      throw std::runtime_error("no answer");
    return *answer;
  }

  int relaunches = 0;
  servicestest::TestLoop loop;
  std::shared_ptr<Keyboard> keyboard = std::make_shared<Keyboard>();
  std::vector<std::string> popups, toasts;
  std::vector<ClipAdded> added;
  std::vector<Subscription> subscriptions;
  std::unique_ptr<AppServices> services;
};

void writeSettings(const std::string& folder)
{
  auto settings = shard::contract::makeDefaultSettings();
  settings.capture.mode = "screen";
  settings.video.preset = "low";
  settings.video.fps = 30;
  settings.video.width = 1280;
  settings.video.height = 720;
  std::erase_if(settings.audioSources, [](const auto& source) { return source.kind != "desktop"; }); // no microphone
  settings.storage.clipsDir = joinPath(folder, "My clips");
  settings.hotkeys = {{"save", "Save clip", "F8", "save_clip", 3, "sec"},
                      {"record", "Record", "Ctrl+F9", "toggle_record", std::nullopt, std::nullopt}};
  servicestest::writeFile(joinPath(folder, "settings.json"), toJson(settings).dump());
  servicestest::prepareRealCore(folder);
}

void testWithRealCore(const std::string& core)
{
  shardtest::TempDir temp;
  const std::string folder = fromPath(temp.path);
  writeSettings(folder);
  Application app(folder, core);
  auto& services = *app.services;
  CHECK_EQ(services.settings().get().video.fps, 30); // readable before the start
  services.start();
  CHECK(app.until([&] { return services.core().status().phase == CorePhase::Ready && services.library().loaded(); }));
  const auto& status = services.capture().status();
  if (!app.until([&] { return status.bufferedSeconds >= 3; }, 15s)) {
    std::printf("the core does not record here; skipping\n");
    for (const auto& toast : app.toasts)
      std::printf("  %s\n", toast.c_str());
    return;
  }

  // Capture status.
  CHECK(status.available && status.replayActive && !status.recording && status.maxSeconds > 0);
  CHECK(status.subject.kind == "monitor" && status.subject.title == "Desktop");
  CHECK(app.until([&] { return status.session.has_value() && !services.diagnostics().perfTimeline().empty(); }));
  CHECK(!services.core().status().version.empty() && services.core().status().launchMode == "normal");

  // An elevated core, as on GitHub's machines, listens to the keys by itself.
  // The app then has to leave them alone, or one press would save twice. What
  // the key does comes from the page here.
  const bool coreListens = status.session && status.session->elevated;

  // Hotkey -> clip -> library, popup.
  CHECK(services.hotkeys().status().size() == 2 && services.hotkeys().status()[0].ok);
  CHECK(!app.keyboard->watched.empty());
  app.press(0x77);
  if (coreListens) {
    CHECK(!app.until([&] { return !services.library().clips().empty(); }, 1500ms));
    services.capture().saveClip(3);
  }
  CHECK(app.until([&] { return services.library().clips().size() == 1; }));
  if (services.library().clips().empty()) // what the core said about it
    for (const auto& line : services.diagnostics().consoleHistory())
      std::printf("  %s\n", line.text.c_str());
  CHECK(app.said(app.popups, "Saved last 3 seconds"));
  if (services.library().clips().empty())
    return;
  const auto clip = services.library().clips()[0];
  CHECK(clip.source == "clip" && servicestest::fileExists(clip.path) && servicestest::fileExists(clip.thumb));
  CHECK(clip.path.find("My clips") != std::string::npos);
  if (mediaAvailable()) {
    CHECK(clip.durationMs > 2000 && clip.durationMs < 6000); // read from the file: about the 3 seconds asked for
    const auto thumb = readTextFile(clip.thumb).value_or("");
    CHECK(thumb.size() > 1000 && thumb.substr(0, 3) == "\xff\xd8\xff"); // a JPEG
  }
  CHECK(app.added.size() == 1 && app.added[0].notice == "Saved last 3 seconds");
  CHECK(app.until([&] { return !status.saving && status.pendingSaves == 0; }));

  // Save from the page.
  CHECK(app.ask<Status>([&](auto done) { services.capture().saveClip(2, done); }).ok());
  CHECK(app.until([&] { return services.library().clips().size() == 2; }));

  // Recording.
  CHECK(app.ask<Status>([&](auto done) { services.capture().startRecording(done); }).ok());
  CHECK(app.until([&] { return status.recording; }));
  CHECK(!app.ask<Status>([&](auto done) { services.system().restartApp(done); }).ok());
  app.until([] { return false; }, 1500ms);
  app.press(0x78); // without Ctrl: not the hotkey
  app.press(0x78, true);
  if (coreListens)
    services.capture().stopRecording();
  CHECK(app.until([&] { return !status.recording && services.library().clips().size() == 3; }));
  CHECK(app.said(app.popups, "Recording started") && app.said(app.popups, "Recording stopped"));
  CHECK(app.until([&] { return app.said(app.toasts, "Recording saved to library"); }));
  const auto& clips = services.library().clips();
  CHECK(std::count_if(clips.begin(), clips.end(), [](const auto& c) { return c.source == "recording"; }) == 1);

  // Settings reach the core and the disk; hotkeys follow.
  auto settings = services.settings().get();
  settings.replay.maxSeconds = 120;
  settings.hotkeys[0].accelerator = "F7";
  CHECK(app.ask<Result<shard::contract::Settings>>([&](auto done) { services.settings().save(settings, done); }).ok());
  CHECK(app.until([&] { return status.maxSeconds == 120; }));
  const std::string stored = readTextFile(joinPath(folder, "settings.json")).value_or("");
  CHECK(stored.find("\"F7\"") != std::string::npos);
  CHECK(app.until([&] {
    const std::string config = readTextFile(joinPath(folder, "core/config.json")).value_or("");
    return config.find("\"maxSeconds\": 120") != std::string::npos;
  }));
  const size_t before = services.library().clips().size();
  app.press(0x77); // the old key
  CHECK(!app.until([&] { return services.library().clips().size() > before; }, 1500ms));

  // Storage.
  shard::contract::StorageSettings draft = settings.storage;
  draft.limitGb = 1;
  const auto storage = app.ask<Result<shard::policy::StorageStatus>>(
      [&](auto done) { services.storage().preview(draft, done); });
  CHECK(storage.ok());

  // Games.
  CHECK(app.ask<Status>([&](auto done) { services.games().add({"Test Game", {"test game.exe"}, {}, false}, done); }).ok());
  using Games = Result<std::vector<shard::contract::GameInfo>>;
  const auto games = app.ask<Games>([&](auto done) { services.games().list(done); });
  CHECK(games.ok() && std::any_of(games->begin(), games->end(), [](const auto& g) { return g.name == "Test Game"; }));
  const auto own = [&](const std::string& name) {
    const auto now = app.ask<Games>([&](auto done) { services.games().list(done); });
    for (const auto& game : now.ok() ? now.value() : std::vector<shard::contract::GameInfo>{})
      if (game.name == name)
        return game;
    return shard::contract::GameInfo{};
  };
  const auto change = [&](const std::string& name, std::vector<std::string> executables, const std::string& next) {
    return app.ask<Status>([&](auto done) { services.games().update(own(name).id, {next, executables, {}, false}, done); }).ok();
  };
  CHECK(change("Test Game", {"test game.exe", "second.exe"}, "Renamed Game"));
  CHECK(own("Test Game").id.empty() && own("Renamed Game").executables.size() == 2);
  CHECK(change("Renamed Game", {"test game.exe"}, "Renamed Game"));
  CHECK(own("Renamed Game").executables == std::vector<std::string>{"test game.exe"});
  CHECK(!change("Test Game", {"test game.exe"}, "Test Game"));
  CHECK(app.ask<Status>([&](auto done) { services.games().remove(own("Renamed Game"), done); }).ok());
  const auto ignored = app.ask<Result<std::vector<std::string>>>([&](auto done) { services.games().listIgnored(done); });
  CHECK(ignored.ok() && app.said(ignored.value(), "test game.exe"));

  // Lists for the settings page.
  using Monitors = Result<std::vector<shard::contract::MonitorInfo>>;
  CHECK(!app.ask<Monitors>([&](auto done) { services.capture().listMonitors(done); })->empty());
  using Encoders = Result<std::vector<VideoEncoderInfo>>;
  CHECK(!app.ask<Encoders>([&](auto done) { services.capture().listVideoEncoders(done); })->empty());
  using Processes = Result<std::vector<ProcessInfo>>;
  CHECK(!app.ask<Processes>([&](auto done) { services.capture().listProcesses(done); })->empty());

  // Rename, stop, and read everything back on the next start.
  using Renamed = Result<shard::contract::ClipRecord>;
  CHECK(app.ask<Renamed>([&](auto done) { services.library().rename(clip.id, "Nice one", done); }).ok());
  const auto console = services.diagnostics().consoleHistory();
  CHECK(std::any_of(console.begin(), console.end(),
                    [](const auto& line) { return line.text.find("clip.saved") != std::string::npos; }));
  CHECK(app.ask<Status>([&](auto done) { services.shutdown(done); }).ok());
  CHECK(services.core().status().phase == CorePhase::Stopped);
  app.services.reset();
  CHECK_EQ(app.relaunches, 0);

  Application again(folder, joinPath(folder, "no such core"));
  again.services->start();
  CHECK(again.until([&] { return again.services->library().loaded(); }));
  CHECK_EQ(again.services->library().clips().size(), before);
  const auto& kept = again.services->library().clips();
  CHECK(std::any_of(kept.begin(), kept.end(), [](const auto& c) { return c.path.find("Nice one") != std::string::npos; }));
  CHECK_EQ(again.services->settings().get().hotkeys[0].accelerator, std::string("F7"));
  again.services.reset(); // without asking for a shutdown first
}

void testWithoutCore()
{
  shardtest::TempDir temp;
  const std::string folder = fromPath(temp.path / "new folder");
  Application app(folder, joinPath(folder, "no such core"));
  auto& services = *app.services;
  services.start();
  CHECK(app.until([&] { return services.core().status().phase == CorePhase::Failed; }, 30s));
  CHECK(!services.core().status().message.empty() && !services.capture().status().available);
  CHECK_EQ(app.toasts.size(), size_t{1});
  const auto monitors = app.ask<Result<std::vector<shard::contract::MonitorInfo>>>(
      [&](auto done) { services.capture().listMonitors(done); });
  CHECK(monitors.ok() && !monitors->empty()); // the app's own list
  const auto saved = app.ask<Status>([&](auto done) { services.capture().saveClip(30, done); });
  CHECK(!saved.ok() && !services.capture().status().saving);
  bool quit = false;
  const auto subscription = services.system().quitRequested.subscribe([&] { quit = true; });
  CHECK(app.ask<Status>([&](auto done) { services.system().restartApp(done); }).ok());
  CHECK(quit && app.relaunches == 0);
  app.ask<Status>([&](auto done) { services.shutdown(done); });
  CHECK_EQ(app.relaunches, 1);
}

// The app's own end: pages reach the services through the pointer that owns
// them, also while capturing ends after the event loop has stopped.
void testFinishLikeTheApp()
{
  shardtest::TempDir temp;
  const std::string folder = fromPath(temp.path);
  Application app(folder, joinPath(folder, "no such core"));
  app.services->start();
  CHECK(app.until([&] { return app.services->core().status().phase == CorePhase::Failed; }, 30s));
  int heard = 0;
  const auto page = app.services->core().statusChanged.subscribe([&](const CoreStatus&) {
    heard += app.services->capture().status().available ? 0 : 1;
  });
  finishAppServices(*app.services);
  CHECK(heard > 0 && app.services->core().status().phase == CorePhase::Stopped);
  app.services.reset();
}

void testDataFolder()
{
  shardtest::TempDir temp;
  std::filesystem::create_directories(temp.path / "ui");
  CHECK(!chooseUserData(fromPath(temp.path / "ui")).development);
  servicestest::writeFile(fromPath(temp.path / "CMakeCache.txt"), "");
  const auto own = chooseUserData(fromPath(temp.path / "ui"));
  CHECK(own.development && own.folder == fromPath(temp.path / "user-data"));
}

} // namespace

void servicestest::runAppTests()
{
  testDataFolder();
  testWithoutCore();
  testFinishLikeTheApp();
#ifdef SHARD_CORE_EXE
  if (std::filesystem::exists(toPath(SHARD_CORE_EXE)))
    testWithRealCore(SHARD_CORE_EXE);
  else
    std::printf("shardcore is not built; skipping the whole application\n");
#endif
}
