#include "services/real_services.h"

#include "platform/autostart.h"
#include "platform/desktop.h"
#include "platform/environment.h"
#include "platform/system_info.h"
#include "platform/threads.h"
#include "services/capture_model.h"
#include "services/core_client.h"
#include "services/diagnostics_service.h"
#include "services/hotkey_service.h"
#include "services/icon_service.h"
#include "services/library_query.h"
#include "services/library_service.h"
#include "services/notifier.h"
#include "services/recording_priority.h"
#include "services/settings_service.h"
#include "services/sounds.h"
#include "services/storage_service.h"
#include "services/system_service.h"
#include "services/text.h"
#include "services/wire_format.h"

#include "shard/util/json.h"
#include "shard/util/paths.h"

#include <future>

namespace shard::ui::services {

using namespace std::chrono_literals;
using namespace contract;
using nlohmann::json;
using util::jsonBoolOr;
using util::jsonStringOr;

namespace {

constexpr std::chrono::milliseconds kCoreShutdown = 20s; // a recording may have to be finished
constexpr std::chrono::milliseconds kQuickCall = 5s;
constexpr const char* kPriorityBusy = "Recording priority is already being changed";

#ifdef _WIN32
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

// Brings results to the UI thread. The tasks are kept here rather than in the
// app's event loop, so that the last ones still run when the loop has ended.
class UiQueue {
public:
  explicit UiQueue(Executor loop) : loop_(std::move(loop)) {}

  static Executor executor(const std::shared_ptr<UiQueue>& queue)
  {
    return [queue](Task task) {
      {
        const std::lock_guard lock(queue->mutex_);
        queue->tasks_.push_back(std::move(task));
      }
      queue->ready_.notify_one();
      queue->loop_([queue] { queue->runOne(); });
    };
  }

  bool runOne()
  {
    Task task;
    {
      const std::lock_guard lock(mutex_);
      if (tasks_.empty())
        return false; // pump() was faster
      task = std::move(tasks_.front());
      tasks_.pop_front();
    }
    task();
    return true;
  }

  // Stands in for the event loop until `done`.
  bool pump(const std::function<bool()>& done, std::chrono::milliseconds timeout)
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!done()) {
      if (runOne())
        continue;
      std::unique_lock lock(mutex_);
      if (!ready_.wait_until(lock, deadline, [&] { return !tasks_.empty(); }))
        return done();
    }
    return true;
  }

private:
  Executor loop_;
  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<Task> tasks_;
};

template <class T> Result<T> mapped(const Result<json>& result, T (*read)(const json&))
{
  return result ? Result<T>::success(read(result.value())) : Result<T>::failure(result.error());
}

// Where the recorder could not keep up, if anywhere.
std::optional<ClipLagInfo> lagOf(const json& params)
{
  const auto it = params.find("lag");
  return it != params.end() && it->is_object() ? std::optional(clipLagInfoFromJson(*it)) : std::nullopt;
}

class SilentOutput final : public platform::AudioOutput {
public:
  bool play(platform::SoundData, float, std::string&) override { return true; }
  void stop() override {}
  bool playing() const override { return false; }
};

class RealServices;

class CoreManager final : public CoreService {
public:
  explicit CoreManager(RealServices& app) : app_(app) {}
  const CoreStatus& status() const override { return current; }
  const CoreState& state() const override { return core; }
  void restart() override;
  void call(const std::string& method, json params, Callback<json> done, std::chrono::milliseconds timeout) override;
  CoreStatus current;
  CoreState core;

private:
  RealServices& app_;
};

class CaptureManager final : public CaptureService {
public:
  explicit CaptureManager(RealServices& app) : app_(app) {}
  const CaptureStatus& status() const override { return model.status(); }
  void saveClip(double seconds, StatusCallback done) override;
  void startRecording(StatusCallback done) override { command("recording.start", std::move(done)); }
  void stopRecording(StatusCallback done) override { command("recording.stop", std::move(done)); }
  void toggleRecording(StatusCallback done) override
  {
    command(status().recording ? "recording.stop" : "recording.start", std::move(done));
  }
  void listAudioDevices(Callback<std::vector<AudioDeviceInfo>> done) override;
  void listMonitors(Callback<std::vector<MonitorInfo>> done) override;
  void listVideoEncoders(Callback<std::vector<VideoEncoderInfo>> done) override;
  void listProcesses(Callback<std::vector<ProcessInfo>> done) override;
  const RecordingPriorityStatus& recordingPriority() const override { return priority; }
  void setRecordingPriority(bool enabled, Callback<RecordingPriorityStatus> done) override;
  void showChange(bool changed_)
  {
    if (changed_)
      changed.emit(status());
  }
  CaptureModel model;
  RecordingPriorityStatus priority;

private:
  void command(const char* method, StatusCallback done);
  RealServices& app_;
};

class GamesManager final : public GamesService {
public:
  explicit GamesManager(RealServices& app) : app_(app) {}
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

private:
  // One after the other; stops at the first that fails.
  void change(std::vector<std::pair<std::string, json>> calls, StatusCallback done);
  RealServices& app_;
};

class RealServices final : public AppServices {
public:
  explicit RealServices(AppServicesOptions options);
  ~RealServices() override;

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
  void shutdown(StatusCallback done) override;
  void finish();

