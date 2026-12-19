// The developer console behind its page: bounded history in memory, the full
// session in a file, batched delivery to the UI.
#pragma once

#include "services/app_services.h"
#include "services/session_log.h"

#include <deque>

namespace shard::ui::services {

// Severity from clear markers in the text ("[warn]", "error:", "failed to x").
// A stream says where a line came from, not how bad it is: the core writes
// routine health lines to stderr.
std::string classifySeverity(const std::string& text);
// "core.stdout", "core.stderr", or the level.
std::string consoleSource(const contract::DevConsoleLine& line);
// Matching lines. The overflow notice (id 0) is not a log line and never
// matches. ConsoleFilter::source "core" means both streams.
std::vector<contract::DevConsoleLine> filterConsoleLines(const std::vector<contract::DevConsoleLine>& lines,
                                                         const ConsoleFilter& filter);
// "2026-12-16T14:05:09.123Z [core.stderr] [warn] text" per line, for copying.
std::string consoleText(const std::vector<contract::DevConsoleLine>& lines);

class DevConsole {
public:
  static constexpr size_t kMaxHistory = 20000;

  DevConsole(const std::string& logsDirectory, Worker& worker, Executor executor);

  // Any thread. `stream` is "stdout", "stderr" or empty; an empty severity is
  // worked out from the text.
  void feed(const std::string& level, const std::string& text, const std::string& stream = {},
            const std::string& severity = {});

  std::vector<contract::DevConsoleLine> history() const;
  void clear(); // the view only; the session file keeps everything

  // Blocks. Copies the session up to this moment; throws std::runtime_error
  // with a message for the user.
  void exportTo(const std::string& destination);
  static std::string exportFileName();

  SessionLog& log() { return log_; }
  // New lines, UI thread.
  Signal<std::vector<contract::DevConsoleLine>> lines;

private:
  void add(contract::DevConsoleLine line, bool write);
  contract::DevConsoleLine overflowNotice() const;
  void deliver();

  Worker& worker_;
  Executor executor_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);

  mutable std::mutex mutex_;
  std::deque<contract::DevConsoleLine> history_;
  std::vector<contract::DevConsoleLine> undelivered_;
  bool deliveryQueued_ = false;
  int64_t sequence_ = 0;
  int64_t dropped_ = 0;
  int64_t lastNotice_ = 0;

  SessionLog log_;
};

} // namespace shard::ui::services
