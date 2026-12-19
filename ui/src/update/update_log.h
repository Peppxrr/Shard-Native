#pragma once

#include "shard/contract/rpc.h"

#include <filesystem>
#include <functional>
#include <mutex>
#include <string>

namespace shard::update {

// <userData>/logs/updates.log. A bounded log that survives the restart,
// including the checks made at startup before any window exists. Every line
// also goes to the developer console. Any thread.
class UpdateLog {
public:
  UpdateLog(std::filesystem::path directory, std::function<void(const contract::DevConsoleLine&)> feed);
  void write(const char* severity, const std::string& message);
  void info(const std::string& message) { write("info", message); }
  void warn(const std::string& message) { write("warn", message); }
  void error(const std::string& message) { write("error", message); }

private:
  std::filesystem::path directory_;
  std::function<void(const contract::DevConsoleLine&)> feed_;
  std::mutex mutex_;
};

// Addresses keep scheme, host and path. GitHub's download addresses carry
// signed tokens in the query, which do not belong in a log people share.
std::string withoutUrlSecrets(const std::string& text);

} // namespace shard::update