  // A callback for another thread that continues on the UI thread, unless the
  // services are gone by then.
  template <class... Args> std::function<void(Args...)> onUi(std::function<void(Args...)> handler)
  {
    return [executor = executor_, weak = std::weak_ptr<int>(alive_), handler = std::move(handler)](Args... args) {
      executor([weak, handler, ... args = std::move(args)] {
        if (weak.lock())
          handler(args...);
      });
    };
  }
  Task uiTask(Task task)
  {
    return [executor = executor_, weak = std::weak_ptr<int>(alive_), task = std::move(task)] {
      executor([weak, task] {
        if (weak.lock())
          task();
      });
    };
  }
  void reply(const StatusCallback& done, Status status)
  {
    if (done)
      executor_([done, status = std::move(status)] { done(status); });
  }
  void callCore(const std::string& method, json params, Callback<json> done, std::chrono::milliseconds timeout = 20s)
  {
    client_.call(method, std::move(params), onUi<Result<json>>([done = std::move(done)](const Result<json>& result) {
                   if (done)
                     done(result);
                 }),
                 timeout);
  }
  void log(const std::string& text, const std::string& severity = {}) { diagnostics_.console().feed("app", text, {}, severity); }

  CoreClientOptions clientOptions();
  CoreClientEvents clientEvents();
  LibraryOptions libraryOptions();
  HotkeyOptions hotkeyOptions();
  NotifierOptions notifierOptions();
  DiagnosticsOptions diagnosticsOptions();
  SystemOptions systemOptions();

  void linkChanged(const CoreLinkStatus& link);
  void coreEvent(const std::string& event, const json& params);
  void coreReady(const json& params);
  void refreshSessions();
  void refreshCapture();
  void showSubjectIcon();
  void reportHotkeys(const std::vector<HotkeyStatus>& statuses);
  void applySettings(const Settings& settings);
  void applyMachineSettings(bool byUser);
  void createDesktop();
  void everyMinute();
  void collectFacts(std::function<void(DiagnosticsFacts)> done);
  void changePriority(bool enabled, std::function<void()> finish);
  void restartApp(StatusCallback done);
  void finishShutdown(const Status& core);

  AppServicesOptions options_;
  std::shared_ptr<UiQueue> queue_;
  Executor executor_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::unique_ptr<platform::Shell> shell_ = platform::createShell();
  Worker desktopWorker_{"desktop"};
  Worker dialogWorker_{"dialogs"};
  Worker fileWorker_{"settings"};
  std::unique_ptr<platform::Popup> popup_;
  std::unique_ptr<platform::Desktop> desktop_;

  SettingsManager settings_;
  DiagnosticsManager diagnostics_;
  CoreClient client_;
  CoreManager core_{*this};
  CaptureManager capture_{*this};
  GamesManager games_{*this};
  IconService icons_;
  LibraryManager library_;
  StorageManager storage_;
  SoundManager sounds_;
  SystemManager system_;
  Notifier notifier_;
  RecordingPriority priority_;
  HotkeyManager hotkeys_;

  std::vector<Subscription> subscriptions_;
  std::string game_; // clips are filed under it
  Settings applied_; // what applySettings() saw last
  json lastSession_; // of the newest core, also after it is gone
  std::string fatal_;
  std::atomic<uintptr_t> window_{0};
  WindowState windowState_;
  bool hotkeysReported_ = false;
  bool captureRefresh_ = false;
  enum class Phase { New, Running, Stopping, Stopped } phase_ = Phase::New;
  bool restartAfterwards_ = false;
  std::vector<StatusCallback> shutdownWaiters_;
  std::thread finisher_;
};

// ------------------------------------------------------------------- core

void CoreManager::restart()
{
  app_.fatal_.clear();
  app_.client_.restart();
}

void CoreManager::call(const std::string& method, json params, Callback<json> done, std::chrono::milliseconds timeout)
{
  app_.callCore(method, std::move(params), std::move(done), timeout);
}

CoreClientOptions RealServices::clientOptions()
{
  CoreClientOptions client;
  client.paths = findCore(options_.appDir, options_.userDataDir);
  if (!options_.corePath.empty()) {
    client.paths.exe = options_.corePath;
    client.paths.bin = fromPath(toPath(options_.corePath).parent_path());
  }
  client.beforeStart = [games = client.paths.games] { seedGamesFile(games); };
  client.config = [this, games = client.paths.games] { return coreConfig(settings_.snapshot(), games); };
  if (options_.machine)
    client.priorityLaunch = [this] { return settings_.snapshot().app.recordingPriority; };
  client.registerVulkanLayer = options_.machine;
  client.extraArgs = options_.coreArgs;
  return client;
}

CoreClientEvents RealServices::clientEvents()
{
  CoreClientEvents events;
  events.status = onUi<CoreLinkStatus>([this](const CoreLinkStatus& link) { linkChanged(link); });
  events.event = onUi<std::string, json>([this](const std::string& event, const json& params) { coreEvent(event, params); });
  events.log = [this](const std::string& level, const std::string& text, const std::string& stream) {
    diagnostics_.console().feed(level, text, stream);
  };
  events.priorityFallback = onUi<std::string>([this](const std::string& reason) {
    priority_.noteFallback(reason);
    notifier_.toast(priorityFallbackMessage(reason), ToastKind::Error);
    log("Recording priority unavailable (" + reason + "); starting the capture core normally", "warn");
    core_.current.launchMode = "fallback";
  });
  return events;
}

