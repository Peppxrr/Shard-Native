// What Shard wrote for the user, for the choice an uninstall gives. Only while
// no Shard runs: both functions open or delete its library.
#pragma once

#include <string>
#include <vector>

namespace shard::ui::services {

enum class Keep {
  Everything,
  Clips, // the videos and the library with their names, favorites and pictures
  Nothing,
};

struct OwnFiles {
  std::vector<std::string> folders; // the user data folder, then other storage folders
  // Videos in the library that Shard wrote: captures wherever they are, imports
  // and exports below one of the folders.
  int videos = 0;
  double videoBytes = 0;
  std::vector<std::string> outside; // the ones that are not below the user data folder
  // Exports the user saved to a folder of their own. Never deleted.
  int elsewhere = 0;
  // The library is damaged, so videos outside the user data folder are unknown.
  bool unreadable = false;
};

OwnFiles findOwnFiles(const std::string& userDataDir);

// Deletes for good what `keep` leaves out, and returns what could not be
// deleted. Does nothing with a folder that does not look like Shard's, nor
// when it should keep the clips but cannot read which they are.
std::vector<std::string> removeOwnFiles(const std::string& userDataDir, Keep keep);

} // namespace shard::ui::services
