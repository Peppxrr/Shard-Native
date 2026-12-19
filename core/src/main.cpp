// Shard core: headless capture/encode/replay service.
//
// Announces "PORT <n>" on stdout as its first normal stdout line and serves the
// JSON-RPC WebSocket on 127.0.0.1.
#include "app.h"
#include "audio/audio_engine.h"
#include "capture/capture_targets.h"
#include "capture/sources.h"
#include "config.h"
#include "encode/encode_hub.h"
#include "encode/encoders.h"
#include "game_system.h"
#include "jsonrpc.h"
#include "log.h"
#include "perf_monitor.h"
#include "platform/global_shortcuts.h"
#include "platform/platform.h"
#include "platform/window_system.h"
#include "record/recorder.h"
#include "replay/replay_ring.h"
#include "server.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace shard {

namespace fs = std::filesystem;

using namespace std::chrono;

namespace {

struct LogSession {
  LogSession() { logStart(); }
  ~LogSession() { logStop(); }
};

struct CliOptions {
  std::string configDir;
  std::string coreBinDir;
  int port = 0;
  bool selftest = false;
  std::string selftestOut;
  std::string gamesPath;
  // "task" when the Recording priority scheduled task launched this core.
  std::string launchMode = "normal";
  bool registerVulkanLayer = false;
  bool unregisterVulkanLayer = false;
  bool userGamesOnly = false;
};

CliOptions parseArgs(int argc, char** argv)
{
  CliOptions o;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        logFormat("missing value for %s", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--config-dir")
      o.configDir = need("--config-dir");
    else if (a == "--core-bin")
      o.coreBinDir = need("--core-bin");
    else if (a == "--port")
      o.port = std::atoi(need("--port").c_str());
    else if (a == "--games")
      o.gamesPath = need("--games");
    else if (a == "--selftest")
      o.selftest = true;
    else if (a == "--out")
      o.selftestOut = need("--out");
    else if (a == "--launch-mode")
      o.launchMode = need("--launch-mode") == "task" ? "task" : "normal";
    else if (a == "--register-vulkan-layer")
      o.registerVulkanLayer = true;
    else if (a == "--unregister-vulkan-layer")
      o.unregisterVulkanLayer = true;
    else if (a == "--user-games-only")
      o.userGamesOnly = true;
    else if (a == "--help" || a == "-h") {
      std::printf(
          "shardcore [--config-dir <dir>] [--core-bin <dir>] [--port <n>] [--games <games.json>] [--selftest --out "
          "<dir>] [--register-vulkan-layer | --unregister-vulkan-layer] [--user-games-only]\n");
      std::exit(0);
    }
  }
  return o;
}

struct SelftestState {
  std::mutex mutex;
  std::condition_variable done;
  std::string path;
  double actualSec = 0;
};

void selftestSink(void* context, const char* type, const nlohmann::json& params)
{
  auto* state = static_cast<SelftestState*>(context);
  if (std::strcmp(type, "clip.saved") == 0) {
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->path = params.value("path", std::string());
      state->actualSec = params.value("actualSec", 0.0);
    }
    state->done.notify_all();
  } else if (std::strcmp(type, "error") == 0) {
    logFormat("selftest: error %s: %s", params.value("code", std::string()).c_str(),
              params.value("message", std::string()).c_str());
  }
}

// Capture the primary display for ten seconds and save the last three.
int runSelftest(const CliOptions& options, Config& config, Events& events, SourceManager& sources, ReplayRing& ring,
                PerfMonitor& perf)
{
  SelftestState state;
  events.sinkCtx = &state;
  events.sink = selftestSink;
  config.capture.mode = "screen";
  config.capture.monitor = 0;
  if (!options.selftestOut.empty()) {
    fs::create_directories(options.selftestOut);
    config.clipsDir = options.selftestOut;
  }

  sources.applyVideoSource();
  sources.applyAudioSources();
  sources.startWatchdog();
  perf.start();
  nlohmann::json result;
  if (!ring.start()) {
    result = {{"ok", false}, {"reason", "ring start failed"}};
  } else {
    logLine("selftest: warming ring 10 s...");
    std::this_thread::sleep_for(seconds(10));
    ring.save(3);
    std::unique_lock<std::mutex> lock(state.mutex);
    if (state.done.wait_for(lock, seconds(30), [&] { return !state.path.empty(); }))
      result = {{"ok", true}, {"path", state.path}, {"durationSec", state.actualSec}};
    else
      result = {{"ok", false}, {"reason", "no clip.saved within timeout"}};
  }
  std::printf("SELFTEST %s\n", result.dump().c_str());
  std::fflush(stdout);

  perf.stop();
  // The watchdog's capture-activity callback uses the ring.
  sources.stopWatchdog();
  ring.stop();
  sources.releaseAll();
  events.sink = nullptr;
  return result["ok"].get<bool>() ? 0 : 1;
}

std::string executableDir(const std::string& argv0)
{
  fs::path p = fs::absolute(argv0);
  return p.parent_path().string();
}

} // namespace

