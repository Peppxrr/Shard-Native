#include "audio/isolation_controller.h"

#include "log.h"

#include <cstdio>
#include <utility>

namespace shard::audio {

namespace {

// Consecutive failed activations (about 4 s) before a live process counts as
// impossible to capture.
constexpr uint32_t kFailuresBeforeFallback = 3;
constexpr uint32_t kEnumerationFailuresBeforeFallback = 3;

void logIsolation(const char* level, const std::string& line)
{
  logFormat("[audio-isolation][%s] %s", level, line.c_str());
}

std::string errorText(long error)
{
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(error) & 0xFFFFFFFFul);
  return buffer;
}

std::string quoted(std::string value)
{
  for (char& c : value) {
    if (c == '"')
      c = '\'';
  }
  return "\"" + value + "\"";
}

StreamSpec processSpec(const AudioProcessKey& key)
{
  return {StreamSpec::Kind::ProcessTree, {}, key};
}

} // namespace

IsolationController::IsolationController(CaptureBackend& backend, std::function<void()> wake)
  : backend_(backend), wake_(std::move(wake)), ignoredExes_{backend.ownExecutable()}
{
}

IsolationController::~IsolationController()
{
  stop();
}

std::string IsolationController::apps() const
{
  std::string out;
  for (const auto& exe : isolatedExes_)
    out += (out.empty() ? "" : ",") + exe;
  return out;
}

std::string IsolationController::rowText(const RowState& state) const
{
  return "row=" + std::to_string(state.row.configuredIndex) +
         " track=" + (state.row.kind == IsolationRow::Kind::App ? "app" : "desktop") + " name=" + quoted(state.row.name);
}

void IsolationController::configure(std::vector<IsolationRow> rows, std::vector<std::string> isolatedExes)
{
  bool same = rows.size() == rows_.size() && isolatedExes == isolatedExes_;
  for (size_t i = 0; same && i < rows.size(); i++)
    same = rows[i] == rows_[i].row;
  if (same)
    return;
  stop();
  if (rows.empty())
    return;
  isolatedExes_ = std::move(isolatedExes);
  isolatedSet_.insert(isolatedExes_.begin(), isolatedExes_.end());
  for (auto& row : rows) {
    RowState state;
    if (row.kind == IsolationRow::Kind::Desktop) {
      state.desktopSlot = desktopRows_++;
      state.scanner = backend_.scanSessions(row.deviceId, wake_);
    }
    state.row = std::move(row);
    rows_.push_back(std::move(state));
  }
  logIsolation("info", "event=isolation_started apps=" + apps() + " desktop_rows=" + std::to_string(desktopRows_) +
                           " app_rows=" + std::to_string(rows_.size() - desktopRows_));
}

void IsolationController::stop()
{
  if (rows_.empty())
    return;
  rows_.clear();
  isolatedExes_.clear();
  isolatedSet_.clear();
  desktopRows_ = 0;
  degraded_ = false;
  stateReported_ = false;
  overlapKeys_.clear();
  logIsolation("info", "event=isolation_stopped");
}

EndpointSessions IsolationController::scan(RowState& state)
{
  SessionScan scan;
  if (state.scanner)
    scan = state.scanner->scan();
  switch (scan.status) {
  case SessionScan::Status::EndpointGone:
    if (state.endpoint != RowState::Endpoint::Unavailable)
      logIsolation("warn", rowText(state) + " event=endpoint_state state=unavailable device=" +
                               quoted(state.row.deviceId) + " reason=" + scan.reason +
                               " effect=\"desktop track silent until the endpoint returns\"");
    state.endpoint = RowState::Endpoint::Unavailable;
    state.enumerationFailures = 0;
    return {};
  case SessionScan::Status::Failed:
    if (++state.enumerationFailures >= kEnumerationFailuresBeforeFallback)
      degrade("session_enumeration_failed " + rowText(state) + " " + scan.reason);
    return {};
  case SessionScan::Status::Available:
    break;
  }
  if (state.endpoint != RowState::Endpoint::Available || state.endpointId != scan.endpointId) {
    const bool changed = !state.endpointId.empty() && state.endpointId != scan.endpointId;
    state.endpoint = RowState::Endpoint::Available;
    state.endpointId = scan.endpointId;
    state.pollingReported = false;
    logIsolation("info", rowText(state) + " event=endpoint_state state=available device=" + quoted(state.row.deviceId) +
                             " endpoint=" + quoted(scan.endpointId) + " endpoint_name=" + quoted(scan.endpointName) +
                             (changed ? " change=endpoint_switched" : ""));
  }
  if (!scan.notifications && !state.pollingReported) {
    state.pollingReported = true;
    logIsolation("warn", rowText(state) + " event=session_notifications state=unavailable fallback=polling_1s");
  }
  if (scan.systemSounds && !state.systemSoundsReported) {
    state.systemSoundsReported = true;
    logIsolation("info", rowText(state) +
                             " event=system_sounds state=not_captured reason=no_owning_process_tree"
                             " effect=\"Windows system sounds are absent from filtered Desktop audio\"");
  }
  state.enumerationFailures = 0;
  scan.sessions.available = true;
  return std::move(scan.sessions);
}

