#pragma once

// The folders of an installation made by Velopack. Worked out here, and not
// by the library, because the updater verifies and cleans the download folder
// itself and both must mean the same one.

#include <filesystem>
#include <optional>

namespace shard::update {

struct InstallLocation {
  std::filesystem::path root;      // Windows: holds "current". Linux: the AppImage file.
  std::filesystem::path updater;   // Update.exe / UpdateNix
  std::filesystem::path packages;  // downloaded packages
  std::filesystem::path manifest;  // version and id of the installed package
  std::filesystem::path binaries;  // the application's files
  bool portable = false;
};

// Nothing for a build that was not installed from a package.
std::optional<InstallLocation> locateInstallation(const std::filesystem::path& executable);
std::filesystem::path currentExecutable();

// Whether this copy can be updated where it is. On Windows Velopack needs to
// write to its folder; otherwise it would quietly move on to
// %LOCALAPPDATA%\Shard, which may belong to another copy, and ask for an
// administrator for every update.
bool canUpdate(const InstallLocation& location);

// Whether another program still has this copy's Game Capture hook loaded.
// Windows does not replace the folder before that program is closed.
bool hookInUse(const InstallLocation& location);

} // namespace shard::update
