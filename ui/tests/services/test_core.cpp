// Core process lifecycle and RPC against a scripted core, then the real one.
#include "tests.h"

#include "fakes.h"

#include "services/core_client.h"
#include "services/recording_priority.h"
#include "services/text.h"
#include "services/wire_format.h"

#include <atomic>
#include <cstdlib>
#include <filesystem>

using namespace shard::ui::services;
using namespace std::chrono_literals;
using nlohmann::json;

namespace {

void setEnvironment(const char* name, const std::string& value)
{
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

void testLineDecoder()
{
  std::vector<std::string> lines;
  LineDecoder decoder([&](const std::string& line) { lines.push_back(line); });
  const std::string emoji = "\xf0\x9f\x8e\xae";
  decoder.push("first\r");
  decoder.push("\nemoji " + emoji.substr(0, 2));
  decoder.push(emoji.substr(2) + "\n\nfinal ");
  decoder.push("partial");
  CHECK_EQ(lines.size(), size_t{3});
  decoder.finish();
  decoder.finish();
  CHECK((lines == std::vector<std::string>{"first", "emoji " + emoji, "", "final partial"}));
}

void testWireFormat()
{
  const auto settings = shard::contract::defaultSettings();
  const auto config = coreConfig(settings, "games.json");
  CHECK_EQ(config["game"]["gamesPath"], json("games.json"));
  CHECK(!config["storage"].contains("autoCleanup")); // cleanup belongs to the app
  CHECK(!config.contains("hotkeys"));

  shard::contract::CoreState state;
  state.version = "1.2.3";
  state.ringActive = true;
  state.ringSecondsBuffered = 12.5;
  state.captureSubjectKind = "game";
  state.captureSubjectName = "Ä Game";
  shard::contract::GameSessionInfo session;
  session.gameId = "g";
  session.pids = {1, 2};
  session.elevated = true;
  state.sessions = {session};
  const auto back = coreStateFromJson(toJson(state));
  CHECK_EQ(back.version, state.version);
  CHECK_EQ(back.ringSecondsBuffered, 12.5);
  CHECK_EQ(back.captureSubjectName.value_or(""), std::string("Ä Game"));
  CHECK_EQ(back.sessions.size(), size_t{1});
  CHECK(back.sessions.size() == 1 && back.sessions[0].elevated == true && back.sessions[0].pids.size() == 2);
  CHECK(!back.perfSession);
  // Junk must not throw.
  coreStateFromJson(json::array({1, 2}));
  CHECK(gamesFromJson({{"not", "an array"}}).empty());
  CHECK_EQ(monitorsFromJson(json::parse(R"([{"width":-5,"name":4}, 7])")).size(), size_t{1});
  const auto bound = hotkeyBindResultFromJson(
      json::parse(R"({"supported":true,"results":[{"id":"a","ok":false,"error":"taken"}]})"));
  CHECK(bound.supported && bound.results.size() == 1 && bound.results[0].error == "taken");
}

// A client of the scripted core with everything it reports.
struct Session {
  explicit Session(const std::string& mode, const std::function<void(CoreClientOptions&)>& adjust = {})
  {
    setEnvironment("SHARD_TEST_CORE", mode);
    runs = fromPath(temp.path / "runs.txt");
    setEnvironment("SHARD_TEST_CORE_RUNS", runs);
    CoreClientOptions options;
    options.paths.exe = servicestest::testExecutable();
    options.paths.bin = fromPath(toPath(options.paths.exe).parent_path());
    options.paths.configDir = fromPath(temp.path / "core");
    options.paths.games = fromPath(temp.path / "games.json");
    options.config = [this] {
      ++configs;
      return json{{"marker", configs.load()}};
    };
    options.restartDelay = 20ms;
    options.reconnectDelay = 20ms;
    options.gracefulExit = 300ms;
    options.forcedExit = 3000ms;
    if (adjust)
      adjust(options);
    CoreClientEvents events;
    events.status = [this](const CoreLinkStatus& next) { loop.executor()([this, next] { status = next; }); };
    events.event = [this](const std::string& method, const json& params) {
      loop.executor()([this, method, params] { received.emplace_back(method, params); });
    };
    events.log = [this](const std::string& level, const std::string& text, const std::string& stream) {
      loop.executor()([this, line = level + "|" + stream + "|" + text] { log.push_back(line); });
    };
    events.priorityFallback = [this](const std::string& reason) {
      loop.executor()([this, reason] { fallback = reason; });
    };
    client = std::make_unique<CoreClient>(std::move(options), std::move(events));
  }

  bool reached(CoreLink link)
  {
    return loop.until([&] { return status.link == link; });
  }
  Result<json> call(const std::string& method, std::chrono::milliseconds timeout = 5000ms)
  {
    std::optional<Result<json>> result;
    client->call(method, {}, [&](Result<json> reply) { loop.executor()([&, reply] { result = reply; }); }, timeout);
    loop.until([&] { return result.has_value(); });
    return result.value_or(Result<json>::failure("no reply"));
  }
  Status shutdown(std::chrono::milliseconds rpcTimeout = 5000ms)
  {
    std::optional<Status> result;
    client->shutdown(rpcTimeout, [&](const Status& done) { loop.executor()([&, done] { result = done; }); });
    loop.until([&] { return result.has_value(); }, 20s);
    return result.value_or(Status::failure("no reply"));
  }
  bool logged(const std::string& part) const
  {
    for (const auto& line : log)
      if (line.find(part) != std::string::npos)
        return true;
    return false;
  }
  std::string launches() const { return readTextFile(runs).value_or(""); }

  shardtest::TempDir temp;
  std::string runs;
  servicestest::TestLoop loop;
  std::atomic<int> configs{0};
  CoreLinkStatus status;
  std::vector<std::pair<std::string, json>> received;
  std::vector<std::string> log;
  std::string fallback;
  std::unique_ptr<CoreClient> client;
};

void testConnection()
{
  Session s("normal");
  CHECK_EQ(s.call("ping").error(), std::string("core not connected"));
  s.client->start();
  s.client->start(); // a second start does nothing
  CHECK(s.reached(CoreLink::Connected));
  CHECK(s.call("ping").ok());
  CHECK_EQ(s.configs.load(), 1);
  CHECK(s.loop.until([&] { return !s.received.empty(); }));
  CHECK(!s.received.empty() && s.received[0].first == "ready" && s.received[0].second["version"] == "9.9.9");
  CHECK_EQ(s.call("nonsense").error(), std::string("-32601: Method not found: nonsense"));
  CHECK_EQ(s.call("silent", 50ms).error(), std::string("RPC timeout: silent"));
  CHECK(s.logged("core|stdout|PORT "));
  CHECK(s.loop.until([&] { return s.logged("core|stderr|[core] started \xc3\xa4"); }));
  CHECK(s.logged("rpc||RPC timeout: silent"));

  // The socket drops but the core lives: reconnect without a new process.
  CHECK_EQ(s.call("drop").error(), std::string("core not connected"));
  CHECK(s.reached(CoreLink::Connected) && s.loop.until([&] { return s.configs == 2; }));
  CHECK_EQ(s.launches(), std::string("N"));

  // The core dies: the caller hears at once and a new one is started.
  CHECK(!s.call("die").ok());
  CHECK(s.loop.until([&] { return s.configs == 3 && s.status.link == CoreLink::Connected; }));
  CHECK_EQ(s.launches(), std::string("NN"));
  CHECK_EQ(s.status.restarts, 0);

  bool restarted = false;
  s.client->restart([&](const Status& result) { restarted = result.ok(); });
  CHECK(s.loop.until([&] { return s.configs == 4 && s.status.link == CoreLink::Connected; }));
  CHECK(restarted);
  CHECK(s.shutdown().ok());
  CHECK(s.status.link == CoreLink::Stopped);
  CHECK_EQ(s.client->pid(), 0u);
  CHECK(s.shutdown().ok()); // nothing left to stop
}

void testCrashes()
{
  Session s("crash");
  s.client->start();
  CHECK(s.reached(CoreLink::Failed));
  CHECK_EQ(s.launches(), std::string("NNNNNN")); // the first start and five more
  CHECK_EQ(s.status.message, std::string("Core crashed 5 times. Restart the app."));
  CHECK(s.logged("core|stderr|last words")); // no newline at the end

  // "Try again" after the cause is gone.
  setEnvironment("SHARD_TEST_CORE", "normal");
  s.client->restart();
  CHECK(s.reached(CoreLink::Connected));
  CHECK_EQ(s.status.restarts, 0);
  CHECK(s.shutdown().ok());

  Session missing("normal", [](CoreClientOptions& options) {
    options.paths.exe += ".missing";
    options.maxRestarts = 1;
  });
  missing.client->start();
  CHECK(missing.reached(CoreLink::Failed));
  CHECK(missing.logged("Core process error: "));
}

void testPriorityLaunch()
{
  Session s("priority-unusable", [](CoreClientOptions& options) { options.priorityLaunch = [] { return true; }; });
  s.client->start();
  CHECK(s.reached(CoreLink::Connected));
#ifdef _WIN32
  CHECK_EQ(s.launches(), std::string("PN"));
  CHECK_EQ(s.fallback, std::string("not_installed"));
  CHECK_EQ(s.status.restarts, 0);
  // Only an explicit restart tries the elevated task again.
  CHECK(!s.call("die").ok());
  CHECK(s.loop.until([&] { return s.configs == 2 && s.status.link == CoreLink::Connected; }));
  CHECK_EQ(s.launches(), std::string("PNN"));
  s.client->restart();
  CHECK(s.loop.until([&] { return s.configs == 3 && s.status.link == CoreLink::Connected; }));
  CHECK_EQ(s.launches(), std::string("PNNPN"));
#endif
  CHECK(s.shutdown().ok());
}

void testForcedShutdown()
{
  {
    Session s("stubborn"); // never answers, not supervised: killed
    s.client->start();
    CHECK(s.reached(CoreLink::Connected));
    CHECK(s.shutdown(50ms).ok());
  }
  {
    Session s("supervised"); // asked through the pipe, never killed
    s.client->start();
    CHECK(s.reached(CoreLink::Connected));
    CHECK(s.shutdown(50ms).ok());
  }
#ifdef _WIN32
  {
    Session s("unconfirmed");
    s.client->start();
    CHECK(s.reached(CoreLink::Connected));
    const auto result = s.shutdown(50ms);
    CHECK(!result.ok());
    CHECK(result.error().find("could not confirm bundled helper exit") != std::string::npos);
    CHECK(s.client->helperExitUnconfirmed());
  }
#endif
  // Destroying the client without a shutdown must not leave a core behind.
  uint32_t pid = 0;
  {
    Session s("supervised");
    s.client->start();
    CHECK(s.reached(CoreLink::Connected));
    pid = s.client->pid();
    CHECK(pid != 0);
  }
  CHECK(servicestest::waitForProcessEnd(pid, 5000ms));
}

void testRecordingPriority()
{
  servicestest::TestLoop loop;
  bool enabled = false;
  RecordingPriority::Options options;
  options.paths.exe = servicestest::testExecutable();
  options.executor = loop.executor();
  options.enabled = [&] { return enabled; };
  options.supported = true;
  RecordingPriority priority(std::move(options));
  std::vector<std::string> states;
  const auto subscription = priority.changed.subscribe([&](const shard::contract::RecordingPriorityStatus& status) {
    states.push_back(status.coreElevated && status.gpuPriority == "set" ? "active" : "inactive");
  });

  // Each change is published once; a lost core is never active.
  shard::contract::PerfSession session;
  session.elevated = true;
  session.gpuPriority = "set";
  session.adapterVendor = "nvidia";
  priority.noteCoreSession(session);
  priority.noteCoreSession(session);
  priority.noteCoreSession(std::nullopt);
  priority.noteCoreSession(std::nullopt);
  auto failed = session;
  failed.gpuPriority = "failed";
  priority.noteCoreSession(failed);
  priority.noteCoreSession(session);
  CHECK((states == std::vector<std::string>{"active", "inactive", "inactive", "active"}));
  session.hags = true;
  priority.noteCoreSession(session);
  CHECK_EQ(states.size(), size_t{5});
  CHECK(priority.status().hags == true);
  priority.noteCoreSession(std::nullopt);
  CHECK(!priority.status().gpuVendor);

  priority.noteFallback("profile_changed");
  CHECK_EQ(priority.status().message.value_or(""), priorityFallbackMessage("profile_changed"));
  CHECK(priorityFallbackMessage("other").find("recording normally") != std::string::npos);

  setEnvironment("SHARD_TEST_CORE", "declined");
  bool done = false;
  priority.refresh([&] { done = true; });
  CHECK(loop.until([&] { return done; }));
  CHECK(priority.status().installed && !priority.status().current);

  std::optional<bool> installed;
  priority.install([&](bool ok) { installed = ok; });
  CHECK(priority.status().busy);
  std::optional<bool> second;
  priority.uninstall([&](bool ok) { second = ok; });
  CHECK(loop.until([&] { return installed && second; }));
  CHECK(installed == false && second == false);
  CHECK(!priority.status().busy);
  CHECK_EQ(priority.status().message.value_or(""), std::string("You declined the prompt."));

  setEnvironment("SHARD_TEST_CORE", "accepted");
  installed.reset();
  priority.install([&](bool ok) { installed = ok; });
  CHECK(loop.until([&] { return installed.has_value(); }));
  CHECK(installed == true && priority.status().installed && priority.status().current && !priority.status().message);
  installed.reset();
  priority.uninstall([&](bool ok) { installed = ok; });
  CHECK(loop.until([&] { return installed.has_value(); }));
  CHECK(installed == true && !priority.status().installed);
}

// The real shardcore, with every path in a temporary folder.
void testRealCore()
{
#ifdef SHARD_CORE_EXE
  if (!std::filesystem::exists(toPath(SHARD_CORE_EXE))) {
    std::printf("shardcore is not built; skipping the real core\n");
    return;
  }
  Session s("", [](CoreClientOptions& options) {
    options.paths.exe = SHARD_CORE_EXE;
    options.paths.bin = fromPath(toPath(SHARD_CORE_EXE).parent_path());
    auto settings = shard::contract::makeDefaultSettings();
    settings.capture.mode = "screen";
    settings.storage.clipsDir = fromPath(toPath(options.paths.configDir).parent_path());
    const auto config = coreConfig(settings, options.paths.games);
    const auto inner = options.config;
    options.config = [config, inner] {
      inner();
      return config;
    };
    options.gracefulExit = 5000ms;
    options.forcedExit = 8000ms;
    options.extraArgs = {"--user-games-only"};
  });
  servicestest::prepareRealCore(fromPath(s.temp.path));
  s.client->start();
  CHECK(s.reached(CoreLink::Connected));
  CHECK(s.call("ping").ok());
  const auto state = s.call("state.get");
  CHECK(state.ok());
  if (state.ok()) {
    const auto parsed = coreStateFromJson(state.value());
    CHECK(!parsed.version.empty());
    CHECK_EQ(parsed.video.fps, 60);
  }
  const auto monitors = s.call("capture.listMonitors");
  CHECK(monitors.ok());
  CHECK(s.loop.until([&] { return !s.received.empty(); }));
  CHECK(!s.received.empty() && s.received[0].first == "ready");
  const uint32_t pid = s.client->pid();
  const auto stopped = s.shutdown();
  CHECK(stopped.ok());
  if (!stopped.ok())
    std::fprintf(stderr, "shutdown: %s\n", stopped.error().c_str());
  CHECK(servicestest::waitForProcessEnd(pid, 1000ms));
#endif
}

} // namespace

void servicestest::runCoreTests()
{
  testLineDecoder();
  testWireFormat();
  testConnection();
  testCrashes();
  testPriorityLaunch();
  testForcedShutdown();
  testRecordingPriority();
  testRealCore();
  setEnvironment("SHARD_TEST_CORE", "");
}
