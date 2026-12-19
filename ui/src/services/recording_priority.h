// Recording priority: an opt-in Windows scheduled task that starts only the
// capture core elevated, so it can raise its own GPU priority. shardcore's
// --priority-task helper manages the task and its protected runtime copy and
// shows the administrator prompt; the app itself never runs elevated.
//
// UI thread only. The helper runs as a child process and reports back through
// the executor.
#pragma once

#include "platform/child_process.h"
#include "services/async.h"
#include "services/core_client.h"

#include "shard/contract/rpc.h"

namespace shard::ui::services {

// Plain-English version of the bridge's "PRIORITY FALLBACK <reason>".
std::string priorityFallbackMessage(const std::string& reason);

// Removes the task and its copy for an uninstall, after asking an
// administrator. Waits for the answer. False: it is still there.
bool removeRecordingPriority(const CoreLaunchPaths& paths);

class RecordingPriority {
public:
  struct Options {
    CoreLaunchPaths paths;
    Executor executor;
    std::function<bool()> enabled;             // the saved setting
    std::function<std::string()> parentWindow; // owner of the prompt, as the helper's number; may be empty
    bool supported = false;
  };

  explicit RecordingPriority(Options options);

  contract::RecordingPriorityStatus status() const;
  bool busy() const { return busy_; }

  // The running core's own facts, or nullopt when it went away. A crashed or
  // restarting elevated core must never read as active.
  void noteCoreSession(const std::optional<contract::PerfSession>& session);
  void noteFallback(const std::string& reason);
  void noteMessage(std::optional<std::string> message);
  void refresh(std::function<void()> done = {}); // asks the helper what is installed

  // Register or remove the task. `done` gets false when the user declined or
  // Windows refused; status().message then says why.
  void install(std::function<void(bool)> done) { change("install", std::move(done)); }
  void uninstall(std::function<void(bool)> done) { change("uninstall", std::move(done)); }

  Signal<contract::RecordingPriorityStatus> changed;

private:
  struct Session {
    bool elevated = false;
    std::string gpuPriority;
    std::string gpuVendor;
    std::optional<bool> hags;
    bool operator==(const Session&) const = default;
  };
  struct Helper {
    std::unique_ptr<platform::Child> process;
    std::string output;
  };

  void change(const std::string& mode, std::function<void(bool)> done);
  void run(const std::string& mode, std::function<void(int code, nlohmann::json report)> done);
  void publish();

  Options options_;
  bool busy_ = false;
  bool installed_ = false;
  bool current_ = false;
  std::optional<std::string> message_;
  std::optional<Session> session_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

} // namespace shard::ui::services
