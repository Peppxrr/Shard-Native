// Tells when anything below a folder changed, for reloading a theme while its
// author edits it. An editor writes a file in several steps, so the report
// comes when nothing has happened for a moment.
#pragma once

#include <filesystem>
#include <functional>
#include <memory>

namespace shard::ui::themes {

inline constexpr int kThemeReloadDelayMs = 250;

class TreeWatcher {
public:
  virtual ~TreeWatcher() = default;

  // `changed` runs on the watcher's own thread and never after the watcher is
  // gone. Null if the folder cannot be watched.
  static std::unique_ptr<TreeWatcher> watch(const std::filesystem::path& folder, std::function<void()> changed);
};

} // namespace shard::ui::themes
