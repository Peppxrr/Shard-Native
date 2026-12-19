#include "services/core_client.h"

#include "services/text.h"

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include <charconv>
#include <cstdlib>

namespace shard::ui::services {

namespace {

// Exit codes of shardcore's launchers.
constexpr int kPriorityFallbackExit = 124;       // --priority-bridge: the elevated task is unusable
constexpr int kHelperExitUnconfirmedExit = 125;  // supervisor: a bundled helper may still run

#ifdef _WIN32
constexpr const char* kCoreName = "shardcore.exe";
#else
constexpr const char* kCoreName = "shardcore";
#endif

std::string environment(const char* name)
{
  const char* value = std::getenv(name);
  return value ? value : "";
}

} // namespace

CoreLaunchPaths findCore(const std::string& appDirectory, const std::string& userDataDir)
{
  const std::filesystem::path app = toPath(appDirectory);
  std::vector<std::filesystem::path> folders;
  if (const std::string override = environment("CF_CORE_BIN"); !override.empty())
    folders.push_back(toPath(override));
  folders.push_back(app / "core-bin");
  folders.push_back(app);
  folders.push_back(app.parent_path() / "core-bin");
  folders.push_back(app.parent_path() / "core"); // build tree: ui/shard next to core/shardcore
  CoreLaunchPaths paths;
  paths.bin = fromPath(folders.front());
  for (const auto& folder : folders) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(folder / kCoreName, ec)) {
      paths.bin = fromPath(folder);
      break;
    }
  }
  paths.exe = joinPath(paths.bin, kCoreName);
  paths.configDir = joinPath(userDataDir, "core");
  paths.games = joinPath(userDataDir, "games.json");
  return paths;
}

CoreClient::CoreClient(CoreClientOptions options, CoreClientEvents events)
    : options_(std::move(options)), events_(std::move(events)),
      stdout_([this](const std::string& line) { onLine(line, true); }),
      stderr_([this](const std::string& line) { onLine(line, false); })
{
  ix::initNetSystem();
}

CoreClient::~CoreClient()
{
  worker_.runSync([this] {
    shuttingDown_ = true;
    closeSocket();
    rejectPending("Capture core shut down");
    if (process_) {
      // The supervisor must stay alive to end its process tree, so it is asked
      // instead of killed. Closing the pipe with the handle says the same.
      if (!supervised_ || !process_->writeStdin("terminate\n"))
        process_->terminate(true);
      process_.reset();
    }
    finishShutdown(Status::failure("Capture core shut down"));
  });
  worker_.stop();
}

void CoreClient::log(const std::string& level, const std::string& text, const std::string& stream)
{
  if (events_.log)
    events_.log(level, text, stream);
}

void CoreClient::setStatus(CoreLink link, std::string message)
{
  status_.link = link;
  status_.message = std::move(message);
  if (status_ == published_)
    return;
  published_ = status_;
  if (events_.status)
    events_.status(published_);
}

// ------------------------------------------------------------------ process

void CoreClient::start()
{
  worker_.post([this] { startOnWorker(); });
}

void CoreClient::startOnWorker()
{
  if (process_) {
    if (!shuttingDown_)
      return;
    // A shutdown that timed out must not leave the surviving core without a
    // connection, or put a second core next to it.
    shuttingDown_ = false;
    shutdownRunning_ = false;
    worker_.cancel(std::exchange(exitTimer_, 0));
    if (port_)
      connect(port_);
    return;
  }
  shuttingDown_ = false;
  worker_.cancel(std::exchange(retryTimer_, 0));
  if (options_.beforeStart)
    options_.beforeStart();
  spawn();
}

