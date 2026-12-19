// Pictures for games and programs, found on this computer: the icon inside the
// right program file, Steam's library icon, or the icon of a Linux desktop
// entry. Program icons are kept in <user data>/icon-cache, so they survive the
// game closing.
#pragma once

#include "services/app_services.h"
#include "services/worker.h"

namespace shard::ui::services {

struct IconOptions {
  std::string userDataDir;
  Executor executor;
  std::function<void(const std::string& text)> log; // any thread
};

class IconService {
public:
  using Icons = std::map<std::string, std::string>; // id or program -> image file

  explicit IconService(IconOptions options) : options_(std::move(options)) {}

  void games(std::vector<contract::GameIconRequest> requests, Callback<Icons> done);
  void programs(std::vector<std::string> names, Callback<Icons> done);

private:
  template <class Find> void run(Find find, Callback<Icons> done);
  // `key` is for this run, `diskKey` names the file.
  std::string cached(const std::string& key, const std::string& diskKey,
                     const std::function<std::string(const std::string& target)>& find);

  IconOptions options_;
  std::map<std::string, std::string> found_; // worker; empty: looked for and not found
  bool legacyRemoved_ = false;
  Worker worker_{"icons"};
};

// Program files worth looking into for the game's icon, best first. Games ship
// helpers next to the real program (anti-cheat, crash reporters, installers),
// and Unreal and Unity builds often run a program without an icon below
// Binaries/Win64, so the shipped launcher above it counts as well.
std::vector<std::string> gameIconCandidates(const contract::GameIconRequest& request);

// Program an Exec= line of a desktop entry starts: "env A=b steam %U" -> "steam",
// for Flatpak the application id.
std::string desktopExecProgram(const std::string& exec);

} // namespace shard::ui::services