void IsolationController::syncCaptures(RowState& state, const std::vector<AudioProcessKey>& desired,
                                       const AudioProcessForest& forest)
{
  const bool app = state.row.kind == IsolationRow::Kind::App;
  const std::set<AudioProcessKey> wanted(desired.begin(), desired.end());
  for (auto it = state.captures.begin(); it != state.captures.end();) {
    if (wanted.count(it->first)) {
      ++it;
      continue;
    }
    const AudioProcess* process = forest.find(it->first.pid);
    const bool exited = !process || process->createTime != it->first.createTime;
    const char* reason = exited                                   ? "exited"
                         : app                                    ? "process_tree_changed"
                         : state.sessionPids.count(it->first.pid) ? "moved_to_playing_endpoint"
                                                                  : "session_removed";
    logIsolation("info", rowText(state) + (app ? " event=app_process_detached" : " event=desktop_process_detached") +
                             " exe=" + it->second.exe + " pid=" + std::to_string(it->first.pid) + " reason=" + reason);
    it = state.captures.erase(it);
  }
  for (const auto& key : desired) {
    if (state.captures.count(key))
      continue;
    const AudioProcess* process = forest.find(key.pid);
    const std::string exe = process ? process->exe : std::string("unknown");
    const AudioProcess* parent = process ? forest.parentOf(*process) : nullptr;
    logIsolation("info", rowText(state) + (app ? " event=app_process_attached" : " event=desktop_process_attached") +
                             " exe=" + exe + " pid=" + std::to_string(key.pid) +
                             " parent_pid=" + std::to_string(parent ? parent->pid : 0) +
                             " parent_exe=" + (parent ? parent->exe : std::string("none")) +
                             " mode=include_process_tree");
    state.captures.emplace(key, Capture{exe});
  }
}

void IsolationController::logSessionChanges(RowState& state, const EndpointSessions& sessions,
                                            const AudioProcessForest& forest)
{
  const std::set<uint32_t> now(sessions.pids.begin(), sessions.pids.end());
  for (const uint32_t pid : now) {
    if (state.sessionPids.count(pid))
      continue;
    const AudioProcess* process = forest.find(pid);
    const bool ignored = process && ignoredExes_.count(process->exe);
    const AudioProcess* owner = process && !ignored ? forest.isolatedOwner(*process, isolatedSet_) : nullptr;
    logIsolation("info", rowText(state) + " event=session_added pid=" + std::to_string(pid) +
                             " exe=" + (process ? process->exe : std::string("unknown")) + " route=" +
                             (ignored ? std::string("ignored:shard_capture")
                              : owner ? "isolated:" + owner->exe
                                      : std::string("desktop")));
  }
  for (const uint32_t pid : state.sessionPids) {
    if (!now.count(pid))
      logIsolation("info", rowText(state) + " event=session_removed pid=" + std::to_string(pid));
  }
  state.sessionPids = now;
}

void IsolationController::logOverlaps(const IsolationPlan& plan)
{
  std::set<std::string> now;
  for (const auto& overlap : plan.overlaps) {
    const std::string key = std::to_string(overlap.outer.pid) + ":" + std::to_string(overlap.outer.createTime) + ">" +
                            std::to_string(overlap.inner.pid) + ":" + std::to_string(overlap.inner.createTime);
    now.insert(key);
    if (overlapKeys_.count(key))
      continue;
    logIsolation("warn", "event=isolation_overlap state=degraded outer_track=" + overlap.outerTrack +
                             " outer_exe=" + overlap.outerExe + " outer_pid=" + std::to_string(overlap.outer.pid) +
                             " inner_track=" + overlap.innerTrack + " inner_exe=" + overlap.innerExe +
                             " inner_pid=" + std::to_string(overlap.inner.pid) +
                             " effect=\"inner process tree is heard on both tracks (process loopback has no "
                             "single-process mode)\"");
  }
  for (const auto& key : overlapKeys_) {
    if (!now.count(key))
      logIsolation("info", "event=isolation_overlap_cleared key=" + key);
  }
  overlapKeys_ = std::move(now);
}