void CoreClient::spawn()
{
  retryTimer_ = 0;
  if (shuttingDown_ || process_)
    return;
  const auto& paths = options_.paths;
#ifdef _WIN32
  const bool priority = !priorityUnavailable_ && options_.priorityLaunch && options_.priorityLaunch();
#else
  const bool priority = false;
#endif
  status_.priorityLaunch = priority;
  platform::ChildOptions child;
  child.executable = paths.exe;
  if (priority)
    child.args.push_back("--priority-bridge");
  child.args.insert(child.args.end(), {"--config-dir", paths.configDir, "--core-bin", paths.bin, "--games", paths.games,
                                       "--port", "0"});
  // Not for the elevated core: its arguments are fixed by the scheduled task,
  // and the layer belongs to the user, not to the administrator.
  if (options_.registerVulkanLayer && !priority)
    child.args.push_back("--register-vulkan-layer");
  child.args.insert(child.args.end(), options_.extraArgs.begin(), options_.extraArgs.end());
  std::string flags;
  for (auto arg = child.args.end() - static_cast<ptrdiff_t>(options_.extraArgs.size()) -
                  (options_.registerVulkanLayer && !priority ? 1 : 0);
       arg != child.args.end(); ++arg)
    flags += " " + *arg;
  log("core", "Spawning " + paths.exe + (priority ? " through the Recording priority task" : "") + " with registry " +
                  paths.games + (flags.empty() ? "" : ", options:" + flags));
  child.pipeStdin = true;
  child.dieWithParent = true;
#ifndef _WIN32
  // Bundled libraries next to the core win over system ones even where the
  // binaries carry no $ORIGIN run path.
  const std::string libraries = environment("LD_LIBRARY_PATH");
  child.environment.emplace_back("LD_LIBRARY_PATH", libraries.empty() ? paths.bin : paths.bin + ":" + libraries);
#endif

  supervised_ = false;
  port_ = 0;
  const uint64_t generation = ++processGeneration_;
  const auto onWorker = [this, generation](auto handle) {
    worker_.post([this, generation, handle = std::move(handle)] {
      if (generation == processGeneration_)
        handle();
    });
  };
  platform::ChildEvents events;
  events.onStdout = [this, onWorker](std::string_view text) {
    onWorker([this, text = std::string(text)] { stdout_.push(text); });
  };
  events.onStderr = [this, onWorker](std::string_view text) {
    onWorker([this, text = std::string(text)] { stderr_.push(text); });
  };
  events.onExit = [this, onWorker](int code) { onWorker([this, code] { onExit(code); }); };

  std::string error;
  process_ = platform::Child::spawn(child, std::move(events), error);
  if (!process_) {
    log("core", "Core process error: " + error, "stderr");
    onExit(-1);
    return;
  }
  pid_ = process_->pid();
  setStatus(status_.restarts ? CoreLink::Restarting : CoreLink::Starting, status_.message);
}

void CoreClient::onLine(const std::string& line, bool stdoutStream)
{
  if (stdoutStream) {
    if (line == "SUPERVISOR READY")
      supervised_ = true;
    if (line.rfind("PRIORITY FALLBACK ", 0) == 0 && events_.priorityFallback)
      events_.priorityFallback(trimText(line.substr(18)));
  }
  log("core", line, stdoutStream ? "stdout" : "stderr");
  if (stdoutStream && line.rfind("PORT ", 0) == 0) {
    const std::string text = trimText(line.substr(5));
    int port = 0;
    std::from_chars(text.data(), text.data() + text.size(), port);
    if (port > 0 && port < 65536 && !shuttingDown_)
      connect(port);
  }
}

void CoreClient::onExit(int code)
{
  stdout_.finish();
  stderr_.finish();
  const bool helperUnconfirmed = code == kHelperExitUnconfirmedExit;
#ifdef _WIN32
  if (helperUnconfirmed)
    helperExitUnconfirmed_ = true;
#endif
  process_.reset();
  pid_ = 0;
  closeSocket();
  if (shuttingDown_) {
    setStatus(CoreLink::Stopped);
    if (shutdownRunning_)
      finishShutdown(helperUnconfirmed
                         ? Status::failure("Capture supervisor could not confirm bundled helper exit; refusing installation")
                         : okStatus());
    return;
  }
  rejectPending("The capture core stopped");
  if (status_.priorityLaunch && code == kPriorityFallbackExit) {
    // Not a crash: the elevated task is unavailable. Start normally now.
    priorityUnavailable_ = true;
    spawn();
    return;
  }
  log("app", "Capture core exited with code " + std::to_string(code));
  if (status_.restarts >= options_.maxRestarts) {
    setStatus(CoreLink::Failed, "Core crashed " + std::to_string(options_.maxRestarts) + " times. Restart the app.");
    return;
  }
  ++status_.restarts;
  retryTimer_ = worker_.after(options_.restartDelay * status_.restarts, [this] { spawn(); });
  setStatus(CoreLink::Restarting, "The capture core stopped unexpectedly (code " + std::to_string(code) + ").");
}

// --------------------------------------------------------------- connection