void RealServices::linkChanged(const CoreLinkStatus& link)
{
  auto& status = core_.current;
  const bool wasReady = status.phase == CorePhase::Ready;
  status.phase = link.link == CoreLink::Connected    ? CorePhase::Ready
                 : link.link == CoreLink::Starting   ? CorePhase::Starting
                 : link.link == CoreLink::Restarting ? CorePhase::Restarting
                 : link.link == CoreLink::Failed     ? CorePhase::Failed
                                                     : CorePhase::Stopped;
  status.restarts = link.restarts;
  status.message = link.message;
  if (link.priorityLaunch)
    status.launchMode = "task";
  else if (status.launchMode != "fallback" || link.link == CoreLink::Stopped)
    status.launchMode = link.link == CoreLink::Stopped ? "none" : "normal";
  if (wasReady && status.phase != CorePhase::Ready) {
    status.elevated = false;
    core_.core = {};
    priority_.noteCoreSession(std::nullopt); // a gone core must not read as active
    hotkeys_.coreGone();
    capture_.showChange(capture_.model.disconnected());
    if (desktop_) {
      desktop_->setRecording(false);
      desktop_->setBusyReason("");
    }
    core_.stateChanged.emit(core_.core);
    games_.changed.emit();
  }
  if (link.link == CoreLink::Failed && fatal_ != link.message) {
    fatal_ = link.message;
    log("FATAL: " + fatal_, "error");
    notifier_.toast(fatal_, ToastKind::Error);
  }
  core_.statusChanged.emit(status);
}

void RealServices::coreReady(const json& params)
{
  core_.core = coreStateFromJson(params);
  auto& status = core_.current;
  status.version = core_.core.version;
  status.elevated = core_.core.perfSession && core_.core.perfSession->elevated;
  fatal_.clear();
  lastSession_ = params.contains("perf") && params["perf"].contains("session") ? params["perf"]["session"] : json();
  priority_.noteCoreSession(core_.core.perfSession);
  priority_.refresh();
  for (const auto& session : core_.core.sessions)
    if (session.primary)
      game_ = session.name;
  capture_.model.connected(core_.core, static_cast<double>(nowMs()));
  capture_.changed.emit(capture_.status());
  showSubjectIcon();
  hotkeys_.coreReady();
  core_.statusChanged.emit(status);
  games_.changed.emit();
}

void RealServices::coreEvent(const std::string& event, const json& params)
{
  const double now = static_cast<double>(nowMs());
  if (event == "perf.stats") {
    // Once per second: kept as samples, not as console lines.
    const PerfSample sample = perfSampleFromJson(params);
    core_.core.perfLatest = sample;
    diagnostics_.addSample(sample);
    capture_.showChange(capture_.model.apply(event, params, now));
    return;
  }
  diagnostics_.console().feed("event", event + " " + params.dump(-1, ' ', false, json::error_handler_t::replace));

  auto& state = core_.core;
  bool stateChanged = true;
  if (event == "ready") {
    coreReady(params);
  } else if (event == "ring.stats") {
    state.ringSecondsBuffered = util::jsonNumberOr(params, "secondsBuffered", 0);
    state.ringMbUsed = util::jsonNumberOr(params, "mbUsed", 0);
  } else if (event == "recording.state") {
    const bool active = jsonBoolOr(params, "active", false);
    const std::string path = jsonStringOr(params, "path", "");
    state.recordingActive = active;
    state.recordingPath = active ? path : "";
    if (desktop_) {
      desktop_->setRecording(active);
      desktop_->setBusyReason(active ? "Finishing your recording" : "");
    }
    if (!active && !path.empty())
      library_.importSaved({path, "recording", game_.empty() ? std::nullopt : std::optional(game_),
                            lagOf(params)},
                           "Recording saved to library", [this](const Result<ClipRecord>& clip) {
                             if (clip)
                               notifier_.toast("Recording saved to library");
                             else
                               notifier_.toast("Recording import failed: " + clip.error(), ToastKind::Error);
                           });
  } else if (event == "clip.saved") {
    const double seconds = util::jsonNumberOr(params, "requestedSec", 0);
    library_.importSaved({jsonStringOr(params, "path", ""), "clip", game_.empty() ? std::nullopt : std::optional(game_),
                          lagOf(params)},
                         savedClipNotice(seconds), [this](const Result<ClipRecord>& clip) {
                           if (!clip)
                             notifier_.toast("The clip was saved but could not be added to the library: " + clip.error(),
                                             ToastKind::Error);
                         });
    if (options_.desktop)
      sounds_.playClipSound(settings_.get().app);
  } else if (event == "game.changed") {
    const bool known = jsonBoolOr(params, "known", false);
    game_ = known ? jsonStringOr(params, "name", "") : "";
    state.foregroundKnown = known;
    state.foregroundExe = jsonStringOr(params, "exe", "");
    state.foregroundName = known ? std::optional(game_) : std::nullopt;
    state.foregroundPid = util::jsonIntOr(params, "pid", 0);
    refreshSessions();
  } else if (event == "game.session") {
    refreshSessions();
  } else if (event == "capture.subject") {
    state.captureSubjectKind = jsonStringOr(params, "kind", "none");
    const std::string name = jsonStringOr(params, "name", "");
    state.captureSubjectName = name.empty() ? std::nullopt : std::optional(name);
    refreshCapture();
  } else if (event == "capture.method") {
    refreshCapture();
  } else if (event == "hotkey.pressed") {
    hotkeys_.corePressed(jsonStringOr(params, "id", ""));
    stateChanged = false;
  } else {
    stateChanged = false;
  }
  if (event != "ready")
    capture_.showChange(capture_.model.apply(event, params, now));
  if (event == "capture.subject")
    showSubjectIcon();
  notifier_.coreEvent(event, params, now);
  if (stateChanged)
    core_.stateChanged.emit(state);
  if (const auto type = coreEventFromName(event))
    core_.event.emit({*type, params});
}

