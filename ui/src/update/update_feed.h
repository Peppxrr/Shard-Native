#pragma once

// Where updates come from.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace shard::update {

struct UpdateFeed {
  // Address prefix of "releases.<channel>.json", ending in '/'.
  std::string feedBase;
  // Address prefix of the packages. "{version}" is replaced by the package's
  // version, because every GitHub release only holds its own packages.
  std::string packageBase;
  // Developer feed only: a local folder instead of the two addresses.
  std::filesystem::path folder;
  // Developer feed only: versions such as 0.2.1-test.
  bool allowPrerelease = false;
};

// Shard's GitHub releases. The plain download addresses are used instead of
// the GitHub API, which allows 60 requests per hour and address, shared by
// everyone behind the same router.
UpdateFeed releaseFeed();

// The value of "--update-feed <value>" or "--update-feed=<value>" in the
// command line: an absolute folder or an http address of this computer
// (127.0.0.1, [::1] or localhost). Everything else is refused, so a prepared
// shortcut cannot make Shard install packages from somewhere else. That
// includes network shares, also behind a drive letter or a link.
std::optional<std::string> developerFeedArgument(const std::vector<std::string>& arguments);
bool onNetwork(const std::filesystem::path& folder);
std::optional<UpdateFeed> developerFeed(const std::string& value,
                                        const std::function<bool(const std::filesystem::path&)>& remote = onNetwork);

// Percent-encodes nothing: both parts were checked to hold only characters
// that are valid in an address.
std::string packageUrl(const UpdateFeed& feed, const std::string& version, const std::string& fileName);

// The fields of a package in the feed that decide what is written and run.
struct PackageEntry {
  std::string packageId;
  std::string version;
  std::string fileName;
  std::string sha256;
  uint64_t size = 0;
};

// Empty when the entry is safe to download, otherwise the reason. Velopack
// itself would accept a SHA-1 only entry and joins the file name to the
// download folder without a check.
std::string packageProblem(const PackageEntry& entry, const std::string& appId);

} // namespace shard::update
