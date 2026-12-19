// settings.json persistence, ported from app/src/main/settings.ts.
// Lives at <userData>/settings.json (%APPDATA%\Shard on Windows,
// ~/.config/Shard on Linux).
#pragma once

#include "shard/contract/settings.h"

#include <string>

namespace shard::settings {

class SettingsStore {
public:
  explicit SettingsStore(std::string settingsPath = {});

  // Reads the file (first run/corrupt file -> defaults), applies the same
  // deep merge + upgrade-on-load normalization as the old app and stores it.
  contract::Settings load();

  const contract::Settings& get() const { return settings_; }

  // Reconciles with the previous in-memory settings (same policy as the old
  // saveSettings), writes pretty JSON (2 spaces) and updates the store.
  void save(const contract::Settings& next);

  const std::string& path() const { return path_; }

private:
  std::string path_;
  contract::Settings settings_ = contract::makeDefaultSettings();
};

// games.json owned by the core; the app only guarantees the current schema
// exists at the path passed on the core's initial command line.
std::string gamesJsonPath();
void seedGamesJson();

} // namespace shard::settings