void RealServices::refreshSessions()
{
  callCore("game.sessions", json::object(), [this](const Result<json>& result) {
    if (!result)
      return;
    core_.core.sessions = gameSessionsFromJson(result.value());
    capture_.showChange(capture_.model.sessions(core_.core.sessions));
    showSubjectIcon();
    core_.stateChanged.emit(core_.core);
    games_.changed.emit();
  });
}

// Size and hook details follow a moment after the method is known.
void RealServices::refreshCapture()
{
  if (std::exchange(captureRefresh_, true))
    return;
  desktopWorker_.after(1500ms, uiTask([this] {
    captureRefresh_ = false;
    callCore("state.get", json::object(), [this](const Result<json>& result) {
      if (!result)
        return;
      const CoreState state = coreStateFromJson(result.value());
      if (!state.perfSession)
        return;
      lastSession_ = result.value()["perf"]["session"];
      core_.core.perfSession = state.perfSession;
      core_.core.sessions = state.sessions;
      capture_.model.sessions(state.sessions);
      capture_.showChange(capture_.model.session(*state.perfSession));
      showSubjectIcon();
    });
  }));
}

void RealServices::showSubjectIcon()
{
  const auto& subject = capture_.status().subject;
  if (subject.gameId.empty() || !subject.icon.empty())
    return;
  for (const auto& session : core_.core.sessions)
    if (session.gameId == subject.gameId) {
      GameIconRequest request;
      request.id = session.gameId;
      request.name = session.name;
      request.executables = {session.exe};
      if (!session.path.empty())
        request.path = session.path;
      icons_.games({request}, [this, id = session.gameId](const auto& icons) {
        if (icons && icons->contains(id))
          capture_.showChange(capture_.model.icon(id, icons->at(id)));
      });
      return;
    }
}

// ---------------------------------------------------------------- capture

void CaptureManager::saveClip(double seconds, StatusCallback done)
{
  const double now = static_cast<double>(nowMs());
  showChange(model.saveRequested(now));
  app_.callCore("clip.save", {{"durationSec", seconds}}, [this, done = std::move(done)](const Result<json>& result) {
    showChange(model.saveAnswered(result ? result.value() : json(), static_cast<double>(nowMs())));
    if (done)
      done(result ? okStatus() : Status::failure(result.error()));
  });
}

void CaptureManager::command(const char* method, StatusCallback done)
{
  app_.callCore(method, json::object(), [done = std::move(done)](const Result<json>& result) {
    if (done)
      done(result ? okStatus() : Status::failure(result.error()));
  });
}

void CaptureManager::listAudioDevices(Callback<std::vector<AudioDeviceInfo>> done)
{
  app_.callCore("audio.listDevices", json::object(),
                [done = std::move(done)](const Result<json>& result) { done(mapped(result, audioDevicesFromJson)); });
}

void CaptureManager::listVideoEncoders(Callback<std::vector<VideoEncoderInfo>> done)
{
  app_.callCore("video.listEncoders", json::object(),
                [done = std::move(done)](const Result<json>& result) { done(mapped(result, videoEncodersFromJson)); });
}

void CaptureManager::listMonitors(Callback<std::vector<MonitorInfo>> done)
{
  const auto own = [this, done] {
    app_.desktopWorker_.post([executor = app_.executor_, done] {
      std::vector<MonitorInfo> monitors;
      for (const auto& display : platform::listDisplays()) {
        MonitorInfo monitor;
        monitor.index = static_cast<int>(monitors.size());
        monitor.name = display.name.empty() ? "Display " + std::to_string(monitors.size() + 1) : display.name;
        monitor.width = display.width;
        monitor.height = display.height;
        monitor.primary = display.primary;
        monitors.push_back(std::move(monitor));
      }
      executor([done, monitors] { done(Result<std::vector<MonitorInfo>>::success(monitors)); });
    });
  };
  if (app_.core_.current.phase != CorePhase::Ready)
    return own();
  app_.callCore("capture.listMonitors", json::object(), [done, own](const Result<json>& result) {
    const auto monitors = mapped(result, monitorsFromJson);
    if (!monitors || monitors->empty())
      return own();
    done(monitors);
  }, kQuickCall);
}

