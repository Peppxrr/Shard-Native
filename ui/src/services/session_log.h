// One append-only JSON Lines file per app run, with the files of earlier runs
// pruned by count and size. Used for the developer console and the performance
// timeline. Appending is cheap and allowed on any thread; the file is written
// on the worker passed in.
#pragma once

#include "services/worker.h"

#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::services {

struct SessionLogOptions {
  std::string directory;
  std::string prefix; // "dev-console" -> dev-console-<time>-<pid>.jsonl
  size_t priorFiles = 5;
  uintmax_t priorBytes = 100ull << 20;
};

class SessionLog {
public:
  // `failed` runs once, on the worker, when writing stops working. A file that
  // cannot even be created shows in failure() right away instead.
  SessionLog(SessionLogOptions options, Worker& worker, std::function<void(const std::string&)> failed = {});
  // Writes what was accepted. The worker must still run.
  ~SessionLog();

  void append(const std::string& record); // one JSON document without newline
  const std::string& path() const { return path_; }
  std::string failure() const;
  // Earlier runs' files, newest first.
  std::vector<std::string> prior() const;

  // Waits until everything accepted before the call is in the file and returns
  // that size: the end of a whole record. Later records cannot move it, so a
  // copy of that many bytes is complete. Nullopt after a failure.
  std::optional<uintmax_t> flush();

  // What the writer does on an error; public so tests can have one.
  void fail(const std::string& error);

private:
  void write();
  void prune() const;

  SessionLogOptions options_;
  Worker& worker_;
  std::function<void(const std::string&)> failed_;
  std::string path_;
  std::ofstream file_; // worker only

  mutable std::mutex mutex_;
  std::string pending_;
  bool writeQueued_ = false;
  uintmax_t accepted_ = 0;
  std::string failure_;
};

} // namespace shard::ui::services