void CoreClient::connect(int port)
{
  if (shuttingDown_)
    return;
  closeSocket();
  port_ = port;
  const uint64_t generation = socketGeneration_;
  socket_ = std::make_unique<ix::WebSocket>();
  socket_->setUrl("ws://127.0.0.1:" + std::to_string(port));
  // The core turns away clients with an Origin header: only browsers send one,
  // and web pages must not drive the local core.
  socket_->setDisabledDefaultHeaders({"Origin"});
  socket_->disableAutomaticReconnection();
  socket_->disablePerMessageDeflate();
  socket_->setOnMessageCallback([this, generation](const ix::WebSocketMessagePtr& message) {
    const auto onWorker = [&](auto handle) {
      worker_.post([this, generation, handle = std::move(handle)] {
        if (generation == socketGeneration_)
          handle();
      });
    };
    switch (message->type) {
    case ix::WebSocketMessageType::Open: onWorker([this] { onOpen(); }); break;
    case ix::WebSocketMessageType::Message: onWorker([this, text = message->str] { onMessage(text); }); break;
    case ix::WebSocketMessageType::Close: onWorker([this] { onSocketLost(false); }); break;
    case ix::WebSocketMessageType::Error: onWorker([this] { onSocketLost(true); }); break;
    default: break;
    }
  });
  socket_->start();
}

void CoreClient::closeSocket()
{
  ++socketGeneration_;
  connected_ = false;
  if (socket_) {
    socket_->stop(); // joins the socket's thread; its late events are ignored
    socket_.reset();
  }
}

void CoreClient::onOpen()
{
  if (shuttingDown_)
    return closeSocket();
  connected_ = true;
  status_.restarts = 0;
  setStatus(CoreLink::Connected);
  // A fresh or restarted core knows nothing yet.
  sendConfig();
}

void CoreClient::onMessage(const std::string& text)
{
  const nlohmann::json message = nlohmann::json::parse(text, nullptr, false);
  if (!message.is_object())
    return;
  if (message.contains("id") && message["id"].is_number_integer()) {
    const auto found = pending_.find(message["id"].get<int64_t>());
    if (found == pending_.end())
      return; // timed out already
    Pending call = std::move(found->second);
    pending_.erase(found);
    worker_.cancel(call.timer);
    if (message.contains("error") && message["error"].is_object()) {
      const auto& error = message["error"];
      const std::string code = error.contains("code") ? error["code"].dump() : "0";
      const std::string what =
          error.contains("message") && error["message"].is_string() ? error["message"].get<std::string>() : "";
      log("rpc", "RPC error " + code + ": " + what);
      if (call.reply)
        call.reply(Result<nlohmann::json>::failure(code + ": " + what));
    } else if (call.reply) {
      call.reply(Result<nlohmann::json>::success(message.value("result", nlohmann::json())));
    }
    return;
  }
  if (message.contains("method") && message["method"].is_string() && events_.event)
    events_.event(message["method"].get<std::string>(),
                  message.contains("params") ? message["params"] : nlohmann::json::object());
}

void CoreClient::onSocketLost(bool failed)
{
  if (!socket_)
    return;
  const bool wasConnected = connected_;
  const int port = port_;
  closeSocket();
  rejectPending("core not connected");
  if (shuttingDown_)
    return;
  if (wasConnected)
    setStatus(CoreLink::Restarting);
  // When the core died its exit arrives as well and starts the next one. A
  // socket that failed under a living core is simply opened again.
  if (!retryTimer_ && process_) {
    if (failed)
      log("app", "Connection to the capture core failed; trying again");
    retryTimer_ = worker_.after(options_.reconnectDelay, [this, port] {
      retryTimer_ = 0;
      if (process_ && !socket_)
        connect(port);
    });
  }
}

void CoreClient::rejectPending(const std::string& error)
{
  auto calls = std::move(pending_);
  pending_.clear();
  for (auto& [id, call] : calls) {
    worker_.cancel(call.timer);
    if (call.reply)
      call.reply(Result<nlohmann::json>::failure(error));
  }
}

void CoreClient::call(const std::string& method, nlohmann::json params, Reply reply, std::chrono::milliseconds timeout)
{
  worker_.post([this, method, params = std::move(params), reply = std::move(reply), timeout]() mutable {
    callOnWorker(method, std::move(params), std::move(reply), timeout);
  });
}