void CaptureManager::listProcesses(Callback<std::vector<ProcessInfo>> done)
{
  app_.desktopWorker_.post([executor = app_.executor_, done = std::move(done)] {
    std::vector<ProcessInfo> processes;
    for (auto& program : platform::runningPrograms())
      processes.push_back({std::move(program.exe), program.pid, std::move(program.title)});
    executor([done, processes = std::move(processes)] { done(Result<std::vector<ProcessInfo>>::success(processes)); });
  });
}

void CaptureManager::setRecordingPriority(bool enabled, Callback<RecordingPriorityStatus> done)
{
  const auto finish = [this, done = std::move(done)] {
    if (done)
      done(Result<RecordingPriorityStatus>::success(priority));
  };
  if (!priority.supported)
    return app_.executor_(finish);
  if (app_.priority_.busy()) {
    if (done)
      app_.executor_([done] { done(Result<RecordingPriorityStatus>::failure(kPriorityBusy)); });
    return;
  }
  app_.changePriority(enabled, finish);
}

// Switching on registers the scheduled task first (one administrator prompt)
// and then restarts the core through it. Switching off restarts the core
// normally and then removes the task. A failed setup never leaves the setting
// on, also when only an outdated task was to be replaced.
void RealServices::changePriority(bool enabled, std::function<void()> finish)
{
  const auto refreshed = [this, finish] { priority_.refresh(finish); };
  const auto restartCore = [this](std::function<void()> then) {
    client_.restart(onUi<Status>([then = std::move(then)](const Status&) { then(); }));
  };
  if (!enabled) {
    settings_.setRecordingPriority(false);
    return restartCore([this, refreshed] { priority_.uninstall([refreshed](bool) { refreshed(); }); });
  }
  const bool viaTask = core_.current.launchMode == "task";
  const auto install = [this, viaTask, refreshed, restartCore] {
    priority_.install([this, viaTask, refreshed, restartCore](bool installed) {
      if (installed) {
        settings_.setRecordingPriority(true);
        priority_.noteMessage(std::nullopt);
      } else if (settings_.get().app.recordingPriority) {
        settings_.setRecordingPriority(false);
      }
      if (installed || viaTask)
        restartCore(refreshed);
      else
        refreshed();
    });
  };
  // Our own elevated core runs from the protected copy, which the setup cannot
  // replace while it is in use.
  if (viaTask && priority_.status().coreElevated)
    client_.shutdown(kCoreShutdown, onUi<Status>([install](const Status&) { install(); }));
  else
    install();
}

// ------------------------------------------------------------------ games

void GamesManager::change(std::vector<std::pair<std::string, json>> calls, StatusCallback done)
{
  if (calls.empty()) {
    changed.emit();
    if (done)
      done(okStatus());
    return;
  }
  auto [method, params] = calls.front();
  calls.erase(calls.begin());
  app_.callCore(method, std::move(params), [this, calls = std::move(calls), done = std::move(done)](const Result<json>& result) {
    const bool refused = result && result->is_object() && !jsonBoolOr(result.value(), "ok", true);
    if (result && !refused)
      return change(calls, done);
    changed.emit(); // an earlier step may have worked
    if (done)
      done(Status::failure(refused ? jsonStringOr(result.value(), "error", "The game could not be saved") : result.error()));
  });
}

void GamesManager::list(Callback<std::vector<GameInfo>> done)
{
  app_.callCore("game.listGames", json::object(),
                [done = std::move(done)](const Result<json>& result) { done(mapped(result, gamesFromJson)); });
}

void GamesManager::listIgnored(Callback<std::vector<std::string>> done)
{
  app_.callCore("game.listIgnored", json::object(),
                [done = std::move(done)](const Result<json>& result) { done(mapped(result, stringsFromJson)); });
}

void GamesManager::sessions(Callback<std::vector<GameSessionInfo>> done)
{
  app_.callCore("game.sessions", json::object(),
                [done = std::move(done)](const Result<json>& result) { done(mapped(result, gameSessionsFromJson)); });
}

static json gameParams(const UserGame& game)
{
  return {{"name", game.name},
          {"executables", game.executables},
          {"installPaths", game.installPaths},
          {"emulator", game.emulator}};
}

// A program the user names counts from now on, also when it was ignored.
static std::vector<std::pair<std::string, json>> saveCalls(const char* method, json params, const UserGame& game)
{
  std::vector<std::pair<std::string, json>> calls = {{method, std::move(params)}};
  for (const auto& exe : game.executables)
    calls.push_back({"game.unignoreExe", {{"exe", exe}}});
  return calls;
}

void GamesManager::add(const UserGame& game, StatusCallback done)
{
  change(saveCalls("game.addUserGame", gameParams(game), game), std::move(done));
}

void GamesManager::update(const std::string& id, const UserGame& game, StatusCallback done)
{
  json params = gameParams(game);
  params["id"] = id;
  change(saveCalls("game.updateUserGame", std::move(params), game), std::move(done));
}

// Its programs are ignored from now on, or detection would find them again.
void GamesManager::remove(const GameInfo& game, StatusCallback done)
{
  std::vector<std::pair<std::string, json>> calls;
  for (const auto& exe : game.executables)
    calls.push_back({"game.ignoreExe", {{"exe", exe}}});
  calls.push_back({game.source == "user" ? "game.removeUserGame" : "game.removeDiscovered", {{"id", game.id}}});
  change(std::move(calls), std::move(done));
}

