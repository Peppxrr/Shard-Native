#include "services/recording_priority.h"

#include "shard/util/json.h"

#include <future>
#include <mutex>
#include <sstream>

namespace shard::ui::services {

std::string priorityFallbackMessage(const std::string& reason)
{
  static constexpr std::pair<const char*, const char*> kMessages[] = {
      {"not_installed", "Recording priority isn't set up on this PC. Turn it off and on again."},
      {"runtime_changed",
       "Shard was updated. Turn Recording priority on again to update the elevated capture core."},
      {"runtime_copy_missing",
       "The elevated copy of the capture core is missing. Turn Recording priority on again."},
      {"runtime_copy_invalid",
       "The elevated copy of the capture core is damaged. Turn Recording priority on again."},
      {"profile_changed", "Recording priority was set up for a different Shard profile. Turn it on again."},
      {"task_target_changed", "Recording priority was set up for a different Shard install. Turn it on again."},
  };
  for (const auto& [key, message] : kMessages)
    if (reason == key)
      return message;
  return "Windows couldn't start the elevated capture core, so Shard is recording normally. Export diagnostics if this "
         "keeps happening.";
}

namespace {

platform::ChildOptions helperFor(const CoreLaunchPaths& paths, const std::string& mode)
{
  platform::ChildOptions child;
  child.executable = paths.exe;
  child.args = {"--priority-task", mode, "--config-dir", paths.configDir, "--core-bin", paths.bin, "--games", paths.games};
  return child;
}

} // namespace

bool removeRecordingPriority(const CoreLaunchPaths& paths)
{
  const auto ended = std::make_shared<std::promise<int>>();
  auto code = ended->get_future();
  platform::ChildEvents events;
  events.onExit = [ended](int exitCode) { ended->set_value(exitCode); };
  std::string error;
  const auto helper = platform::Child::spawn(helperFor(paths, "uninstall"), std::move(events), error);
  return helper && code.get() == 0;
}

RecordingPriority::RecordingPriority(Options options) : options_(std::move(options)) {}

contract::RecordingPriorityStatus RecordingPriority::status() const
{
  contract::RecordingPriorityStatus status;
  status.enabled = options_.enabled && options_.enabled();
  status.supported = options_.supported;
  status.installed = installed_;
  status.current = current_;
  status.coreElevated = session_ && session_->elevated;
  status.gpuPriority = session_ ? session_->gpuPriority : "unknown";
  if (session_) {
    status.gpuVendor = session_->gpuVendor;
    status.hags = session_->hags;
  }
  status.busy = busy_;
  status.message = message_;
  return status;
}

void RecordingPriority::publish()
{
  changed.emit(status());
}

void RecordingPriority::noteCoreSession(const std::optional<contract::PerfSession>& session)
{
  std::optional<Session> next;
  if (session)
    next = Session{session->elevated, session->gpuPriority, session->adapterVendor, session->hags};
  if (next == session_)
    return;
  session_ = std::move(next);
  publish();
}

void RecordingPriority::noteFallback(const std::string& reason)
{
  message_ = priorityFallbackMessage(reason);
  current_ = false;
  publish();
}

void RecordingPriority::noteMessage(std::optional<std::string> message)
{
  message_ = std::move(message);
  publish();
}

void RecordingPriority::refresh(std::function<void()> done)
{
  const auto finish = [this, done = std::move(done)] {
    publish();
    if (done)
      done();
  };
  if (!options_.supported)
    return options_.executor([alive = std::weak_ptr<int>(alive_), finish] {
      if (alive.lock())
        finish();
    });
  run("status", [this, finish](int, const nlohmann::json& report) {
    if (report.is_object()) {
      installed_ = util::jsonBoolOr(report, "installed", false);
      current_ = util::jsonBoolOr(report, "current", false);
    }
    finish();
  });
}

void RecordingPriority::change(const std::string& mode, std::function<void(bool)> done)
{
  if (busy_) {
    noteMessage("Recording priority is already being changed");
    return options_.executor([done = std::move(done)] { done(false); });
  }
  busy_ = true;
  publish();
  run(mode, [this, mode, done = std::move(done)](int code, const nlohmann::json& report) {
    const bool ok = code == 0 && util::jsonBoolOr(report, "ok", false);
    busy_ = false;
    if (ok) {
      message_.reset();
      const nlohmann::json status = report.contains("status") ? report["status"] : nlohmann::json();
      installed_ = mode == "install" && util::jsonBoolOr(status, "installed", false);
      current_ = mode == "install" && util::jsonBoolOr(status, "current", false);
    } else {
      message_ = util::jsonStringOr(report, "error", "Recording priority could not be changed.");
    }
    publish();
    done(ok);
  });
}

void RecordingPriority::run(const std::string& mode, std::function<void(int, nlohmann::json)> done)
{
  platform::ChildOptions child = helperFor(options_.paths, mode);
  if (const std::string parent = options_.parentWindow ? options_.parentWindow() : std::string(); !parent.empty())
    child.args.insert(child.args.end(), {"--parent-window", parent});

  // The helper's lifetime belongs to its own exit event: it may outlive this
  // object while an administrator prompt is open.
  const auto helper = std::make_shared<Helper>();
  const auto finish = [executor = options_.executor, alive = std::weak_ptr<int>(alive_), helper,
                       done = std::move(done)](int code) {
    executor([alive, helper, done, code] {
      helper->process.reset();
      if (!alive.lock())
        return;
      nlohmann::json report;
      std::istringstream lines(helper->output);
      for (std::string line; std::getline(lines, line);)
        if (line.rfind("PRIORITY {", 0) == 0) {
          report = nlohmann::json::parse(line.substr(9), nullptr, false);
          break;
        }
      done(code, report.is_object() ? report : nlohmann::json());
    });
  };
  platform::ChildEvents events;
  events.onStdout = [helper](std::string_view text) { helper->output += text; };
  events.onExit = finish;
  std::string error;
  helper->process = platform::Child::spawn(child, std::move(events), error);
  if (!helper->process)
    finish(-1);
}

} // namespace shard::ui::services
