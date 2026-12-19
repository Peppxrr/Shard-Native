#pragma once

// What the updater keeps on disk. It owns <userData>/updates.json and the
// download folder, and never touches the installed files or user clips.

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace shard::update {

// A verified download, so it can be verified again before it is executed.
// The hash is needed because a package built from changes is not byte for byte
// the published one.
struct DownloadedPackage {
  std::string version;
  std::string fileName;
  std::string sha256;
};

struct UpdatePreferences {
  std::optional<std::string> dismissedVersion;
  std::optional<std::string> scheduledVersion;
  std::optional<std::string> attemptedVersion;
  std::optional<DownloadedPackage> downloaded;
};

// <userData>/updates.json, the file the Electron app uses. Unknown or damaged
// content reads as "no choice made".
class UpdatePreferencesFile {
public:
  explicit UpdatePreferencesFile(std::filesystem::path file);
  UpdatePreferences value() const;
  // Writes a new file and renames it into place. Throws when that fails, and
  // value() then still returns the previous content.
  void update(const std::function<void(UpdatePreferences&)>& change);

private:
  std::filesystem::path file_;
  mutable std::mutex mutex_;
  UpdatePreferences value_;
};

class PackageFolder {
public:
  explicit PackageFolder(std::filesystem::path root) : root_(std::move(root)) {}

  // A plain file name inside the folder, with the recorded hash.
  bool verify(const DownloadedPackage& package) const;
  // Empty when the file is missing or unreadable.
  std::string hash(const std::string& fileName) const;
  void remove(const std::string& fileName) const;
  // Interrupted downloads and the changes they came from. Complete packages
  // stay: the installed one is the base for the next changes.
  void removeLeftovers() const;

  const std::filesystem::path& root() const { return root_; }

private:
  // False for a missing folder and for a link or junction: following one
  // could delete or execute files elsewhere.
  bool safe() const;

  std::filesystem::path root_;
};

// "Shard-0.2.1-full.nupkg" and the like: no separators, no drive, no "..".
bool isPackageFileName(const std::string& name);

} // namespace shard::update