void IsolationController::checkHealth(const AudioProcessForest& forest, const StreamLookup& streams)
{
  std::string failure;
  for (auto& state : rows_) {
    for (auto& [key, capture] : state.captures) {
      const CaptureStream* stream = streams(state.row.configuredIndex, processSpec(key));
      if (!stream)
        continue; // wanted since this pass
      if (!capture.failureReported && stream->failures() >= kFailuresBeforeFallback) {
        capture.failureReported = true;
        const AudioProcess* process = forest.find(key.pid);
        if (!process || process->createTime != key.createTime)
          continue; // exiting; removed on the next pass
        const std::string detail = rowText(state) + " exe=" + capture.exe + " pid=" + std::to_string(key.pid) +
                                   " hr=" + errorText(stream->lastError());
        logIsolation("warn", "event=capture_failed " + detail);
        if (failure.empty())
          failure = "process_loopback_failed " + detail;
      } else if (capture.failureReported && stream->state() == StreamState::Capturing) {
        capture.failureReported = false;
        logIsolation("info", rowText(state) + " event=capture_recovered exe=" + capture.exe +
                                 " pid=" + std::to_string(key.pid));
      }
    }
  }
  // degrade() releases Desktop captures, so it must run after iteration.
  if (!failure.empty() && desktopRows_)
    degrade(failure);
}

void IsolationController::degrade(const std::string& reason)
{
  if (degraded_)
    return;
  degraded_ = true;
  stateReported_ = true;
  logIsolation("warn", "event=isolation_state state=degraded reason=" + reason +
                           " fallback=endpoint_loopback effect=\"isolated apps are also recorded in Desktop audio\"");
  for (auto& state : rows_) {
    if (state.row.kind != IsolationRow::Kind::Desktop)
      continue;
    state.captures.clear();
    state.sessionPids.clear();
    state.scanner.reset();
    logIsolation("info", rowText(state) + " event=fallback_source state=created device=" + quoted(state.row.deviceId));
  }
}

std::vector<IsolationController::Wanted> IsolationController::reconcile(const StreamLookup& streams)
{
  std::vector<Wanted> wanted;
  if (rows_.empty())
    return wanted;

  // Sessions first: a process that opened a stream is then already in the snapshot.
  std::vector<EndpointSessions> desktops(desktopRows_);
  for (auto& state : rows_) {
    if (state.row.kind == IsolationRow::Kind::Desktop && !degraded_)
      desktops[state.desktopSlot] = scan(state);
  }
  const AudioProcessForest forest(backend_.processes());
  std::map<AudioProcessKey, size_t> previousRows;
  for (const auto& state : rows_) {
    if (state.row.kind != IsolationRow::Kind::Desktop)
      continue;
    for (const auto& [key, capture] : state.captures)
      previousRows.emplace(key, state.desktopSlot);
  }
  const IsolationPlan plan = planAudioIsolation(forest, isolatedExes_, desktops, previousRows, ignoredExes_);

  for (auto& state : rows_) {
    if (state.row.kind == IsolationRow::Kind::App) {
      const auto roots = plan.appRoots.find(state.row.exe);
      syncCaptures(state, roots == plan.appRoots.end() ? std::vector<AudioProcessKey>{} : roots->second, forest);
    } else if (!degraded_) {
      logSessionChanges(state, desktops[state.desktopSlot], forest);
      syncCaptures(state, plan.desktopRoots[state.desktopSlot], forest);
    }
  }
  logOverlaps(plan);
  checkHealth(forest, streams);

  if (!stateReported_) {
    stateReported_ = true;
    logIsolation("info", "event=isolation_state state=active apps=" + apps() +
                             " desktop_rows=" + std::to_string(desktopRows_) +
                             " app_rows=" + std::to_string(rows_.size() - desktopRows_));
  }

  for (const auto& state : rows_) {
    if (state.row.kind == IsolationRow::Kind::Desktop && degraded_) {
      wanted.push_back({state.row.configuredIndex, {StreamSpec::Kind::Output, state.row.deviceId, {}}, state.row.name});
      continue;
    }
    for (const auto& [key, capture] : state.captures)
      wanted.push_back({state.row.configuredIndex, processSpec(key),
                        state.row.name + " [" + capture.exe + " " + std::to_string(key.pid) + "]"});
  }
  return wanted;
}

} // namespace shard::audio
