// Starts shardcore, keeps it running, and talks JSON-RPC to it.
//
// The core announces its port on stdout ("PORT <n>") and serves a WebSocket on
// localhost. A crash restarts it with growing delays, five times; after a good
// connection the count starts over. On Windows the started process is the
// core's own supervisor, which ends the whole process tree when our stdin pipe
// to it breaks, so the core cannot outlive the app.
//
// All state lives on one worker thread. Public functions may be called from
// any thread; events and replies arrive on the worker.
#pragma once

#include "platform/child_process.h"
#include "services/line_decoder.h"
#include "services/worker.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ix {
class WebSocket;
}

namespace shard::ui::services {

// Every launch of the core uses these. The Recording priority task stores the
// same values, so they must stay identical between launches.
struct CoreLaunchPaths {
  std::string bin;       // folder with shardcore and its runtime files
  std::string exe;
  std::string configDir; // <userData>/core
  std::string games;     // <userData>/games.json
};

// CF_CORE_BIN, then the folders a packaged or development build uses.
CoreLaunchPaths findCore(const std::string& appDirectory, const std::string& userDataDir);

enum class CoreLink {
  Stopped,
  Starting,   // process started, not connected yet
  Connected,
  Restarting, // crashed; waiting for the next attempt
  Failed      // too many crashes, or the program cannot be started at all
};

struct CoreLinkStatus {
  CoreLink link = CoreLink::Stopped;
  int restarts = 0;
  std::string message;
  bool priorityLaunch = false; // started through the Recording priority task
  bool operator==(const CoreLinkStatus&) const = default;
};

struct CoreClientOptions {
  CoreLaunchPaths paths;
  std::function<void()> beforeStart;      // e.g. create games.json
  std::function<bool()> priorityLaunch;   // Recording priority wanted
  std::function<nlohmann::json()> config; // config.set parameters, sent on every connect
  // Registers the core's Vulkan layer for this user, which captures Vulkan
  // games. Changes the machine, so tests leave it off.
  bool registerVulkanLayer = false;
  // Added after the usual arguments. Tests pass --user-games-only so the core
  // never captures a game the tester is playing.
  std::vector<std::string> extraArgs;
  int maxRestarts = 5;
  std::chrono::milliseconds restartDelay{1500}; // times the number of crashes
  std::chrono::milliseconds reconnectDelay{1000};
  // The core answers "shutdown" at once and then finishes what it is writing:
  // up to 30 s for clips and 10 s for a recording on a busy disk. Ending it
  // earlier leaves a file without its index, which no player opens.
  std::chrono::milliseconds gracefulExit{45000};
  std::chrono::milliseconds forcedExit{8000};
};

struct CoreClientEvents {
  std::function<void(const CoreLinkStatus&)> status;
  // Core notifications, plus a local "error" when config.set fails.
  std::function<void(const std::string& method, const nlohmann::json& params)> event;
  // `stream` is "stdout" or "stderr" for output of the core, else empty.
  std::function<void(const std::string& level, const std::string& text, const std::string& stream)> log;
  // The elevated core could not be used; the normal one is starting.
  std::function<void(const std::string& reason)> priorityFallback;
};

class CoreClient {
public:
  using Reply = std::function<void(Result<nlohmann::json>)>;
  static constexpr std::chrono::milliseconds kCallTimeout{20000};

  CoreClient(CoreClientOptions options, CoreClientEvents events);
  // Ends the process without ceremony when shutdown() was not called.
  ~CoreClient();

  void start();
  // Orderly shutdown, then a fresh start that may use the priority launch again.
  void restart(StatusCallback done = {});
  // Asks the core to finish, waits, then forces it. On failure the process may
  // still run; calling again tries again.
  void shutdown(std::chrono::milliseconds rpcTimeout = kCallTimeout, StatusCallback done = {});
  void call(const std::string& method, nlohmann::json params, Reply reply,
            std::chrono::milliseconds timeout = kCallTimeout);
  void applyConfig(); // sends options.config() when connected

  const CoreLaunchPaths& paths() const { return options_.paths; }
  // A bundled helper may still run, so files of the app must not be replaced.
  bool helperExitUnconfirmed() const { return helperExitUnconfirmed_; }
  uint32_t pid() const { return pid_; } // 0 when not running
  Worker& worker() { return worker_; }

private:
  struct Pending {
    std::string method;
    Reply reply;
    Worker::TimerId timer = 0;
  };

  void startOnWorker();
  void spawn();
  void onLine(const std::string& line, bool stdoutStream);
  void onExit(int code);
  void connect(int port);
  void closeSocket();
  void onOpen();
  void onMessage(const std::string& text);
  void onSocketLost(bool failed);
  void callOnWorker(const std::string& method, nlohmann::json params, Reply reply, std::chrono::milliseconds timeout);
  void sendConfig();
  void rejectPending(const std::string& error);
  void beginShutdown(std::chrono::milliseconds rpcTimeout);
  void waitForExit();
  void forceExit();
  void finishShutdown(const Status& result);
  void setStatus(CoreLink link, std::string message = {});
  void log(const std::string& level, const std::string& text, const std::string& stream = {});

  CoreClientOptions options_;
  CoreClientEvents events_;

  CoreLinkStatus status_;
  CoreLinkStatus published_;
  std::unique_ptr<platform::Child> process_;
  uint64_t processGeneration_ = 0;
  LineDecoder stdout_;
  LineDecoder stderr_;
  bool supervised_ = false;
  bool priorityUnavailable_ = false;

  std::unique_ptr<ix::WebSocket> socket_;
  uint64_t socketGeneration_ = 0;
  bool connected_ = false;
  int port_ = 0;
  int64_t nextId_ = 1;
  std::map<int64_t, Pending> pending_;

  Worker::TimerId retryTimer_ = 0;
  Worker::TimerId exitTimer_ = 0;
  bool shuttingDown_ = false;
  bool shutdownRunning_ = false;
  std::vector<StatusCallback> shutdownWaiters_;

  std::atomic<bool> helperExitUnconfirmed_{false};
  std::atomic<uint32_t> pid_{0};
  Worker worker_{"core client"}; // last: joins before anything else goes
};

} // namespace shard::ui::services