void GamesManager::ignoreExe(const std::string& exe, StatusCallback done)
{
  change({{"game.ignoreExe", {{"exe", exe}}}}, std::move(done));
}

void GamesManager::unignoreExe(const std::string& exe, StatusCallback done)
{
  change({{"game.unignoreExe", {{"exe", exe}}}}, std::move(done));
}

void GamesManager::explain(const std::string& exe, Callback<DetectionExplain> done)
{
  app_.callCore("game.detectExplain", {{"exe", exe}},
                [done = std::move(done)](const Result<json>& result) { done(mapped(result, detectionFromJson)); });
}

void GamesManager::icons(std::vector<GameIconRequest> games, Callback<std::map<std::string, std::string>> done)
{
  app_.icons_.games(std::move(games), std::move(done));
}

void GamesManager::appIcons(std::vector<std::string> executables, Callback<std::map<std::string, std::string>> done)
{
  app_.icons_.programs(std::move(executables), std::move(done));
}

// ----------------------------------------------------------------- wiring

LibraryOptions RealServices::libraryOptions()
{
  LibraryOptions library;
  library.userDataDir = options_.userDataDir;
  library.executor = executor_;
  library.media = options_.media.get();
  library.shell = shell_.get();
  library.desktopWorker = &desktopWorker_;
  library.settings = [this]() -> const Settings& { return settings_.get(); };
  library.contentChanged = [this] { storage_.check(); };
  library.log = [this](const std::string& severity, const std::string& text) { log(text, severity); };
  return library;
}

HotkeyOptions RealServices::hotkeyOptions()
{
  HotkeyOptions hotkeys;
  hotkeys.executor = executor_;
  hotkeys.linux = !kWindows;
  hotkeys.bind = [this](json params, Callback<json> reply) { client_.call("hotkeys.bind", std::move(params), std::move(reply)); };
  hotkeys.trigger = [this](const HotkeyEntry& hotkey) {
    if (hotkey.action == "save_clip") {
      // The settings page leaves 0 behind when its field is emptied.
      const double seconds = hotkey.durationSec.value_or(0) > 0 ? *hotkey.durationSec : 60;
      capture_.saveClip(seconds, [this](const Status& status) {
        if (!status)
          notifier_.toast("Save clip failed: " + status.error(), ToastKind::Error);
      });
    } else if (hotkey.action == "toggle_record") {
      capture_.toggleRecording([this, stopping = capture_.status().recording](const Status& status) {
        if (!status)
          notifier_.toast(std::string("Recording ") + (stopping ? "stop" : "start") + " failed: " + status.error(),
                          ToastKind::Error);
      });
    }
  };
  hotkeys.coverageChanged = [this](bool covered) { capture_.showChange(capture_.model.hotkeysReachElevated(covered)); };
  if (options_.createHook)
    hotkeys.createHook = options_.createHook;
  else if (!options_.desktop)
    hotkeys.createHook = [](auto) { return nullptr; };
  return hotkeys;
}

NotifierOptions RealServices::notifierOptions()
{
  NotifierOptions notifier;
  notifier.settings = [this]() -> const Settings& { return settings_.get(); };
  notifier.popup = [this](const platform::PopupMessage& message) {
    if (options_.popup)
      options_.popup(message);
    else if (popup_)
      popup_->show(message);
    else if (desktop_)
      desktop_->notify("Shard", message.text); // no popup window on this desktop
  };
  notifier.system = [this](const std::string& text) {
    if (desktop_)
      desktop_->notify("Shard", text);
  };
  notifier.toast = [this](const Toast& toast) { system_.toast.emit(toast); };
  notifier.warn = [this](const std::string& text) { log(text, "warn"); };
  notifier.after = [this](std::chrono::milliseconds delay, Task task) {
    desktopWorker_.after(delay, uiTask(std::move(task)));
  };
  notifier.hotkeysReachElevated = [this] { return hotkeys_.reachesElevated(); };
  notifier.elevationMatters = kWindows;
  return notifier;
}

DiagnosticsOptions RealServices::diagnosticsOptions()
{
  DiagnosticsOptions diagnostics;
  diagnostics.userDataDir = options_.userDataDir;
  diagnostics.executor = executor_;
  diagnostics.shell = shell_.get();
  diagnostics.dialogs = &dialogWorker_;
  diagnostics.facts = [this](auto done) { collectFacts(std::move(done)); };
  diagnostics.clips = [this]() -> const std::vector<ClipRecord>& { return library_.clips(); };
  diagnostics.version = options_.version;
  return diagnostics;
}

SystemOptions RealServices::systemOptions()
{
  SystemOptions system;
  system.version = options_.version;
  system.executor = executor_;
  system.desktop = &desktopWorker_;
  system.shell = shell_.get();
  system.windowChanged = [this](void* window) { window_ = reinterpret_cast<uintptr_t>(window); };
  system.windowStateChanged = [this](const WindowState& state) {
    windowState_ = state;
    notifier_.setWindow(state);
    if (!state.focused)
      hotkeys_.cancelCapture(); // the keys belong to another window now
  };
  system.popupStyle = [this](const platform::PopupStyle& style) {
    if (popup_)
      popup_->setStyle(style);
  };
  system.restart = [this](StatusCallback done) { restartApp(std::move(done)); };
  system.hasTray = [this] { return desktop_ && desktop_->hasTray(); };
  return system;
}