int main(int argc, char** argv)
{
  // Before logging: Windows DPI awareness (WGC) and elevated DLL search
  // hardening; Linux parent-death and termination signals.
  platform::initCoreProcess();
  // Asynchronous diagnostic log: callers only enqueue, so a slow stderr
  // reader can never stall the core. stdout carries only the PORT handshake.
  LogSession logSession;
  CliOptions opt = parseArgs(argc, argv);
  if (opt.coreBinDir.empty())
    opt.coreBinDir = executableDir(argv[0]);
  if (opt.unregisterVulkanLayer) {
    capture::unregisterVulkanLayer(capture::hookPayloadDir(opt.coreBinDir));
    return 0;
  }
  if (opt.configDir.empty()) {
    logLine("shardcore: --config-dir is required");
    return 2;
  }

  Config config = Config::load(opt.configDir, opt.coreBinDir);
  config.port = opt.port;
  if (!opt.gamesPath.empty())
    config.game.gamesPath = opt.gamesPath;
  config.game.userGamesOnly = opt.userGamesOnly;

  Events events;
  App app(config, events);
  if (!app.init()) {
    logFormat("shardcore: %s", app.lastError().c_str());
    return 2;
  }
  // Per-user registration that lets Game Capture see Vulkan games. The app asks
  // for it; tests and bare runs of the core leave the registry alone.
  if (opt.registerVulkanLayer) {
    std::string error;
    if (!capture::registerVulkanLayer(capture::hookPayloadDir(opt.coreBinDir), error))
      logFormat("[startup][warn] vulkan_layer=unavailable error=\"%s\"", error.c_str());
  }
  capture::setStateDirectory(opt.configDir);
  platform::startWindowSystem();
  struct WindowSystemGuard {
    ~WindowSystemGuard() { platform::stopWindowSystem(); }
  } windowSystemGuard;

  EncoderManager encoders(config, &app);
  const std::string preferredEncoder = encoders.resolveVideoEncoderId(config.video.encoder);
  logFormat("[startup][info] capture_mode=%s encoder_requested=%s encoder_preferred=%s video_preset=%s"
            " fps=%d bitrate_kbps=%d replay_max_seconds=%d replay_max_mb=%d launch=%s",
            config.capture.mode.c_str(), config.video.encoder.c_str(), preferredEncoder.c_str(),
            config.video.preset.c_str(), config.video.fps, encoders.effectiveBitrateKbps(),
            config.replay.maxSeconds, config.replay.maxMb, opt.launchMode.c_str());
  const auto audioEngine = audio::AudioEngine::create();
  SourceManager sources(app, config, events, *audioEngine);
  EncodeHub hub(app, *audioEngine, config, encoders);
  ReplayRing ring(hub, config, events);
  Recorder recorder(hub, config, events);
  GameSystem games(config, events, sources, recorder);
  // Declared after its users so it is destroyed before them on early returns.
  PerfMonitor perf(app, config, events, sources, hub);
  perf.setOutputs([&ring] { return ring.active(); }, [&recorder] { return recorder.active(); });
  perf.setLaunchMode(opt.launchMode);
  ring.setLagSource(&perf);
  recorder.setLagSource(&perf);

  // Buffer only while something is being captured; the watchdog's activity
  // signal drives the ring's start/stop lifecycle using the configured grace.
  sources.setCaptureActivityCb([&ring](bool active) { ring.setCaptureActive(active); });

  if (opt.selftest)
    return runSelftest(opt, config, events, sources, ring, perf);

  sources.applyVideoSource();
  sources.applyAudioSources();
  perf.start();

  // Game-only startup has no subject until a game is detected.
  if (sources.subject().kind != CaptureSubject::Kind::None && !ring.start()) {
    logLine("shardcore: replay ring failed to start");
    return 3;
  }
  sources.startWatchdog();

  Rpc rpc(app, config, events, sources, encoders, hub, ring, recorder, games, perf);
  Server server(config, rpc);

  // Route core events to all connected RPC clients. A single process-wide
  // server pointer suffices (one core process, one server).
  static Server* g_server = nullptr;
  events.sink = [](void*, const char* type, const nlohmann::json& params) {
    if (g_server)
      g_server->broadcast(type, params);
  };
  g_server = &server;

  // Desktop global shortcuts (Linux KDE; Windows: elevated core only); bound
  // by the app via hotkeys.bind.
  platform::startGlobalShortcuts([&events](const std::string& id) { events.emit("hotkey.pressed", {{"id", id}}); });
  struct GlobalShortcutsGuard {
    ~GlobalShortcutsGuard() { platform::stopGlobalShortcuts(); }
  } globalShortcutsGuard;

  if (!server.start()) {
    logLine("shardcore: failed to start RPC server");
    sources.stopWatchdog();
    return 4;
  }

  // ring.stats throttled to 1/s.
  std::atomic<bool> statsRun{true};
  std::thread statsThread([&] {
    while (statsRun.load()) {
      std::this_thread::sleep_for(seconds(1));
      int secs = 0;
      double mb = 0;
      ring.getStats(secs, mb);
      events.emit("ring.stats", {{"secondsBuffered", secs}, {"mbUsed", mb}});
    }
  });

  games.start();

  // Run until the app (or the OS) asks for shutdown.
  while (!rpc.shutdownRequested() && !platform::terminationRequested()) {
    rpc.updateCaptureGeometry();
    std::this_thread::sleep_for(milliseconds(100));
  }

  // Ordered shutdown.
  logLine("shardcore: shutdown requested");
  games.stop();
  platform::stopWindowSystem();
  platform::stopGlobalShortcuts();
  statsRun.store(false);
  statsThread.join();
  recorder.prepareVideoReset();
  perf.stop();
  // Stop the watchdog before the ring so its capture-activity callback can
  // never touch the ring during teardown.
  sources.stopWatchdog();
  ring.stop();
  sources.releaseAll();
  // Last, because the app takes a recording or clip into its library from the
  // event that says it is finished. Nothing emits after this.
  server.stop();
  g_server = nullptr;
  events.sink = nullptr;
  app.shutdown();
  return 0;
}

} // namespace shard

int main(int argc, char** argv)
{
  // Platform-only modes that replace the core (Windows: Recording priority
  // helpers and the process-tree supervisor parent).
  if (const auto code = shard::platform::runPreCoreEntry(argc, argv))
    return *code;
  return shard::main(argc, argv);
}
