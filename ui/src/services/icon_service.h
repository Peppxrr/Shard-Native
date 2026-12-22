// Pictures for games and programs, found on this computer: the icon inside the
// right program file, Steam's library icon, the icon a running game put on its
// window, or the icon of a Linux desktop entry. Program icons are kept in
// <user data>/icon-cache, so they survive the game closing.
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
  std::string gameIcon(contract::GameIconRequest request);
  // `key` is for this run, `diskKey` names the file.
  std::string cached(const std::string& key, const std::string& diskKey,
                     const std::function<std::string(const std::string& target)>& find);

  IconOptions options_;
  std::map<std::string, std::string> found_; // worker; empty: looked for and not found
  bool legacyRemoved_ = false;
  Worker worker_{"icons"};
};

// Program files in the install folders of games, for games and programs Shard
// has not seen running: in each folder and one folder below it, which holds
// most games' programs and tools.
class InstalledPrograms {
public:
  struct Found {
    std::string path;
    std::string folder; // the install folder it is in
  };
  explicit InstalledPrograms(const std::vector<std::string>& folders);
  // The file of that name, when only one install folder has one and the name
  // is not one that many games use, such as launcher.exe.
  std::optional<Found> find(const std::string& name) const;

private:
  std::map<std::string, std::vector<Found>> files_; // lower-case name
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
