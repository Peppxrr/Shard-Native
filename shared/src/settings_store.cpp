#include "shard/settings/settings_store.h"

#include "shard/policy/replay_policy.h"
#include "shard/util/paths.h"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace shard::settings {

namespace fs = std::filesystem;

SettingsStore::SettingsStore(std::string settingsPath)
    : path_(settingsPath.empty() ? util::settingsFilePath() : std::move(settingsPath)),
      settings_(contract::makeDefaultSettings())
{
}

contract::Settings SettingsStore::load()
{
  try {
    std::ifstream in(path_, std::ios::binary);
    if (!in)
      throw std::runtime_error("settings missing");
    std::ostringstream buffer;
    buffer << in.rdbuf();
    settings_ = contract::normalizeSettings(nlohmann::json::parse(buffer.str()));
  } catch (...) {
    // First run or corrupt file: defaults.
    settings_ = contract::makeDefaultSettings();
  }
  return settings_;
}

void SettingsStore::save(const contract::Settings& next)
{
  settings_ = policy::reconcileReplaySettings(next, settings_);
  std::error_code ec;
  fs::create_directories(fs::path(path_).parent_path(), ec);
  std::ofstream out(path_, std::ios::binary | std::ios::trunc);
  if (!out)
    throw std::runtime_error("cannot write settings file: " + path_);
  out << contract::serializeSettings(settings_);
  out.close();
}

std::string gamesJsonPath()
{
  return util::gamesJsonPath();
}

void seedGamesJson()
{
  const std::string dest = gamesJsonPath();
  std::error_code ec;
  if (fs::exists(dest, ec))
    return;
  std::error_code dirError;
  fs::create_directories(fs::path(dest).parent_path(), dirError);
  std::ofstream out(dest, std::ios::binary | std::ios::trunc);
  if (!out)
    return;
  // v9 persists only explicit user mappings, ignored executables, and
  // processes that passed the current structural classifier.
  out << nlohmann::json{{"version", 9}, {"user", nlohmann::json::array()}, {"discovered", nlohmann::json::array()},
                        {"ignoredExes", nlohmann::json::array()}}
             .dump();
}

} // namespace shard::settings