void CoreClient::callOnWorker(const std::string& method, nlohmann::json params, Reply reply,
                              std::chrono::milliseconds timeout)
{
  if (!params.is_object())
    params = nlohmann::json::object();
  const int64_t id = nextId_++;
  const nlohmann::json request = {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
  if (!connected_ ||
      !socket_->send(request.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace)).success) {
    log("rpc", "RPC rejected (core not connected): " + method);
    if (reply)
      reply(Result<nlohmann::json>::failure("core not connected"));
    return;
  }
  Pending& call = pending_[id];
  call.method = method;
  call.reply = std::move(reply);
  call.timer = worker_.after(timeout, [this, id] {
    const auto found = pending_.find(id);
    if (found == pending_.end())
      return;
    Pending late = std::move(found->second);
    pending_.erase(found);
    log("rpc", "RPC timeout: " + late.method);
    if (late.reply)
      late.reply(Result<nlohmann::json>::failure("RPC timeout: " + late.method));
  });
}

void CoreClient::applyConfig()
{
  worker_.post([this] {
    if (connected_)
      sendConfig();
  });
}

void CoreClient::sendConfig()
{
  if (!options_.config)
    return;
  callOnWorker("config.set", options_.config(),
               [this](const Result<nlohmann::json>& result) {
                 if (!result && !shuttingDown_ && events_.event)
                   events_.event("error", {{"message", "config.set failed: " + result.error()}});
               },
               kCallTimeout);
}

// ----------------------------------------------------------------- shutdown

void CoreClient::restart(StatusCallback done)
{
  shutdown(kCallTimeout, [this, done = std::move(done)](const Status& result) {
    // Runs on the worker, inside the shutdown that just finished.
    if (result) {
      status_.restarts = 0;
      priorityUnavailable_ = false;
      startOnWorker();
    }
    if (done)
      done(result);
  });
}

void CoreClient::shutdown(std::chrono::milliseconds rpcTimeout, StatusCallback done)
{
  worker_.post([this, rpcTimeout, done = std::move(done)]() mutable {
    shutdownWaiters_.push_back(std::move(done));
    if (!shutdownRunning_)
      beginShutdown(rpcTimeout);
  });
}

void CoreClient::beginShutdown(std::chrono::milliseconds rpcTimeout)
{
  shuttingDown_ = true;
  shutdownRunning_ = true;
  worker_.cancel(std::exchange(retryTimer_, 0));
  if (!process_) {
    setStatus(CoreLink::Stopped);
    finishShutdown(okStatus());
    return;
  }
  // The core may exit before it answers; onExit() finishes in that case.
  if (connected_)
    callOnWorker("shutdown", {}, [this](const Result<nlohmann::json>&) {
      if (shutdownRunning_ && process_ && !exitTimer_)
        waitForExit();
    }, rpcTimeout);
  else
    waitForExit();
}

void CoreClient::waitForExit()
{
  exitTimer_ = worker_.after(options_.gracefulExit, [this] { forceExit(); });
}

void CoreClient::forceExit()
{
  exitTimer_ = worker_.after(options_.forcedExit, [this] {
    exitTimer_ = 0;
    finishShutdown(Status::failure("Capture core and bundled helper exit timed out"));
  });
  log("app", "The capture core did not stop in time; ending it");
  if (supervised_) {
    // The supervisor ends its process tree and waits until every process in it
    // is gone before it exits itself. Killing it would skip that wait.
    if (!process_->writeStdin("terminate\n"))
      finishShutdown(Status::failure("Capture supervisor control pipe is unavailable"));
    return;
  }
#ifdef _WIN32
  process_->terminate(true);
#else
  // SIGTERM lets the core finish its files before it is forced.
  process_->terminate(false);
  const uint64_t generation = processGeneration_;
  worker_.after(std::chrono::seconds(2), [this, generation] {
    if (process_ && shutdownRunning_ && generation == processGeneration_)
      process_->terminate(true);
  });
#endif
}

void CoreClient::finishShutdown(const Status& result)
{
  worker_.cancel(std::exchange(exitTimer_, 0));
  shutdownRunning_ = false; // a failed wait can be repeated
  closeSocket();
  rejectPending("Capture core shut down");
  const auto waiters = std::move(shutdownWaiters_);
  shutdownWaiters_.clear();
  for (const auto& done : waiters)
    if (done)
      done(result);
}

} // namespace shard::ui::services