RealServices::RealServices(AppServicesOptions options)
    : options_(std::move(options)), queue_(std::make_shared<UiQueue>(options_.executor)),
      executor_(UiQueue::executor(queue_)),
      settings_({options_.userDataDir, executor_, &fileWorker_, &dialogWorker_, shell_.get()}),
      diagnostics_(diagnosticsOptions()), client_(clientOptions(), clientEvents()),
      icons_({options_.userDataDir, executor_, [this](const std::string& text) { log(text, "debug"); }}),
      library_(libraryOptions()),
      storage_({options_.userDataDir, executor_, &library_, [this] { return settings_.snapshot().storage; },
                [this](int count) {
                  notifier_.toast("Cleaned up " + std::to_string(count) + (count == 1 ? " old clip" : " old clips"));
                },
                [this](const std::string& text) { log(text, "warn"); }, &desktopWorker_}),
      sounds_({executor_, joinPath(joinPath(options_.assetsDir, "sounds"), "Clip Sound.wav"),
               options_.desktop ? platform::createAudioOutput() : std::make_unique<SilentOutput>(), decodeSound,
               [this](const std::string& text) { log(text, "warn"); }}),
      system_(systemOptions()), notifier_(notifierOptions()),
      priority_({client_.paths(), executor_, [this] { return settings_.get().app.recordingPriority; },
                 [this] { return window_ ? std::to_string(window_.load()) : std::string(); }, kWindows && options_.machine}),
      hotkeys_(hotkeyOptions()), applied_(settings_.get())
{
  capture_.model.setElevationMatters(kWindows);
  capture_.model.configure(settings_.get());
  capture_.priority = priority_.status();
  subscriptions_.push_back(settings_.changed.subscribe([this](const Settings& settings) { applySettings(settings); }));
  subscriptions_.push_back(priority_.changed.subscribe([this](const RecordingPriorityStatus& status) {
    capture_.priority = status;
    capture_.recordingPriorityChanged.emit(status);
  }));
  subscriptions_.push_back(
      hotkeys_.changed.subscribe([this](const std::vector<HotkeyStatus>& statuses) { reportHotkeys(statuses); }));
}

void RealServices::start()
{
  if (phase_ != Phase::New)
    return;
  phase_ = Phase::Running;
  if (options_.desktop) {
    popup_ = platform::createPopup({joinPath(joinPath(options_.assetsDir, "fonts"), "Inter.ttf")});
    createDesktop();
    sounds_.prepare(settings_.get().app);
  }
  hotkeys_.apply(settings_.get().hotkeys);
  applyMachineSettings(false);
  library_.start();
  storage_.start();
  client_.start();
  everyMinute();
}

void RealServices::everyMinute()
{
  desktopWorker_.after(60s, [this, tick = uiTask([this] {
                               capture_.showChange(capture_.model.tick(static_cast<double>(nowMs())));
                             })] {
    tick();
    everyMinute();
  });
}

void RealServices::createDesktop()
{
  platform::DesktopOptions desktop;
  desktop.icon = joinPath(joinPath(options_.assetsDir, "app-icons"), kWindows ? "icon.ico" : "icon-256.png");
  desktop.tooltip = "Shard";
  desktop.open = uiTask([this] { system_.showWindow.emit(); });
  desktop.withoutTray = uiTask([this] { system_.withoutTray.emit(); });
  desktop.quit = uiTask([this] { system_.quitRequested.emit(); });
  desktop.resumed = uiTask([this] { hotkeys_.systemResumed(); });
  desktop.toggleRecording = uiTask([this] {
    capture_.toggleRecording([this](const Status& status) {
      if (!status)
        notifier_.toast("Recording toggle failed: " + status.error(), ToastKind::Error);
    });
  });
  desktop.sessionEnding = [this] {
    // Blocks the desktop's thread while the UI thread does the work.
    const auto finished = std::make_shared<std::promise<void>>();
    auto waiting = finished->get_future();
    executor_([this, weak = std::weak_ptr<int>(alive_), finished] {
      if (!weak.lock())
        return finished->set_value();
      system_.sessionEnding.emit(true);
      shutdown([finished](const Status&) { finished->set_value(); });
    });
    waiting.wait_for(4500ms);
  };
  desktop_ = platform::createDesktop(std::move(desktop));
}

void RealServices::applySettings(const Settings& settings)
{
  hotkeys_.apply(settings.hotkeys);
  applyMachineSettings(settings.app.startWithWindows && !applied_.app.startWithWindows);
  client_.applyConfig();
  storage_.check();
  if (options_.desktop && (settings.app.clipSoundPath != applied_.app.clipSoundPath || !applied_.app.clipSound))
    sounds_.prepare(settings.app);
  applied_ = settings;
  capture_.showChange(capture_.model.configure(settings));
}

void RealServices::applyMachineSettings(bool byUser)
{
  if (!options_.machine)
    return;
  desktopWorker_.post([this, app = settings_.get().app, byUser] {
    try {
      // Same name as earlier versions, so an existing entry is replaced.
      platform::setAutostart({platform::executablePath(), {"--minimized"}, {}}, app.startWithWindows, byUser);
      platform::setVkcaptureEnvironment(app.vkcaptureAllGames);
    } catch (const std::exception& e) {
      log(std::string("The system's start settings could not be changed: ") + sanitizeUtf8(e.what()), "warn");
    }
  });
}

