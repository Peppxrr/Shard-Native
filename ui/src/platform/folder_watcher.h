// Tells when files appear in or disappear from folders. A hint, not a promise:
// network drives and full buffers lose events, so users also look themselves
// now and then.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui::platform {

class FolderWatcher {
public:
  // Runs on the watcher's thread. `name` is the file's name, empty when the
  // system did not say what changed.
  using Changed = std::function<void(const std::string& folder, const std::string& name)>;

  virtual ~FolderWatcher() = default;
  // Replaces the watched set. Folders that cannot be watched are skipped;
  // naming them again later tries again. Watching starts a moment later on the
  // watcher's thread, which then reports the folder once with an empty name:
  // what changed in between went unseen.
  virtual void watch(std::vector<std::string> folders) = 0;

  static std::unique_ptr<FolderWatcher> create(Changed changed);
};

} // namespace shard::ui::platform