void RealServices::reportHotkeys(const std::vector<HotkeyStatus>& statuses)
{
  std::string summary;
  for (const auto& status : statuses) {
    if (status.accelerator.empty())
      continue;
    summary += (summary.empty() ? "" : ", ") + status.accelerator + (status.ok ? " ok" : " failed");
    if (!status.ok) {
      const std::string text = "Hotkey " + status.accelerator + " does not work: " + status.error;
      notifier_.toast(text, ToastKind::Error);
      log(text, "warn");
    }
  }
  log("Hotkeys (" + hotkeys_.backend() + "): " + (summary.empty() ? "none" : summary), "info");
}

void RealServices::collectFacts(std::function<void(DiagnosticsFacts)> done)
{
  const auto finish = [this, done = std::move(done)](json state) {
    priority_.refresh([this, done, state = std::move(state)] {
      DiagnosticsFacts facts;
      facts.appVersion = options_.version;
      facts.packaged = options_.machine;
      facts.settings = settings_.get();
      facts.priority = priority_.status();
      facts.launchMode = core_.current.launchMode;
      facts.coreState = state;
      facts.lastSession = lastSession_;
      facts.fatal = fatal_;
      if (!diagnostics_.perfTimeline().empty())
        facts.latestSample = diagnostics_.perfTimeline().back();
      done(std::move(facts));
    });
  };
  if (core_.current.phase != CorePhase::Ready)
    return finish(nullptr);
  callCore("state.get", json::object(), [this, finish](const Result<json>& result) {
    if (result) {
      const CoreState state = coreStateFromJson(result.value());
      if (state.perfSession)
        priority_.noteCoreSession(state.perfSession);
    }
    finish(result ? result.value() : json());
  }, kQuickCall);
}

// -------------------------------------------------------------------- end

void RealServices::restartApp(StatusCallback done)
{
  if (capture_.status().recording)
    return reply(done, Status::failure("Stop your recording before restarting."));
  if (!options_.relaunch)
    return reply(done, Status::failure("Shard cannot restart itself here. Close it and start it again."));
  restartAfterwards_ = true;
  reply(done, okStatus());
  system_.quitRequested.emit();
}

void RealServices::shutdown(StatusCallback done)
{
  if (phase_ == Phase::Stopped)
    return reply(done, okStatus());
  if (done)
    shutdownWaiters_.push_back(std::move(done));
  if (phase_ == Phase::Stopping)
    return;
  phase_ = Phase::Stopping;
  log("Shutting down", "info");
  // Nothing new from here on. The core still finishes a recording, and the
  // library takes it in.
  hotkeys_.stop();
  storage_.stop();
  shell_->cancelPick();
  library_.beginStop();
  client_.shutdown(kCoreShutdown, onUi<Status>([this](const Status& status) {
    // Off the UI thread: the last imports report through it.
    finisher_ = std::thread([this, status] {
      platform::setThreadName("shutdown");
      library_.finishStop();
      fileWorker_.stop(); // settings that were saved last
      executor_([this, status] { finishShutdown(status); });
    });
  }));
}

void RealServices::finishShutdown(const Status& core)
{
  finisher_.join();
  phase_ = Phase::Stopped;
  if (!core)
    log("The capture core did not confirm its end: " + core.error(), "error");
  diagnostics_.flush();
  // Gone when this returns, after the callers have heard: at the end of the
  // session the desktop's own thread is one of them.
  const auto desktop = std::move(desktop_);
  const auto popup = std::move(popup_);
  if (std::exchange(restartAfterwards_, false))
    options_.relaunch();
  for (const auto& waiter : std::exchange(shutdownWaiters_, {}))
    waiter(core);
}

void RealServices::finish()
{
  if (phase_ == Phase::New || phase_ == Phase::Stopped)
    return;
  shutdown({});
  queue_->pump([this] { return phase_ == Phase::Stopped; }, kCoreShutdown + 45s);
}

RealServices::~RealServices()
{
  finish();
  if (finisher_.joinable())
    finisher_.join();
  alive_.reset(); // from here on, late results go nowhere
  desktop_.reset();
  desktopWorker_.stop();
  dialogWorker_.stop();
}

} // namespace

UserDataChoice chooseUserData(const std::string& appDir)
{
  // .../build/<preset>/ui/shard.exe
  const auto build = toPath(appDir).parent_path();
  std::error_code ec;
  if (std::filesystem::exists(build / "CMakeCache.txt", ec))
    return {fromPath(build / "user-data"), true};
  return {util::userDataDir(), false};
}

void finishAppServices(AppServices& services)
{
  if (auto* real = dynamic_cast<RealServices*>(&services))
    real->finish();
}

std::string appVersion()
{
  return SHARD_APP_VERSION;
}

std::unique_ptr<AppServices> createAppServices(AppServicesOptions options)
{
  std::error_code ec;
  std::filesystem::create_directories(toPath(options.userDataDir), ec);
  if (!options.media)
    options.media = createMediaAccess();
  return std::make_unique<RealServices>(std::move(options));
}

} // namespace shard::ui::services
